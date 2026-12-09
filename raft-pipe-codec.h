#pragma once
#include <array>
#include <string>
#include <stdexcept>
#include <cstring>
namespace raft_pipe {
using Frame=std::array<unsigned char,552>;
inline std::string hex(const unsigned char* data,std::size_t n){static const char* h="0123456789abcdef";std::string out;out.reserve(n*2);for(std::size_t i=0;i<n;++i){out+=h[data[i]>>4];out+=h[data[i]&15];}return out;}
inline int nibble(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
inline Frame unhex(const std::string& s){Frame out{};if(s.size()!=out.size()*2)throw std::runtime_error("Invalid frame length");for(std::size_t i=0;i<out.size();++i){int a=nibble(s[i*2]),b=nibble(s[i*2+1]);if(a<0||b<0)throw std::runtime_error("Invalid frame hex");out[i]=static_cast<unsigned char>(a*16+b);}return out;}
inline int field(const Frame& f,int i){int v;std::memcpy(&v,f.data()+i*4,4);return v;}
inline bool valid_manifest(const std::string& s,int peers){if(s.rfind("tls13:",0)!=0||s.size()!=6+65u*peers)return false;for(int i=0;i<peers;++i){for(int j=0;j<64;++j)if(nibble(s[6+65*i+j])<0)return false;if(s[6+65*i+64]!=':')return false;}return true;}
}
