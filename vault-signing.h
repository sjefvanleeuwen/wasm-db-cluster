#pragma once

#include "vault-record.h"

namespace raftdb::vault {

using Ed25519PublicKey=std::array<Byte,32>;
using Ed25519Signature=std::array<Byte,64>;

// Providers own the private key. The only key material returned by this ABI
// is the public verification key.
class SigningProvider {
public:
 virtual ~SigningProvider()=default;
 virtual Ed25519PublicKey generate(const Identity& identity)=0;
 virtual Ed25519Signature sign(const Identity& identity,const Bytes& message)=0;
 virtual bool verify(const Identity& identity,const Bytes& message,const Ed25519Signature& signature)=0;
};

}
