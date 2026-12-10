#pragma once
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace raftdb::workflow::publication {
inline constexpr const char* format="raftdb-bpmn-bundle-v1";
inline constexpr const char* token_format="raftdb-bpmn-token-bundle-v1";
inline constexpr int part_bytes=96;
inline constexpr int max_parts=2048;
inline constexpr std::size_t max_bytes=part_bytes*max_parts;
inline constexpr const char* alphabet="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

inline bool path(std::string_view value){
 if(value.empty()||value.size()>256||value.front()=='/'||value.back()=='/')return false;
 for(unsigned char c:value)if(c<32||c==127||c=='\\'||c==':')return false;
 std::size_t start=0;
 while(start<value.size()){
  auto end=value.find('/',start);
  if(end==value.npos)end=value.size();
  auto item=value.substr(start,end-start);
  if(item.empty()||item=="."||item=="..")return false;
  start=end+1;
 }
 return true;
}
inline std::string base64(std::string_view source){
 std::string result;result.reserve((source.size()+2)/3*4);
 for(std::size_t i=0;i<source.size();i+=3){
  unsigned value=unsigned(static_cast<unsigned char>(source[i]))<<16;
  if(i+1<source.size())value|=unsigned(static_cast<unsigned char>(source[i+1]))<<8;
  if(i+2<source.size())value|=unsigned(static_cast<unsigned char>(source[i+2]));
  result+=alphabet[(value>>18)&63];result+=alphabet[(value>>12)&63];
  result+=i+1<source.size()?alphabet[(value>>6)&63]:'=';
  result+=i+2<source.size()?alphabet[value&63]:'=';
 }
 return result;
}
inline bool valid_base64(std::string_view data){
 if(data.empty()||data.size()%4!=0)return false;
 const std::string_view allowed(alphabet);
 const auto padding=data.substr(data.size()-2)=="=="?2u:data.back()=='='?1u:0u;
 const auto end=data.size()-padding;
 for(std::size_t i=0;i<end;++i)if(allowed.find(data[i])==allowed.npos)return false;
 const auto tail=allowed.find(data[end-1]);
 return padding==0||(padding==1?(tail&3)==0:(tail&15)==0);
}
inline std::string decode_base64(std::string_view data){
 if(!valid_base64(data))throw std::invalid_argument("Invalid workflow base64");
 std::string bytes;
 bytes.reserve(data.size()/4*3);
 const std::string_view symbols(alphabet);
 for(std::size_t i=0;i<data.size();i+=4){
  const auto a=static_cast<unsigned>(symbols.find(data[i]));
  const auto b=static_cast<unsigned>(symbols.find(data[i+1]));
  bytes+=static_cast<char>((a<<2)|(b>>4));
  if(data[i+2]=='=')break;
  const auto c=static_cast<unsigned>(symbols.find(data[i+2]));
  bytes+=static_cast<char>(((b&15)<<4)|(c>>2));
  if(data[i+3]=='=')break;
  const auto d=static_cast<unsigned>(symbols.find(data[i+3]));
  bytes+=static_cast<char>(((c&3)<<6)|d);
 }
 return bytes;
}
}
