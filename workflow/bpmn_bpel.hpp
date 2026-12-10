#pragma once

#include <filesystem>
#include <string>

namespace raftdb::workflow::bpel {

// Map one executable BPMN process to WS-BPEL. WSDL import locations remain
// relative to the generated document. An unsupported model raises a diagnostic.
std::string map_process(const std::filesystem::path& entry);

}
