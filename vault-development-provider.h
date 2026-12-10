#pragma once

#include "vault-envelope.h"
#include "vault-signing.h"
#include <algorithm>
#include <map>
#include <mutex>

namespace raftdb::vault {

// For tests and development on a trusted host. The keys are supplied by the
// caller. This provider never persists them or exposes a private key export.
class DevelopmentProvider final:public KeyProvider,public SigningProvider {
 using SigningKey=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
 using SignContext=std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)>;
 std::mutex guard;
 std::map<std::string,std::unique_ptr<detail::KeyBuffer>> keys;
 std::map<Bytes,SigningKey> signing_keys;
 std::string active;
public:
 void add(const std::string& version,const DataKey& wrapping_key){
  if(version.empty()||version.size()>128||version.find('\0')!=std::string::npos)
   throw std::invalid_argument("Invalid vault wrapping key version");
  auto owned=std::make_unique<detail::KeyBuffer>();
  owned->value=wrapping_key;
  std::lock_guard<std::mutex> lock(guard);
  if(!keys.emplace(version,std::move(owned)).second)throw std::invalid_argument("Vault wrapping key version already registered");
 }

 void activate(const std::string& version){
  std::lock_guard<std::mutex> lock(guard);
  if(!keys.count(version))throw std::invalid_argument("Unknown vault wrapping key");
  active=version;
 }

 WrappedKey wrap(const DataKey& key)override{
  std::lock_guard<std::mutex> lock(guard);
  const auto found=keys.find(active);
  if(found==keys.end())throw std::runtime_error("Vault wrapping key unavailable");
  detail::Cipher ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
  if(!ctx)throw std::runtime_error("Vault wrapping unavailable");
  EVP_CIPHER_CTX_set_flags(ctx.get(),EVP_CIPHER_CTX_FLAG_WRAP_ALLOW);
  WrappedKey output{active,Bytes(key.size()+16)};
  int used=0,final=0;
  if(EVP_EncryptInit_ex(ctx.get(),EVP_aes_256_wrap_pad(),nullptr,found->second->value.data(),nullptr)!=1||
     EVP_EncryptUpdate(ctx.get(),output.ciphertext.data(),&used,key.data(),key.size())!=1||
     EVP_EncryptFinal_ex(ctx.get(),output.ciphertext.data()+used,&final)!=1||
     used+final!=static_cast<int>(key.size()+8))throw std::runtime_error("Vault wrapping unavailable");
  output.ciphertext.resize(used+final);
  return output;
 }

 bool unwrap(const WrappedKey& wrapped,DataKey& key)override{
  if(wrapped.ciphertext.size()!=key.size()+8)return false;
  std::lock_guard<std::mutex> lock(guard);
  const auto found=keys.find(wrapped.provider_version);
  if(found==keys.end())return false;
  detail::Cipher ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
  if(!ctx)return false;
  EVP_CIPHER_CTX_set_flags(ctx.get(),EVP_CIPHER_CTX_FLAG_WRAP_ALLOW);
  Plaintext result(wrapped.ciphertext.size()+16);
  int used=0,final=0;
  if(EVP_DecryptInit_ex(ctx.get(),EVP_aes_256_wrap_pad(),nullptr,found->second->value.data(),nullptr)!=1||
     EVP_DecryptUpdate(ctx.get(),result.data(),&used,wrapped.ciphertext.data(),wrapped.ciphertext.size())!=1||
     EVP_DecryptFinal_ex(ctx.get(),result.data()+used,&final)!=1||
     used+final!=static_cast<int>(key.size()))return false;
  std::copy_n(result.data(),key.size(),key.data());
  return true;
 }

 Ed25519PublicKey generate(const Identity& identity)override{
  auto scope=detail::associated_data(identity);
  std::lock_guard<std::mutex> lock(guard);
  if(signing_keys.count(scope))throw std::invalid_argument("Vault signing key version already registered");
  SigningKey key(EVP_PKEY_Q_keygen(nullptr,nullptr,"ED25519"),EVP_PKEY_free);
  Ed25519PublicKey output{};
  auto size=output.size();
  if(!key||EVP_PKEY_get_raw_public_key(key.get(),output.data(),&size)!=1||size!=output.size())
   throw std::runtime_error("Vault signing key unavailable");
  signing_keys.emplace(std::move(scope),std::move(key));
  return output;
 }

 Ed25519Signature sign(const Identity& identity,const Bytes& message)override{
  if(message.size()>secret_limit)throw std::invalid_argument("Vault signing input exceeds its limit");
  const auto scope=detail::associated_data(identity);
  std::lock_guard<std::mutex> lock(guard);
  const auto found=signing_keys.find(scope);
  SignContext context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
  Ed25519Signature result{};
  auto size=result.size();
  if(found==signing_keys.end()||!context||
     EVP_DigestSignInit(context.get(),nullptr,nullptr,nullptr,found->second.get())!=1||
     EVP_DigestSign(context.get(),result.data(),&size,message.data(),message.size())!=1||size!=result.size())
   throw std::runtime_error("Vault signing unavailable");
  return result;
 }

 bool verify(const Identity& identity,const Bytes& message,const Ed25519Signature& signature)override{
  if(message.size()>secret_limit)return false;
  const auto scope=detail::associated_data(identity);
  std::lock_guard<std::mutex> lock(guard);
  const auto found=signing_keys.find(scope);
  SignContext context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
  return found!=signing_keys.end()&&context&&
         EVP_DigestVerifyInit(context.get(),nullptr,nullptr,nullptr,found->second.get())==1&&
         EVP_DigestVerify(context.get(),signature.data(),signature.size(),message.data(),message.size())==1;
 }
};

}
