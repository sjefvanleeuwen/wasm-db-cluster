#pragma once

#include "vault-envelope.h"
#include <dlfcn.h>
#include <p11-kit/pkcs11.h>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>

namespace raftdb::vault {

class Pkcs11Module {
 struct CloseLibrary {void operator()(void* value)const{dlclose(value);}};
 std::unique_ptr<void,CloseLibrary> library;
 CK_FUNCTION_LIST_PTR api=nullptr;

public:
 explicit Pkcs11Module(const std::string& module)
   :library(dlopen(module.c_str(),RTLD_NOW|RTLD_LOCAL)){
  if(!library)throw std::runtime_error("PKCS#11 module unavailable");
  auto entry=reinterpret_cast<CK_C_GetFunctionList>(dlsym(library.get(),"C_GetFunctionList"));
  if(!entry||entry(&api)!=CKR_OK||!api)throw std::runtime_error("PKCS#11 interface unavailable");
  CK_C_INITIALIZE_ARGS locking{};
  locking.flags=CKF_OS_LOCKING_OK;
  if(api->C_Initialize(&locking)!=CKR_OK)throw std::runtime_error("PKCS#11 initialization unavailable");
 }

 Pkcs11Module(const Pkcs11Module&)=delete;
 Pkcs11Module& operator=(const Pkcs11Module&)=delete;
 ~Pkcs11Module(){if(api)api->C_Finalize(nullptr);}
 CK_FUNCTION_LIST& functions()const{return *api;}

 CK_SLOT_ID slot(const std::string& serial)const{
  if(serial.empty()||serial.size()>16||serial.find('\0')!=std::string::npos)
   throw std::invalid_argument("Invalid PKCS#11 token serial");
  CK_ULONG count=0;
  if(api->C_GetSlotList(CK_TRUE,nullptr,&count)!=CKR_OK||count==0||count>1024)
   throw std::runtime_error("PKCS#11 token unavailable");
  std::vector<CK_SLOT_ID> slots(count);
  if(api->C_GetSlotList(CK_TRUE,slots.data(),&count)!=CKR_OK||count>slots.size())
   throw std::runtime_error("PKCS#11 token enumeration failed");
  std::optional<CK_SLOT_ID> result;
  for(CK_ULONG index=0;index<count;++index){
   CK_TOKEN_INFO info{};
   if(api->C_GetTokenInfo(slots[index],&info)!=CKR_OK||!(info.flags&CKF_TOKEN_INITIALIZED))continue;
   std::string name(reinterpret_cast<const char*>(info.serialNumber),sizeof info.serialNumber);
   while(!name.empty()&&name.back()==' ')name.pop_back();
   if(name!=serial)continue;
   if(result)throw std::runtime_error("PKCS#11 token serial is ambiguous");
   result=slots[index];
  }
  if(!result)throw std::runtime_error("PKCS#11 token unavailable");
  return *result;
 }
};

class Pkcs11KeyProvider final:public KeyProvider {
 struct SessionKey {
  CK_FUNCTION_LIST& api;
  CK_SESSION_HANDLE session;
  CK_OBJECT_HANDLE object;
  SessionKey(CK_FUNCTION_LIST& api,CK_SESSION_HANDLE session,CK_OBJECT_HANDLE object)
   :api(api),session(session),object(object){}
  SessionKey(const SessionKey&)=delete;
  SessionKey& operator=(const SessionKey&)=delete;
  ~SessionKey(){api.C_DestroyObject(session,object);}
 };

 std::shared_ptr<Pkcs11Module> module;
 CK_SESSION_HANDLE session=CK_INVALID_HANDLE;
 std::set<std::string> allowed_versions;
 std::string active;
 std::mutex guard;

 CK_FUNCTION_LIST& api()const{return module->functions();}

 CK_OBJECT_HANDLE wrapping_key(const std::string& version)const{
  if(!allowed_versions.count(version))throw std::runtime_error("Vault wrapping key version unavailable");
  CK_OBJECT_CLASS type=CKO_SECRET_KEY;
  CK_KEY_TYPE algorithm=CKK_AES;
  CK_BBOOL persisted=CK_TRUE;
  CK_ATTRIBUTE filters[]={{CKA_CLASS,&type,sizeof type},{CKA_KEY_TYPE,&algorithm,sizeof algorithm},
                          {CKA_TOKEN,&persisted,sizeof persisted},{CKA_ID,const_cast<char*>(version.data()),version.size()}};
  if(api().C_FindObjectsInit(session,filters,std::size(filters))!=CKR_OK)
   throw std::runtime_error("Vault wrapping-key lookup failed");
  CK_OBJECT_HANDLE found=CK_INVALID_HANDLE,extra=CK_INVALID_HANDLE;
  CK_ULONG count=0,more=0;
  const auto status=api().C_FindObjects(session,&found,1,&count);
  const auto next=(status==CKR_OK&&count==1)?api().C_FindObjects(session,&extra,1,&more):CKR_FUNCTION_FAILED;
  const auto final=api().C_FindObjectsFinal(session);
  if(status!=CKR_OK||next!=CKR_OK||final!=CKR_OK||count!=1||more!=0)
   throw std::runtime_error("Vault wrapping key unavailable or ambiguous");
  CK_ULONG length=0;
  CK_BBOOL sensitive=CK_FALSE,extractable=CK_TRUE,wrap=CK_FALSE,unwrap=CK_FALSE;
  CK_ATTRIBUTE attributes[]={{CKA_VALUE_LEN,&length,sizeof length},{CKA_SENSITIVE,&sensitive,sizeof sensitive},
   {CKA_EXTRACTABLE,&extractable,sizeof extractable},{CKA_WRAP,&wrap,sizeof wrap},{CKA_UNWRAP,&unwrap,sizeof unwrap}};
  if(api().C_GetAttributeValue(session,found,attributes,std::size(attributes))!=CKR_OK||
     length!=DataKey{}.size()||sensitive!=CK_TRUE||extractable!=CK_FALSE||wrap!=CK_TRUE||unwrap!=CK_TRUE)
   throw std::runtime_error("Vault wrapping key must be a protected AES-256 wrap and unwrap key");
  return found;
 }

public:
 Pkcs11KeyProvider(std::shared_ptr<Pkcs11Module> module,const std::string& token_serial,std::string_view pin,
                   std::set<std::string> versions,std::string active_version)
   :module(std::move(module)),allowed_versions(std::move(versions)),active(std::move(active_version)){
  if(!this->module||pin.empty()||pin.size()>1024||allowed_versions.empty()||
     std::any_of(allowed_versions.begin(),allowed_versions.end(),[](const auto& version){return !detail::name_valid(version);}))
   throw std::invalid_argument("Invalid PKCS#11 provider configuration");
  const auto slot=this->module->slot(token_serial);
  CK_MECHANISM_INFO mechanism{};
  if(api().C_GetMechanismInfo(slot,CKM_AES_KEY_WRAP,&mechanism)!=CKR_OK||
     (mechanism.flags&(CKF_WRAP|CKF_UNWRAP))!=(CKF_WRAP|CKF_UNWRAP))
   throw std::runtime_error("PKCS#11 token does not offer AES Key Wrap");
  if(api().C_OpenSession(slot,CKF_SERIAL_SESSION,nullptr,nullptr,&session)!=CKR_OK)
   throw std::runtime_error("PKCS#11 session unavailable");
  try{
   const auto result=api().C_Login(session,CKU_USER,reinterpret_cast<CK_UTF8CHAR_PTR>(const_cast<char*>(pin.data())),pin.size());
   // PKCS#11 login state is token-wide for an application. A second session
   // can therefore report USER_ALREADY_LOGGED_IN even when the supplied PIN
   // is correct and the first provider already authenticated this process.
   if(result!=CKR_OK&&result!=CKR_USER_ALREADY_LOGGED_IN)
    throw std::runtime_error("PKCS#11 authentication unavailable");
   (void)wrapping_key(active);
  }catch(...){api().C_CloseSession(session);throw;}
 }

 ~Pkcs11KeyProvider()override{api().C_CloseSession(session);}

 void activate(std::string version){
  std::lock_guard<std::mutex> lock(guard);
  (void)wrapping_key(version);
  active=std::move(version);
 }

 WrappedKey wrap(const DataKey& key)override{
  std::lock_guard<std::mutex> lock(guard);
  const auto root=wrapping_key(active);
  CK_OBJECT_CLASS type=CKO_SECRET_KEY;
  CK_KEY_TYPE algorithm=CKK_AES;
  CK_BBOOL session_only=CK_FALSE,yes=CK_TRUE;
  CK_ATTRIBUTE attributes[]={{CKA_CLASS,&type,sizeof type},{CKA_KEY_TYPE,&algorithm,sizeof algorithm},
   {CKA_TOKEN,&session_only,sizeof session_only},{CKA_PRIVATE,&yes,sizeof yes},{CKA_SENSITIVE,&yes,sizeof yes},
   {CKA_EXTRACTABLE,&yes,sizeof yes},{CKA_VALUE,const_cast<Byte*>(key.data()),key.size()}};
  CK_OBJECT_HANDLE object=CK_INVALID_HANDLE;
  if(api().C_CreateObject(session,attributes,std::size(attributes),&object)!=CKR_OK)
   throw std::runtime_error("Cannot import temporary vault data key");
  const SessionKey key_handle{api(),session,object};
  CK_MECHANISM suite{CKM_AES_KEY_WRAP,nullptr,0};
  WrappedKey output{active,Bytes(key.size()+8)};
  CK_ULONG size=output.ciphertext.size();
  if(api().C_WrapKey(session,&suite,root,key_handle.object,output.ciphertext.data(),&size)!=CKR_OK||
     size!=output.ciphertext.size())
   throw std::runtime_error("PKCS#11 wrapping unavailable");
  return output;
 }

 bool unwrap(const WrappedKey& wrapped,DataKey& key)override{
  if(wrapped.ciphertext.size()!=key.size()+8)return false;
  std::lock_guard<std::mutex> lock(guard);
  CK_OBJECT_HANDLE root=CK_INVALID_HANDLE;
  try{root=wrapping_key(wrapped.provider_version);}
  catch(const std::runtime_error&){return false;}
  CK_OBJECT_CLASS type=CKO_SECRET_KEY;
  CK_KEY_TYPE algorithm=CKK_AES;
  CK_BBOOL session_only=CK_FALSE,yes=CK_TRUE;
  CK_ATTRIBUTE attributes[]={{CKA_CLASS,&type,sizeof type},{CKA_KEY_TYPE,&algorithm,sizeof algorithm},
   {CKA_TOKEN,&session_only,sizeof session_only},{CKA_PRIVATE,&yes,sizeof yes},{CKA_SENSITIVE,&session_only,sizeof session_only},
   {CKA_EXTRACTABLE,&yes,sizeof yes}};
  CK_MECHANISM suite{CKM_AES_KEY_WRAP,nullptr,0};
  CK_OBJECT_HANDLE object=CK_INVALID_HANDLE;
  const auto unwrap_status=api().C_UnwrapKey(session,&suite,root,const_cast<Byte*>(wrapped.ciphertext.data()),wrapped.ciphertext.size(),
                       attributes,std::size(attributes),&object);
  if(unwrap_status!=CKR_OK)return false;
  const SessionKey key_handle{api(),session,object};
  detail::KeyBuffer unwrapped;
  CK_ATTRIBUTE value{CKA_VALUE,unwrapped.value.data(),unwrapped.value.size()};
  if(api().C_GetAttributeValue(session,key_handle.object,&value,1)!=CKR_OK||value.ulValueLen!=key.size())return false;
  key=unwrapped.value;
  return true;
 }
};
}
