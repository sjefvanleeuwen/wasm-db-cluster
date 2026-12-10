#include "vault-record.h"
#include <iostream>
#include <limits>

int main(){
 using namespace raftdb::vault;
 Record fixture{{"cluster","tenant","v1",std::numeric_limits<std::uint64_t>::max()},{}};
 fixture.envelope.key={"key-version",{1,2,3}};
 fixture.envelope.nonce.front()=12;
 fixture.envelope.tag.back()=19;
 fixture.envelope.ciphertext={0,42,255};
 const auto encoded=encode_record(fixture);
 const auto decoded=decode_record(encoded);
 if(decoded.identity.cluster!=fixture.identity.cluster||
    decoded.identity.tenant!=fixture.identity.tenant||
    decoded.identity.resource!=fixture.identity.resource||
    decoded.identity.version!=fixture.identity.version||
    decoded.envelope.key.provider_version!=fixture.envelope.key.provider_version||
    decoded.envelope.key.ciphertext!=fixture.envelope.key.ciphertext||
    decoded.envelope.nonce!=fixture.envelope.nonce||
    decoded.envelope.tag!=fixture.envelope.tag||
    decoded.envelope.ciphertext!=fixture.envelope.ciphertext||
    encoded!=encode_record(decoded))throw std::runtime_error("Portable vault record mismatch");
 for(std::size_t length=0;length<encoded.size();++length){
  try{
   decode_record(Bytes(encoded.begin(),encoded.begin()+length));
   throw std::runtime_error("Truncated vault record was accepted");
  }catch(const std::invalid_argument&){}
 }
 auto trailing=encoded;
 trailing.push_back(0);
 try{
  decode_record(trailing);
  throw std::runtime_error("Trailing vault record bytes were accepted");
 }catch(const std::invalid_argument&){}
 std::cout<<"PASS: portable vault ciphertext record and bounded decoding\n";
}
