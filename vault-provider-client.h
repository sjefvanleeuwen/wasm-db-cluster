#pragma once

#include "vault-envelope.h"
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>

namespace raftdb::vault {

struct AccessRequest {
 Identity identity;
 std::string subject, access_key, completion_key;
 std::uint64_t access_revision;
};

struct ProviderResponse {
 long status;
 nlohmann::json body;
};

enum class DeliveryStatus { released, denied, pending, provider_unavailable, invalid_response };

struct Delivery {
 DeliveryStatus status;
 std::optional<Plaintext> plaintext=std::nullopt;
 std::uint64_t completion_revision=0;
};

namespace detail {
using Json=nlohmann::json;
inline constexpr std::uint64_t safe_integer=9007199254740991ULL;
inline constexpr std::size_t vault_wire_limit=160*1024;
inline constexpr std::size_t encoded_record_limit=2*(secret_limit+wrapped_key_limit+600);

inline bool name_char(char c){
 return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9');
}

inline bool identifier(const std::string& value){
 return !value.empty()&&value.size()<=48&&name_char(value.front())&&
        std::all_of(value.begin(),value.end(),[](char c){return name_char(c)||c=='-'||c=='_';});
}

inline bool idempotency_key(const std::string& value){
 return value.size()>=8&&value.size()<=64&&
        std::all_of(value.begin(),value.end(),[](char c){return name_char(c)||c=='-'||c=='_';});
}

inline std::uint64_t revision(const Json& object,const char* name){
 const auto& value=object.at(name);
 if(!value.is_number_integer())throw std::invalid_argument("Invalid vault revision");
 const auto number=value.get<std::uint64_t>();
 if(number==0||number>safe_integer)throw std::invalid_argument("Invalid vault revision");
 return number;
}

inline bool same_identity(const Identity& expected,const Identity& actual){
 return expected.cluster==actual.cluster&&expected.tenant==actual.tenant&&
        expected.resource==actual.resource&&expected.version==actual.version;
}

inline void check_identity(const Identity& expected,const Json& value){
 const Identity actual{value.at("cluster"),value.at("tenant"),value.at("resource"),revision(value,"version")};
 if(!same_identity(expected,actual))throw std::invalid_argument("Vault identity mismatch");
}

inline Bytes decode_envelope(const std::string& encoded){
 if(encoded.empty()||encoded.size()%2||encoded.size()>encoded_record_limit)
  throw std::invalid_argument("Invalid vault envelope");
 const auto nibble=[](char c)->unsigned{
  if(c>='0'&&c<='9')return static_cast<unsigned>(c-'0');
  if(c>='a'&&c<='f')return static_cast<unsigned>(c-'a'+10);
  throw std::invalid_argument("Invalid vault envelope");
 };
 Bytes bytes;
 bytes.reserve(encoded.size()/2);
 for(std::size_t i=0;i<encoded.size();i+=2)
  bytes.push_back(static_cast<Byte>(nibble(encoded[i])*16+nibble(encoded[i+1])));
 return bytes;
}

inline DeliveryStatus refusal(const ProviderResponse& response){
 if(response.status==409&&response.body.is_object()&&response.body.contains("error")&&
    response.body.at("error")=="Vault authorization fence superseded")return DeliveryStatus::pending;
 if(response.status==0||response.status==408||response.status==429||response.status>=500)return DeliveryStatus::pending;
 if(response.status==401||response.status==403||response.status==404||response.status==409)return DeliveryStatus::denied;
 return DeliveryStatus::invalid_response;
}
}

// The service supplies a trusted transport that uses its provider credential.
// The access coordinates come from the authenticated requester's session.
template<class Transport>
Delivery retrieve(KeyProvider& provider,const AccessRequest& access,Transport&& request){
 using detail::Json;
 const auto& identity=access.identity;
 if(!detail::identifier(identity.cluster)||!detail::identifier(identity.tenant)||!detail::identifier(identity.resource)||
    !detail::identifier(access.subject)||!detail::idempotency_key(access.access_key)||
    !detail::idempotency_key(access.completion_key)||identity.version==0||identity.version>detail::safe_integer||
    access.access_revision==0||access.access_revision>detail::safe_integer)
  throw std::invalid_argument("Invalid vault access request");
 const Json coordinates={{"tenant",identity.tenant},{"subject",access.subject},{"accessKey",access.access_key},
                         {"accessRevision",access.access_revision}};
 auto query=coordinates;
 query["op"]="vaultEnvelopeGet";
 const ProviderResponse fetched=request(query);
 if(fetched.status!=200)return {detail::refusal(fetched)};
 try{
  const auto& first=fetched.body;
  detail::check_identity(identity,first);
  const auto state=detail::revision(first,"stateRevision"),envelope=detail::revision(first,"envelopeRevision");
  const auto term=detail::revision(first,"term"),fence=detail::revision(first,"fenceRevision");
  if(detail::revision(first,"accessRevision")!=access.access_revision||state>access.access_revision||
     envelope>access.access_revision||fence<=access.access_revision)
   return {DeliveryStatus::invalid_response};
  const auto sealed=decode_record(detail::decode_envelope(first.at("record").get_ref<const std::string&>()));
  if(!detail::same_identity(identity,sealed.identity)||first.at("keyVersion")!=sealed.envelope.key.provider_version)
   return {DeliveryStatus::invalid_response};
  std::optional<Plaintext> secret;
  try{secret.emplace(open(provider,identity,sealed.envelope));}
  catch(const std::runtime_error&){/* The provider outcome is audited below. */}
  auto completion=coordinates;
  completion["op"]="vaultAccessComplete";
  completion["envelopeRevision"]=envelope;
  completion["outcome"]=secret?"opened":"provider-unavailable";
  completion["ik"]=access.completion_key;
  const ProviderResponse committed=request(completion);
  if(committed.status!=200)return {detail::refusal(committed)};
  const auto receipt=detail::revision(committed.body,"completionRevision");
  if(receipt<=access.access_revision||detail::revision(committed.body,"accessRevision")!=access.access_revision||
     detail::revision(committed.body,"envelopeRevision")!=envelope||committed.body.at("outcome")!=completion.at("outcome"))
   return {DeliveryStatus::invalid_response};
  if(!secret)return {DeliveryStatus::provider_unavailable,std::nullopt,receipt};
  query["check"]=true;
  query["completionRevision"]=receipt;
  const ProviderResponse last=request(query);
  if(last.status!=200)return {detail::refusal(last),std::nullopt,receipt};
  detail::check_identity(identity,last.body);
  if(detail::revision(last.body,"term")!=term)return {DeliveryStatus::pending,std::nullopt,receipt};
  const auto final_fence=detail::revision(last.body,"fenceRevision");
  if(final_fence<=fence||final_fence<=receipt||detail::revision(last.body,"completionRevision")!=receipt||
     detail::revision(last.body,"accessRevision")!=access.access_revision||detail::revision(last.body,"stateRevision")!=state||
     detail::revision(last.body,"envelopeRevision")!=envelope||last.body.at("keyVersion")!=first.at("keyVersion"))
   return {DeliveryStatus::invalid_response};
  return {DeliveryStatus::released,std::move(secret),receipt};
 }catch(const Json::exception&){return {DeliveryStatus::invalid_response};}
 catch(const std::invalid_argument&){return {DeliveryStatus::invalid_response};}
}
}
