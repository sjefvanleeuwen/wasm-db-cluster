#include "vault-pkcs11-provider.h"
#include <iostream>

namespace {
using namespace raftdb::vault;
constexpr std::string_view fixture="synthetic credential from a persistent vault token";
const Identity identity{"pkcs-cluster","tenant","fixture-resource",17};

struct WipeString {
 std::string& value;
 ~WipeString(){if(!value.empty())OPENSSL_cleanse(value.data(),value.size());}
};

void check(bool result,const char* message){if(!result)throw std::runtime_error(message);}

struct ProvisionSession {
 CK_FUNCTION_LIST& api;
 CK_SESSION_HANDLE handle=CK_INVALID_HANDLE;
 explicit ProvisionSession(CK_FUNCTION_LIST& api,CK_SLOT_ID slot):api(api){
  check(api.C_OpenSession(slot,CKF_SERIAL_SESSION|CKF_RW_SESSION,nullptr,nullptr,&handle)==CKR_OK,
        "Cannot open token provisioning session");
 }
 ~ProvisionSession(){api.C_CloseSession(handle);}
};

void provision(Pkcs11Module& module,const std::string& serial,std::string& pin){
 auto& api=module.functions();
 ProvisionSession session(api,module.slot(serial));
 check(api.C_Login(session.handle,CKU_USER,reinterpret_cast<CK_UTF8CHAR_PTR>(pin.data()),pin.size())==CKR_OK,
       "Cannot authenticate token provisioning");
 for(std::string id:{"token-1","token-2"}){
  CK_MECHANISM mechanism{CKM_AES_KEY_GEN,nullptr,0};
  CK_ULONG length=32;
  CK_BBOOL yes=CK_TRUE,no=CK_FALSE;
  CK_ATTRIBUTE attributes[]={{CKA_TOKEN,&yes,sizeof yes},{CKA_PRIVATE,&yes,sizeof yes},
   {CKA_SENSITIVE,&yes,sizeof yes},{CKA_EXTRACTABLE,&no,sizeof no},{CKA_WRAP,&yes,sizeof yes},
   {CKA_UNWRAP,&yes,sizeof yes},{CKA_VALUE_LEN,&length,sizeof length},{CKA_ID,id.data(),id.size()}};
  CK_OBJECT_HANDLE object=CK_INVALID_HANDLE;
  check(api.C_GenerateKey(session.handle,&mechanism,attributes,std::size(attributes),&object)==CKR_OK,
        "Cannot generate protected wrapping key");
  detail::KeyBuffer unwanted;
  CK_ATTRIBUTE value{CKA_VALUE,unwanted.value.data(),unwanted.value.size()};
  check(api.C_GetAttributeValue(session.handle,object,&value,1)==CKR_ATTRIBUTE_SENSITIVE&&
        value.ulValueLen==CK_UNAVAILABLE_INFORMATION,"Wrapping key value was readable");
 }
}

void emit_record(const Record& record){
 constexpr char hex[]="0123456789abcdef";
 for(const auto byte:encode_record(record))std::cout<<hex[byte>>4]<<hex[byte&15];
 std::cout<<'\n';
}

Record read_record(){
 std::string hex;
 check(static_cast<bool>(std::getline(std::cin,hex))&&!hex.empty()&&hex.size()%2==0&&
       hex.find_first_not_of("0123456789abcdef")==std::string::npos,"Invalid vault test record");
 Bytes bytes;
 for(std::size_t offset=0;offset<hex.size();offset+=2)
  bytes.push_back(static_cast<Byte>(std::stoul(hex.substr(offset,2),nullptr,16)));
 return decode_record(bytes);
}

void verify_secret(KeyProvider& provider,const Envelope& envelope){
 const auto secret=open(provider,identity,envelope);
 check(secret.bytes().size()==fixture.size()&&std::equal(fixture.begin(),fixture.end(),secret.bytes().begin()),
       "Vault token opened a different secret");
}
}

int main(int argc,char** argv){
 try{
  check(argc==4,"Usage: vault-pkcs11-test ACTION MODULE TOKEN_SERIAL");
  std::string pin;
  check(static_cast<bool>(std::getline(std::cin,pin)),"Token PIN required");
  const WipeString wipe{pin};
  const auto module=std::make_shared<Pkcs11Module>(argv[2]);
  const std::string command=argv[1],serial=argv[3];
  if(command=="provision"){
   provision(*module,serial,pin);
  }else if(command=="seal"){
   Pkcs11KeyProvider provider(module,serial,pin,{"token-1"},"token-1");
   Plaintext secret(fixture.size());
   std::copy(fixture.begin(),fixture.end(),secret.data());
   emit_record({identity,seal(provider,identity,secret)});
  }else if(command=="rotate"){
   Pkcs11KeyProvider provider(module,serial,pin,{"token-1","token-2"},"token-1");
   auto record=read_record();
   verify_secret(provider,record.envelope);
   provider.activate("token-2");
   record.envelope.key=rewrap(provider,record.envelope.key);
   check(record.envelope.key.provider_version=="token-2","Unexpected wrapping key version");
   emit_record(record);
  }else if(command=="verify"){
   Pkcs11KeyProvider provider(module,serial,pin,{"token-2"},"token-2");
   const auto record=read_record();
   verify_secret(provider,record.envelope);
   const auto old=read_record();
   detail::KeyBuffer output;
   check(!provider.unwrap(old.envelope.key,output.value),"A retired key version was accepted");
   auto tampered=record.envelope.key;
   tampered.ciphertext[0]^=1;
   check(!provider.unwrap(tampered,output.value),"Ciphertext tampering was accepted");
   check(record.envelope.nonce==old.envelope.nonce&&record.envelope.tag==old.envelope.tag&&
         record.envelope.ciphertext==old.envelope.ciphertext,"Rewrap changed secret ciphertext");
  }else if(command=="restore"){
   Pkcs11KeyProvider provider(module,serial,pin,{"token-1","token-2"},"token-2");
   const auto rotated=read_record();
   const auto original=read_record();
   check(rotated.envelope.key.provider_version=="token-2","Restored record has the wrong active key version");
   check(original.envelope.key.provider_version=="token-1","Restored record lost its original key version");
   verify_secret(provider,rotated.envelope);
   verify_secret(provider,original.envelope);
  }else if(command=="sessions"){
   Pkcs11KeyProvider first(module,serial,pin,{"token-1"},"token-1");
   Pkcs11KeyProvider second(module,serial,pin,{"token-1"},"token-1");
   Plaintext secret(fixture.size());
   std::copy(fixture.begin(),fixture.end(),secret.data());
   const auto envelope=seal(first,identity,secret);
   const auto opened=open(second,identity,envelope);
   check(opened.bytes().size()==fixture.size()&&
         std::equal(fixture.begin(),fixture.end(),opened.bytes().begin()),
         "A second PKCS#11 session could not open the secret");
  }else{
   throw std::invalid_argument("Invalid token test action");
  }
 }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
