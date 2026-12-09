#pragma once

#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>

namespace raft_identity {
inline std::string genesis_binding(int initial,const std::string& certificates,const std::string& keys){
 return std::to_string(initial)+":"+certificates+":"+keys;
}
inline unsigned configured_empty_slots(int initial){
 const char* configured=std::getenv("RAFTDB_GENESIS_EMPTY_MASK");
 if(!configured)return 0;
 const char* rotation=std::getenv("RAFTDB_ROTATION_EXPERIMENT");
 std::string_view input(configured);
 unsigned mask=0;
 auto result=std::from_chars(input.data(),input.data()+input.size(),mask);
 if(!rotation||std::string_view(rotation)!="1"||initial<3||initial>7||
    result.ec!=std::errc{}||result.ptr!=input.data()+input.size()||
    !mask||mask>=128||input.front()=='0'||(mask&((1u<<initial)-1)))
  throw std::runtime_error("Invalid empty-slot genesis configuration");
 return mask;
}
}
