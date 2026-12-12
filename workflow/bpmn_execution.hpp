#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace raftdb::workflow::bpmn {

using Scalar = std::variant<bool, double, std::string>;
using Values = std::map<std::string, Scalar>;
using Instant = std::int64_t;

enum class Reachability { can_reach, cannot_reach, unknown };
struct ReachabilityResult {
 Reachability status = Reachability::unknown;
 bool traversal_limit = false;
};

class Program {
 struct Data;
 std::shared_ptr<const Data> data_;
 explicit Program(std::shared_ptr<const Data> data);
 friend class Execution;

public:
 static Program load(const std::filesystem::path& entry, std::string version);
 static Program compile(const std::string& source, std::string version);

 const std::string& process() const;
 const std::string& version() const;
 const std::string& source() const;
 const std::string& fingerprint() const;
 bool has_element(const std::string& id) const;
 ReachabilityResult reachability_after(const std::string& element, const std::set<std::string>& targets,
                                       std::size_t max_depth) const;
};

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
 std::optional<Instant> due;
 bool correlated = false;
 std::uint64_t attached_to = 0;
 std::uint64_t scope = 0;
 std::uint64_t loop_counter = 0;
};

enum class Status { ready, waiting, blocked, completed, terminated, failed };

struct ScopeMarking {
 std::map<std::string,std::size_t> tokens;
 std::map<std::string,std::vector<std::string>> resetting;
};

struct SubprocessScope {
 std::string element;
 std::uint64_t parent;
 ScopeMarking marking;
 Values data;
};

struct ExecutionStep {
 Status status;
 std::vector<TraceEvent> trace;
 std::map<std::string, std::size_t> tokens;
 std::vector<Work> work;
 Values data;
 std::map<std::string,std::vector<std::string>> complex_waiting_for_reset;
 std::map<std::uint64_t,SubprocessScope> scopes;
 std::string error_code;
};

struct CheckpointWork {
 std::string element;
 Values inputs;
 std::uint64_t race;
 std::optional<Instant> due;
 std::uint64_t attached_to = 0;
 std::vector<std::string> fired_boundary_timers;
 std::uint64_t scope = 0;
 bool awaiting_reply = false;
 std::uint64_t loop_counter = 0;
};

struct CheckpointRace {
 std::string element;
 std::uint64_t scope = 0;
};

struct CheckpointCompletedActivity {
 std::string activity, handler;
 std::uint64_t scope = 0, order = 0;
};

struct CheckpointCompensationRun {
 std::string event;
 std::uint64_t scope = 0, activation = 0;
 std::vector<CheckpointCompletedActivity> pending;
 std::optional<CheckpointCompletedActivity> active;
};

struct Checkpoint {
 std::uint32_t format = 4;
 std::string program;
 bool started = false;
 std::uint64_t next_activation = 1;
 std::map<std::string,std::size_t> tokens;
 std::map<std::uint64_t,CheckpointWork> work;
 Values data;
 std::map<std::string,std::vector<std::string>> resetting;
 std::map<std::uint64_t,CheckpointRace> races;
 std::map<std::uint64_t,SubprocessScope> scopes;
 std::vector<CheckpointCompletedActivity> completed_activities;
 std::map<std::uint64_t,CheckpointCompensationRun> compensation_runs;
 std::map<std::uint64_t,std::uint64_t> compensation_work;
 std::uint64_t next_completion_order = 1;
 bool terminated = false;
 bool failed = false;
 std::string error_code;
};

// Actions advance a process to its next stable marking. An unsuccessful action
// leaves its tokens, variables, and outstanding work unchanged.
class Execution {
 struct Impl;
 std::unique_ptr<Impl> impl_;
 explicit Execution(std::unique_ptr<Impl> impl);

public:
 static Execution load(const std::filesystem::path& entry, std::string version);
 static Execution restore(const Program& program, const Checkpoint& checkpoint);
 explicit Execution(const Program& program);
 Execution(Execution&&) noexcept;
 Execution& operator=(Execution&&) noexcept;
 ~Execution();

 const std::string& process() const;
 const std::string& version() const;
 Checkpoint checkpoint() const;
 ExecutionStep snapshot() const;
 ExecutionStep start(const Values& input = {}, Instant effective = 0);
 // Selects an instantiated Exclusive Event-Based Gateway as this execution's start source.
 ExecutionStep start_from_event_gateway(const std::string& gateway, const Values& input = {},
                                        Instant effective = 0);
 ExecutionStep complete(std::uint64_t activation, const Values& output = {}, Instant effective = 0);
 ExecutionStep trigger(std::uint64_t activation, const std::string& reference, Instant effective = 0);
 ExecutionStep deliver(const std::string& message, const Values& payload, Instant effective = 0);
 ExecutionStep fire_timer(std::uint64_t activation, Instant effective, Instant observed);
};

}
