#pragma once
#include <array>
#include <deque>
#include <map>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

// Used only inside the authenticated HTTPS gateway. Native and the WASI
// sidecar both send the verified resume coordinates to the consensus worker.
class OntologyReadCursors {
 using J=nlohmann::json;
 struct Entry {std::string actor,selection;J resume;};
 std::map<std::string,Entry> entries;
 std::deque<std::string> issued;

 static std::string selection(const J& body){
  const auto canonical=body.dump();
  std::array<unsigned char,32> hash{};unsigned size=0;
  if(EVP_Digest(canonical.data(),canonical.size(),hash.data(),&size,EVP_sha256(),nullptr)!=1||size!=hash.size())
   throw std::runtime_error("Unable to bind ontology selection");
  return std::string(reinterpret_cast<const char*>(hash.data()),hash.size());
 }
 static std::string token(){
  std::array<unsigned char,24> random{};
  if(RAND_bytes(random.data(),random.size())!=1)throw std::runtime_error("Unable to create ontology cursor");
  std::string out;out.reserve(2*random.size());
  for(auto byte:random){out.push_back("0123456789abcdef"[byte>>4]);out.push_back("0123456789abcdef"[byte&15]);}
  return out;
 }
public:
 std::string prepare(J& body,const std::string& actor){
  if(body.contains("_resume"))throw std::runtime_error("Reserved cursor field");
  std::string cursor;
  if(body.contains("cursor")){
   cursor=body.at("cursor").get<std::string>();
   if(cursor.size()!=48)throw std::runtime_error("Invalid ontology cursor");
   body.erase("cursor");
  }
  auto digest=selection(body);
  if(!cursor.empty()){
   auto found=entries.find(cursor);
   if(found==entries.end()||found->second.actor!=actor||found->second.selection!=digest)
    throw std::runtime_error("Ontology cursor does not match this selection");
   body["_resume"]=found->second.resume;
  }
  return digest;
 }
 void publish(const std::string& actor,const std::string& digest,J& result){
  auto states=result.find("cursorStates");
  if(states==result.end())return;
  if(!states->is_object()||states->size()>64)throw std::runtime_error("Invalid ontology cursor response");
  J public_tokens=J::object();
  for(auto item=states->begin();item!=states->end();++item){
   std::string id;
   do{id=token();}while(entries.count(id));
   while(issued.size()>=256){entries.erase(issued.front());issued.pop_front();}
   entries.emplace(id,Entry{actor,digest,std::move(item.value())});
   issued.push_back(id);
   public_tokens[item.key()]=std::move(id);
  }
  result.erase(states);
  result["cursors"]=std::move(public_tokens);
 }
};
