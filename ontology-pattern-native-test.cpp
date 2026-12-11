#define RAFTDB_SHACL_PATTERN_UNIT_TEST
#include "native-raft-runtime.cpp"
#include <cassert>
#include <string>

int main(){
 using native_ontology_interchange::string_pattern_matches;
 const std::string ascii(4096,'a');
 assert(string_pattern_matches("^a+$",ascii));
 assert(!string_pattern_matches("^a+$",ascii+"a"));

 const std::string emoji="\xF0\x9F\x99\x82";
 std::string astral;
 for(int index=0;index<4096;++index)astral+=emoji;
 assert(string_pattern_matches("^.+$",astral));
 assert(!string_pattern_matches("^.+$",astral+emoji));
}
