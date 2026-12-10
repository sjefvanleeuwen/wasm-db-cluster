#include "vault-envelope.h"
#include "vault-development-provider.h"
#include "vault-provider-https.h"
#include <algorithm>
#include <iostream>
#include <map>

namespace {
using namespace raftdb::vault;

class FixtureKeys final:public KeyProvider {
 std::map<Byte,DataKey> keys;
public:
 bool available=true;
 ~FixtureKeys(){for(auto& entry:keys)OPENSSL_cleanse(entry.second.data(),entry.second.size());}
 WrappedKey wrap(const DataKey& key)override{
  const auto id=static_cast<Byte>(keys.size()+1);
  keys.emplace(id,key);
  return {"fixture-1",{id}};
 }
 bool unwrap(const WrappedKey& wrapped,DataKey& key)override{
  if(!available||wrapped.provider_version!="fixture-1"||wrapped.ciphertext.size()!=1)return false;
  const auto entry=keys.find(wrapped.ciphertext.front());
  if(entry==keys.end())return false;
  key=entry->second;
  return true;
 }
};

void check(bool result,const char* message){if(!result)throw std::runtime_error(message);}
template<typename Operation> void reject(Operation operation){
 try{operation();}catch(const std::runtime_error&){return;}
 throw std::runtime_error("Expected vault envelope failure");
}
void fixture_provider(DevelopmentProvider& provider){
 for(Byte version=1;version<=3;++version){
  detail::KeyBuffer key;
  for(std::size_t offset=0;offset<key.value.size();++offset)
   key.value[offset]=static_cast<Byte>(version+offset);
  provider.add("fixture-"+std::to_string(version),key.value);
 }
 provider.activate("fixture-1");
}
void print_record(const Bytes& record){
 constexpr char hex[]="0123456789abcdef";
 for(Byte byte:record)std::cout<<hex[byte>>4]<<hex[byte&15];
 std::cout<<"\n";
}
Bytes read_fixture_record(){
 std::string hex;
 check(static_cast<bool>(std::getline(std::cin,hex))&&hex.size()%2==0,"Invalid fixture record");
 Bytes record;
 for(std::size_t offset=0;offset<hex.size();offset+=2){
  const auto byte=hex.substr(offset,2);
  check(byte.find_first_not_of("0123456789abcdef")==std::string::npos,"Invalid fixture record");
  record.push_back(static_cast<Byte>(std::stoul(byte,nullptr,16)));
 }
 return record;
}
void check_fixture_secret(const Plaintext& secret){
 const std::string fixture="synthetic credential only used by the vault fixture";
 check(secret.bytes().size()==8*fixture.size(),"Unexpected vault fixture length");
 for(std::size_t offset=0;offset<secret.bytes().size();offset+=fixture.size())
  check(std::equal(fixture.begin(),fixture.end(),secret.bytes().begin()+offset),"Unexpected vault fixture contents");
}
const char* delivery_status(DeliveryStatus status){
 switch(status){
  case DeliveryStatus::released:return "released";
  case DeliveryStatus::denied:return "denied";
  case DeliveryStatus::pending:return "pending";
  case DeliveryStatus::provider_unavailable:return "provider-unavailable";
  case DeliveryStatus::invalid_response:return "invalid-response";
 }
 throw std::runtime_error("Unrecognized vault delivery state");
}
void fixture_retrieve(){
 std::string line;
 check(static_cast<bool>(std::getline(std::cin,line)),"Missing vault fixture request");
 const auto input=nlohmann::json::parse(line);
 const auto& expected=input.at("identity");
 const AccessRequest access{
  {expected.at("cluster"),expected.at("tenant"),expected.at("resource"),expected.at("version")},
  input.at("subject"),input.at("accessKey"),input.at("completionKey"),input.at("accessRevision")
 };
 HttpsProviderTransport transport(input.at("origin"),input.at("ca"),input.at("token"));
 DevelopmentProvider provider;
 if(!input.value("unavailableProvider",false))fixture_provider(provider);
 const auto delivery=retrieve(provider,access,[&](const nlohmann::json& command){
  if(input.value("waitForCheck",false)&&command.contains("completionRevision")){
   std::cout<<"WAITING FOR RELEASE CHECK\n"<<std::flush;
   check(static_cast<bool>(std::getline(std::cin,line))&&line=="continue","Unexpected vault release barrier");
  }
  auto response=transport(command);
  if(input.value("changeTerm",false)&&command.contains("completionRevision")&&response.status==200)
   response.body["term"]=response.body.at("term").get<std::uint64_t>()+1;
  return response;
 });
 if(delivery.status==DeliveryStatus::released)check_fixture_secret(delivery.plaintext.value());
 else check(!delivery.plaintext.has_value(),"Vault delivery exposed plaintext before release");
 std::cout<<nlohmann::json{{"state",delivery_status(delivery.status)},{"completionRevision",delivery.completion_revision}}.dump()<<'\n';
}
}

int main(int argc,char** argv){
 if(argc==4&&std::string(argv[1])=="--fixture"){
  const Identity identity{argv[2],"A","signing-test",std::stoull(argv[3])};
  const std::string fixture="synthetic credential only used by the vault fixture";
  Plaintext secret(8*fixture.size());
  for(std::size_t offset=0;offset<secret.bytes().size();offset+=fixture.size())
   std::copy(fixture.begin(),fixture.end(),secret.data()+offset);
  DevelopmentProvider provider;
  fixture_provider(provider);
  const auto sealed=seal(provider,identity,secret);
  const auto record=encode_record({identity,sealed});
  check(open(provider,identity,decode_record(record).envelope).bytes()==secret.bytes(),"Fixture ciphertext failed verification");
  print_record(record);
  return 0;
 }
 if(argc==4&&std::string(argv[1])=="--fixture-rewrap"){
  auto record=decode_record(read_fixture_record());
  DevelopmentProvider provider;
  fixture_provider(provider);
  const auto expected=open(provider,record.identity,record.envelope);
  provider.activate(argv[3]);
  const auto encoded=encode_key_replacement({record.identity,std::stoull(argv[2]),rewrap(provider,record.envelope.key)});
  record.envelope.key=decode_key_replacement(encoded).key;
  check(open(provider,record.identity,record.envelope).bytes()==expected.bytes(),"Rewrapped fixture did not open");
  print_record(encoded);
  return 0;
 }
 if(argc==2&&std::string(argv[1])=="--fixture-open"){
  const auto record=decode_record(read_fixture_record());
  DevelopmentProvider provider;
  fixture_provider(provider);
  check_fixture_secret(open(provider,record.identity,record.envelope));
  return 0;
 }
 if(argc==2&&std::string(argv[1])=="--fixture-retrieve"){
  fixture_retrieve();
  return 0;
 }
 FixtureKeys provider;
 const Identity identity{"cluster","tenant","db-password",1};
 const std::string fixture="sample-credential-bytes";
 Plaintext secret(fixture.size());
 std::copy(fixture.begin(),fixture.end(),secret.data());
 const auto original=seal(provider,identity,secret);
 const auto alternate=seal(provider,identity,secret);
 const auto output=open(provider,identity,original);
 check(output.bytes()==secret.bytes(),"Vault envelope did not round trip");
 check(alternate.ciphertext!=original.ciphertext,"Vault ciphertext was repeated");
 auto wrong=identity;
 wrong.cluster="new-cluster";
 reject([&]{open(provider,wrong,original);});
 wrong=identity;
 wrong.tenant="other";
 reject([&]{open(provider,wrong,original);});
 wrong=identity;
 wrong.resource="other";
 reject([&]{open(provider,wrong,original);});
 wrong=identity;
 wrong.version++;
 reject([&]{open(provider,wrong,original);});
 auto changed=original;
 changed.ciphertext[0]^=1;
 reject([&]{open(provider,identity,changed);});
 changed=original;
 changed.tag[0]^=1;
 reject([&]{open(provider,identity,changed);});
 changed=original;
 changed.key=alternate.key;
 reject([&]{open(provider,identity,changed);});
 const auto empty=seal(provider,identity,Plaintext(0));
 check(open(provider,identity,empty).bytes().empty(),"Empty vault secret did not round trip");
 provider.available=false;
 reject([&]{open(provider,identity,original);});
 DevelopmentProvider mounted;
 detail::KeyBuffer first_key, second_key;
 check(RAND_priv_bytes(first_key.value.data(),first_key.value.size())==1,"Missing test randomness");
 check(RAND_priv_bytes(second_key.value.data(),second_key.value.size())==1,"Missing test randomness");
 mounted.add("dev-1",first_key.value);
 mounted.activate("dev-1");
 const auto first=seal(mounted,identity,secret);
 mounted.add("dev-2",second_key.value);
 mounted.activate("dev-2");
 const auto second=seal(mounted,identity,secret);
 check(first.key.provider_version=="dev-1"&&second.key.provider_version=="dev-2","Expected distinct provider versions");
 check(open(mounted,identity,first).bytes()==secret.bytes(),"Prior wrapping key did not resolve");
 check(open(mounted,identity,second).bytes()==secret.bytes(),"Active wrapping key did not resolve");
 const auto replacement=rewrap(mounted,first.key);
 auto rotated=first;
 rotated.key=replacement;
 check(rotated.key.provider_version=="dev-2"&&rotated.nonce==first.nonce&&rotated.tag==first.tag&&
       rotated.ciphertext==first.ciphertext,"Rewrap changed the authenticated payload");
 check(open(mounted,identity,rotated).bytes()==secret.bytes(),"Rewrapped ciphertext did not open");
 reject([&]{rewrap(mounted,rotated.key);});
 const auto replacement_record=encode_key_replacement({identity,42,replacement});
 check(replacement_record==encode_key_replacement(decode_key_replacement(replacement_record)),
       "Vault key replacement encoding is not canonical");
 changed=first;
 changed.key.ciphertext[0]^=1;
 reject([&]{open(mounted,identity,changed);});
 changed=first;
 changed.key.provider_version="dev-2";
 reject([&]{open(mounted,identity,changed);});
 const auto encoded=encode_record({identity,first});
 const auto decoded=decode_record(encoded);
 check(encoded==encode_record(decoded),"Vault record encoding is not canonical");
 check(open(mounted,decoded.identity,decoded.envelope).bytes()==secret.bytes(),"Portable vault record did not open");
 check(std::search(encoded.begin(),encoded.end(),fixture.begin(),fixture.end())==encoded.end(),
       "Vault record contains fixture plaintext");
 const Identity signing{"cluster","tenant","issuer",1};
 const auto public_key=mounted.generate(signing);
 const Bytes message{'t','e','s','t'};
 const auto signature=mounted.sign(signing,message);
 check(mounted.verify(signing,message,signature),"Vault provider rejected its signature");
 check(!mounted.verify(signing,Bytes{'o','t','h','e','r'},signature),"Vault signature accepted other bytes");
 wrong=signing;
 wrong.tenant="other";
 check(!mounted.verify(wrong,message,signature),"Vault signature accepted another tenant");
 reject([&]{mounted.sign(wrong,message);});
 std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> verify_key(
     EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519,nullptr,public_key.data(),public_key.size()),EVP_PKEY_free);
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> verifier(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 check(verify_key&&verifier&&EVP_DigestVerifyInit(verifier.get(),nullptr,nullptr,nullptr,verify_key.get())==1&&
       EVP_DigestVerify(verifier.get(),signature.data(),signature.size(),message.data(),message.size())==1,
       "Public verification failed");
 std::cout<<"PASS: native vault ciphertext record, scope authentication, key wrapping and non-exported Ed25519 signing\n";
}
