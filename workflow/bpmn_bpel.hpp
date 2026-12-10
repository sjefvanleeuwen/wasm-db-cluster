#pragma once

#include <filesystem>
#include <string>

namespace raftdb::workflow::bpel {

struct Mapping {
 std::string process;
 std::string correlation_wsdl;
};

// WSDL imports stay relative to the generated process. A correlated process
// needs the local filename of its generated WSDL companion.
Mapping map_process(const std::filesystem::path& entry,const std::string& bindings_name={});

}
