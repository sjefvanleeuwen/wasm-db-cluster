#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace raftdb::workflow::bpmn {

using Scalar = std::variant<bool, double, std::string>;
using Values = std::map<std::string, Scalar>;

struct TraceEvent {
 std::string type;
 std::string element;
 std::uint64_t activation = 0;
};

struct Work {
 std::uint64_t activation;
 std::string element;
 Values inputs;
 std::string trigger;
};

enum class Status { ready, waiting, blocked, completed };

struct ExecutionStep {
 Status status;
 std::vector<TraceEvent> trace;
 std::map<std::string, std::size_t> tokens;
 std::vector<Work> work;
 Values data;
 std::map<std::string,std::vector<std::string>> complex_waiting_for_reset;
};

// Actions advance a process to its next stable marking. An unsuccessful action
// leaves its tokens, variables, and outstanding work unchanged.
class Execution {
 struct Impl;
 std::unique_ptr<Impl> impl_;
 explicit Execution(std::unique_ptr<Impl> impl);

public:
 static Execution load(const std::filesystem::path& entry, std::string version);
 Execution(Execution&&) noexcept;
 Execution& operator=(Execution&&) noexcept;
 ~Execution();

 const std::string& process() const;
 const std::string& version() const;
 ExecutionStep snapshot() const;
 ExecutionStep start(const Values& input = {});
 ExecutionStep complete(std::uint64_t activation, const Values& output = {});
 ExecutionStep trigger(std::uint64_t activation, const std::string& reference);
};

}
