#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace raftdb::workflow {
namespace detail {

inline constexpr std::array<std::uint32_t,64> sha256_round_constants = {
 0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
 0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
 0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
 0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
 0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
 0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
 0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
 0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

inline std::uint32_t rotate_right(std::uint32_t value, unsigned count) {
 return (value >> count) | (value << (32-count));
}

inline void sha256_compress(std::array<std::uint32_t,8>& state, const std::uint8_t* block) {
 std::array<std::uint32_t,64> words{};
 for (std::size_t i=0;i<16;++i)
  words[i]=(std::uint32_t(block[i*4])<<24)|(std::uint32_t(block[i*4+1])<<16)|
           (std::uint32_t(block[i*4+2])<<8)|std::uint32_t(block[i*4+3]);
 for (std::size_t i=16;i<words.size();++i) {
  const auto x=words[i-15], y=words[i-2];
  const auto s0=rotate_right(x,7)^rotate_right(x,18)^(x>>3);
  const auto s1=rotate_right(y,17)^rotate_right(y,19)^(y>>10);
  words[i]=words[i-16]+s0+words[i-7]+s1;
 }
 auto a=state[0], b=state[1], c=state[2], d=state[3];
 auto e=state[4], f=state[5], g=state[6], h=state[7];
 for (std::size_t i=0;i<words.size();++i) {
  const auto sum1=rotate_right(e,6)^rotate_right(e,11)^rotate_right(e,25);
  const auto choice=(e&f)^(~e&g);
  const auto t1=h+sum1+choice+sha256_round_constants[i]+words[i];
  const auto sum0=rotate_right(a,2)^rotate_right(a,13)^rotate_right(a,22);
  const auto majority=(a&b)^(a&c)^(b&c);
  const auto t2=sum0+majority;
  h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
 }
 state[0]+=a; state[1]+=b; state[2]+=c; state[3]+=d;
 state[4]+=e; state[5]+=f; state[6]+=g; state[7]+=h;
}

} // namespace detail

// Small, dependency-free SHA-256 for deterministic workflow fingerprints.
inline std::array<std::uint8_t,32> sha256(std::string_view input) {
 std::array<std::uint32_t,8> state={
  0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
  0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
 };
 std::size_t offset=0;
 while (input.size()-offset>=64) {
  detail::sha256_compress(state,reinterpret_cast<const std::uint8_t*>(input.data()+offset));
  offset+=64;
 }
 std::array<std::uint8_t,64> tail{};
 const auto remaining=input.size()-offset;
 for (std::size_t i=0;i<remaining;++i) tail[i]=static_cast<std::uint8_t>(input[offset+i]);
 tail[remaining]=0x80;
 if (remaining>=56) {
  detail::sha256_compress(state,tail.data());
  tail.fill(0);
 }
 const auto bits=static_cast<std::uint64_t>(input.size())*8;
 for (unsigned i=0;i<8;++i) tail[63-i]=static_cast<std::uint8_t>(bits>>(i*8));
 detail::sha256_compress(state,tail.data());
 std::array<std::uint8_t,32> digest{};
 for (std::size_t i=0;i<state.size();++i)
  for (unsigned j=0;j<4;++j) digest[i*4+j]=static_cast<std::uint8_t>(state[i]>>(24-j*8));
 return digest;
}

} // namespace raftdb::workflow
