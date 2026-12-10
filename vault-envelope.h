#pragma once

#include "vault-record.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <memory>

namespace raftdb::vault {

class KeyProvider {
public:
 virtual ~KeyProvider()=default;
 virtual WrappedKey wrap(const DataKey& key)=0;
 virtual bool unwrap(const WrappedKey& wrapped,DataKey& key)=0;
};

class Plaintext {
 Bytes value;
public:
 explicit Plaintext(std::size_t length):value(length){}
 Plaintext(const Plaintext&)=delete;
 Plaintext& operator=(const Plaintext&)=delete;
 Plaintext(Plaintext&&)=default;
 ~Plaintext(){if(!value.empty())OPENSSL_cleanse(value.data(),value.size());}
 Byte* data(){return value.data();}
 const Bytes& bytes()const{return value;}
 void truncate(std::size_t length){
  if(length>value.size())throw std::runtime_error("Invalid vault plaintext length");
  if(length<value.size())OPENSSL_cleanse(value.data()+length,value.size()-length);
  value.resize(length);
 }
};

namespace detail {
struct KeyBuffer {
 DataKey value{};
 KeyBuffer()=default;
 KeyBuffer(const KeyBuffer&)=delete;
 KeyBuffer& operator=(const KeyBuffer&)=delete;
 ~KeyBuffer(){OPENSSL_cleanse(value.data(),value.size());}
};

using Cipher=std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)>;

}

inline Envelope seal(KeyProvider& provider,const Identity& identity,const Plaintext& input){
 const auto& plaintext=input.bytes();
 if(plaintext.size()>secret_limit)throw std::invalid_argument("Vault secret exceeds its size limit");
 const auto aad=detail::associated_data(identity);
 Envelope sealed;
 detail::KeyBuffer key;
 if(RAND_priv_bytes(key.value.data(),key.value.size())!=1||
    RAND_bytes(sealed.nonce.data(),sealed.nonce.size())!=1)throw std::runtime_error("Vault randomness unavailable");
 detail::Cipher ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
 int aad_used=0,used=0,final=0;
 sealed.ciphertext.resize(plaintext.size()+16);
 if(!ctx||EVP_EncryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,key.value.data(),sealed.nonce.data())!=1||
    EVP_EncryptUpdate(ctx.get(),nullptr,&aad_used,aad.data(),static_cast<int>(aad.size()))!=1||
    (!plaintext.empty()&&EVP_EncryptUpdate(ctx.get(),sealed.ciphertext.data(),&used,plaintext.data(),static_cast<int>(plaintext.size()))!=1)||
    EVP_EncryptFinal_ex(ctx.get(),sealed.ciphertext.data()+used,&final)!=1||
    EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_GET_TAG,sealed.tag.size(),sealed.tag.data())!=1)
  throw std::runtime_error("Vault encryption unavailable");
 sealed.ciphertext.resize(used+final);
 sealed.key=provider.wrap(key.value);
 if(!detail::valid(sealed.key))throw std::runtime_error("Vault wrapping result unavailable");
 return sealed;
}

inline Plaintext open(KeyProvider& provider,const Identity& identity,const Envelope& sealed){
 if(sealed.ciphertext.size()>secret_limit||!detail::valid(sealed.key))
  throw std::invalid_argument("Invalid vault envelope");
 const auto aad=detail::associated_data(identity);
 detail::KeyBuffer key;
 if(!provider.unwrap(sealed.key,key.value))throw std::runtime_error("Vault key unavailable");
 detail::Cipher ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
 int aad_used=0,used=0,final=0;
 auto tag=sealed.tag;
 Plaintext result(sealed.ciphertext.size()+16);
 if(!ctx||EVP_DecryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,key.value.data(),sealed.nonce.data())!=1||
    EVP_DecryptUpdate(ctx.get(),nullptr,&aad_used,aad.data(),static_cast<int>(aad.size()))!=1||
    (!sealed.ciphertext.empty()&&EVP_DecryptUpdate(ctx.get(),result.data(),&used,sealed.ciphertext.data(),static_cast<int>(sealed.ciphertext.size()))!=1)||
    EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_SET_TAG,tag.size(),tag.data())!=1||
    EVP_DecryptFinal_ex(ctx.get(),result.data()+used,&final)!=1)
  throw std::runtime_error("Vault envelope authentication failed");
 result.truncate(used+final);
 return result;
}

inline WrappedKey rewrap(KeyProvider& provider,const WrappedKey& previous){
 if(!detail::valid(previous))throw std::invalid_argument("Invalid vault wrapped key");
 detail::KeyBuffer key;
 if(!provider.unwrap(previous,key.value))throw std::runtime_error("Vault key unavailable");
 auto replacement=provider.wrap(key.value);
 if(!detail::valid(replacement)||replacement.provider_version==previous.provider_version)
  throw std::runtime_error("Vault replacement key version unavailable");
 return replacement;
}

}
