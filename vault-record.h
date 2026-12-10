#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace raftdb::vault {

using Byte = unsigned char;
using Bytes = std::vector<Byte>;
using DataKey = std::array<Byte,32>;
constexpr std::size_t secret_limit=65536;
constexpr std::size_t wrapped_key_limit=4096;
constexpr std::size_t name_limit=128;

struct Identity {
 std::string cluster,tenant,resource;
 std::uint64_t version;
};

struct WrappedKey {
 std::string provider_version;
 Bytes ciphertext;
};

struct Envelope {
 std::array<Byte,12> nonce{};
 std::array<Byte,16> tag{};
 Bytes ciphertext;
 WrappedKey key;
};

struct Record {
 Identity identity;
 Envelope envelope;
};

struct KeyReplacement {
 Identity identity;
 std::uint64_t base_revision;
 WrappedKey key;
};

constexpr std::size_t key_replacement_limit=4+4*(1+name_limit)+2*8+2+wrapped_key_limit;

namespace detail {
inline constexpr std::array<Byte,4> record_magic{'R','D','V',1};
inline constexpr std::array<Byte,4> replacement_magic{'R','D','W',1};
inline constexpr std::array<Byte,14> aad_prefix{'R','a','f','t','D','B',':','V','a','u','l','t',':',1};

inline bool name_valid(const std::string& value){
 return !value.empty()&&value.size()<=name_limit&&value.find('\0')==std::string::npos;
}

inline bool valid(const WrappedKey& key){
 return name_valid(key.provider_version)&&!key.ciphertext.empty()&&key.ciphertext.size()<=wrapped_key_limit;
}

inline void write_number(Bytes& bytes,std::uint64_t value,int width){
 for(int i=width-1;i>=0;--i)bytes.push_back(static_cast<Byte>(value>>(i*8)));
}

inline void write_name(Bytes& bytes,const std::string& name){
 if(!name_valid(name))throw std::invalid_argument("Invalid vault record name");
 bytes.push_back(static_cast<Byte>(name.size()));
 bytes.insert(bytes.end(),name.begin(),name.end());
}

inline void write_identity(Bytes& bytes,const Identity& identity){
 if(identity.version==0)throw std::invalid_argument("Vault version must be positive");
 for(const std::string* name:{&identity.cluster,&identity.tenant,&identity.resource})write_name(bytes,*name);
 write_number(bytes,identity.version,8);
}

inline Bytes associated_data(const Identity& identity){
 Bytes result(aad_prefix.begin(),aad_prefix.end());
 write_identity(result,identity);
 return result;
}

class Reader {
 const Bytes& source;
 std::size_t offset=0;
public:
 explicit Reader(const Bytes& bytes):source(bytes){}
 Bytes::const_iterator take(std::size_t length){
  if(length>source.size()-offset)throw std::invalid_argument("Truncated vault record");
  auto begin=source.begin()+offset;
  offset+=length;
  return begin;
 }
 std::uint64_t number(int width){
  auto first=take(width);
  std::uint64_t result=0;
  for(int i=0;i<width;++i)result=(result<<8)|first[i];
  return result;
 }
 std::string name(){
  const auto size=number(1);
  const auto first=take(size);
  std::string value(first,first+size);
  if(!name_valid(value))throw std::invalid_argument("Invalid vault record name");
  return value;
 }
 Bytes data(int width,std::size_t limit){
  const auto size=number(width);
  if(size>limit)throw std::invalid_argument("Vault record field exceeds its limit");
  const auto first=take(size);
  return {first,first+size};
 }
 bool finished()const{return offset==source.size();}
};
}

inline Bytes encode_record(const Record& record){
 const auto& envelope=record.envelope;
 if(envelope.ciphertext.size()>secret_limit||!detail::valid(envelope.key))
  throw std::invalid_argument("Invalid vault envelope");
 Bytes result(detail::record_magic.begin(),detail::record_magic.end());
 detail::write_identity(result,record.identity);
 detail::write_name(result,envelope.key.provider_version);
 result.insert(result.end(),envelope.nonce.begin(),envelope.nonce.end());
 result.insert(result.end(),envelope.tag.begin(),envelope.tag.end());
 detail::write_number(result,envelope.key.ciphertext.size(),2);
 result.insert(result.end(),envelope.key.ciphertext.begin(),envelope.key.ciphertext.end());
 detail::write_number(result,envelope.ciphertext.size(),4);
 result.insert(result.end(),envelope.ciphertext.begin(),envelope.ciphertext.end());
 return result;
}

inline Record decode_record(const Bytes& encoded){
 detail::Reader reader(encoded);
 if(!std::equal(detail::record_magic.begin(),detail::record_magic.end(),reader.take(detail::record_magic.size())))
  throw std::invalid_argument("Unsupported vault record format");
 Record result;
 result.identity={reader.name(),reader.name(),reader.name(),reader.number(8)};
 if(result.identity.version==0)throw std::invalid_argument("Vault version must be positive");
 auto& envelope=result.envelope;
 envelope.key.provider_version=reader.name();
 std::copy_n(reader.take(envelope.nonce.size()),envelope.nonce.size(),envelope.nonce.begin());
 std::copy_n(reader.take(envelope.tag.size()),envelope.tag.size(),envelope.tag.begin());
 envelope.key.ciphertext=reader.data(2,wrapped_key_limit);
 envelope.ciphertext=reader.data(4,secret_limit);
 if(!detail::valid(envelope.key)||!reader.finished())throw std::invalid_argument("Invalid vault record");
 return result;
}

inline Bytes encode_key_replacement(const KeyReplacement& replacement){
 if(replacement.base_revision==0||!detail::valid(replacement.key))
  throw std::invalid_argument("Invalid vault key replacement");
 Bytes result(detail::replacement_magic.begin(),detail::replacement_magic.end());
 detail::write_identity(result,replacement.identity);
 detail::write_number(result,replacement.base_revision,8);
 detail::write_name(result,replacement.key.provider_version);
 detail::write_number(result,replacement.key.ciphertext.size(),2);
 result.insert(result.end(),replacement.key.ciphertext.begin(),replacement.key.ciphertext.end());
 return result;
}

inline KeyReplacement decode_key_replacement(const Bytes& encoded){
 detail::Reader reader(encoded);
 if(!std::equal(detail::replacement_magic.begin(),detail::replacement_magic.end(),reader.take(detail::replacement_magic.size())))
  throw std::invalid_argument("Unsupported vault key replacement format");
 KeyReplacement result;
 result.identity={reader.name(),reader.name(),reader.name(),reader.number(8)};
 result.base_revision=reader.number(8);
 result.key={reader.name(),reader.data(2,wrapped_key_limit)};
 if(result.identity.version==0||result.base_revision==0||!detail::valid(result.key)||!reader.finished())
  throw std::invalid_argument("Invalid vault key replacement");
 return result;
}

}
