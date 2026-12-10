#pragma once

#include "vault-provider-client.h"
#include <curl/curl.h>

namespace raftdb::vault {

class HttpsProviderTransport {
 using Curl=std::unique_ptr<CURL,decltype(&curl_easy_cleanup)>;
 using Url=std::unique_ptr<CURLU,decltype(&curl_url_cleanup)>;
 using Text=std::unique_ptr<char,decltype(&curl_free)>;
 struct CurlGlobal {
  const CURLcode status=curl_global_init(CURL_GLOBAL_DEFAULT);
  ~CurlGlobal(){if(status==CURLE_OK)curl_global_cleanup();}
 };

 std::string endpoint, ca_file, bearer;
 long timeout;

 static std::string endpoint_from(const std::string& origin){
  Url parsed(curl_url(),curl_url_cleanup);
  if(!parsed||origin.find('\0')!=std::string::npos||
     curl_url_set(parsed.get(),CURLUPART_URL,origin.c_str(),CURLU_DISALLOW_USER)!=CURLUE_OK)
   throw std::invalid_argument("Invalid vault gateway origin");
  auto part=[&](CURLUPart key){
   char* raw=nullptr;
   curl_url_get(parsed.get(),key,&raw,0);
   return Text(raw,curl_free);
  };
  const auto scheme=part(CURLUPART_SCHEME),path=part(CURLUPART_PATH);
  if(!scheme||std::string_view(scheme.get())!="https"||!path||std::string_view(path.get())!="/"||
     part(CURLUPART_QUERY)||part(CURLUPART_FRAGMENT))
   throw std::invalid_argument("Invalid vault gateway origin");
  if(curl_url_set(parsed.get(),CURLUPART_PATH,"/v1/execute",0)!=CURLUE_OK)
   throw std::invalid_argument("Invalid vault gateway endpoint");
  const auto url=part(CURLUPART_URL);
  if(!url)throw std::invalid_argument("Invalid vault gateway endpoint");
  return url.get();
 }

 static size_t collect(char* input,size_t size,size_t count,void* context){
  auto& bytes=*static_cast<std::string*>(context);
  if(size!=0&&count>(detail::vault_wire_limit-bytes.size())/size)return 0;
  try{bytes.append(input,size*count);}
  catch(...){return 0;}
  return size*count;
 }
public:
 HttpsProviderTransport(const std::string& origin,std::string trusted_ca_file,
                        std::string provider_bearer,long request_timeout_ms=8000):
  ca_file(std::move(trusted_ca_file)),bearer(std::move(provider_bearer)),timeout(request_timeout_ms){
  static const CurlGlobal curl;
  if(curl.status!=CURLE_OK)throw std::runtime_error("Vault TLS client unavailable");
  if(timeout<=0||bearer.empty()||bearer.size()>16384||
     !std::all_of(bearer.begin(),bearer.end(),[](char c){return detail::name_char(c)||c=='.'||c=='_'||c=='-';}))
   throw std::invalid_argument("Invalid vault gateway credential or request deadline");
  endpoint=endpoint_from(origin);
 }

 ProviderResponse operator()(const nlohmann::json& command)const{
  Curl handle(curl_easy_init(),curl_easy_cleanup);
  if(!handle)return {0,nullptr};
  using Headers=std::unique_ptr<curl_slist,decltype(&curl_slist_free_all)>;
  Headers headers(curl_slist_append(nullptr,"Content-Type: application/json"),curl_slist_free_all);
  if(!headers)return {0,nullptr};
  const auto payload=command.dump();
  std::string response;
  auto set=[&](CURLoption option,auto value){return curl_easy_setopt(handle.get(),option,value)==CURLE_OK;};
  if(!set(CURLOPT_URL,endpoint.c_str())||!set(CURLOPT_PROTOCOLS_STR,"https")||!set(CURLOPT_FOLLOWLOCATION,0L)||
     !set(CURLOPT_NOPROXY,"*")||!set(CURLOPT_HTTP_VERSION,static_cast<long>(CURL_HTTP_VERSION_1_1))||
     !set(CURLOPT_SSLVERSION,static_cast<long>(CURL_SSLVERSION_TLSv1_3))||
     !set(CURLOPT_SSL_VERIFYPEER,1L)||!set(CURLOPT_SSL_VERIFYHOST,2L)||
     (!ca_file.empty()&&!set(CURLOPT_CAINFO,ca_file.c_str()))||
     !set(CURLOPT_HTTPAUTH,static_cast<long>(CURLAUTH_BEARER))||!set(CURLOPT_XOAUTH2_BEARER,bearer.c_str())||
     !set(CURLOPT_HTTPHEADER,headers.get())||!set(CURLOPT_POSTFIELDS,payload.data())||
     !set(CURLOPT_POSTFIELDSIZE,static_cast<long>(payload.size()))||
     !set(CURLOPT_NOSIGNAL,1L)||!set(CURLOPT_TIMEOUT_MS,timeout)||
     !set(CURLOPT_WRITEFUNCTION,&collect)||!set(CURLOPT_WRITEDATA,&response))
   return {0,nullptr};
  if(curl_easy_perform(handle.get())!=CURLE_OK)return {0,nullptr};
  long status=0;
  if(curl_easy_getinfo(handle.get(),CURLINFO_RESPONSE_CODE,&status)!=CURLE_OK)return {0,nullptr};
  return {status,nlohmann::json::parse(response,nullptr,false)};
 }
};
}
