#pragma once

#include "bpmn_execution.hpp"
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>

namespace raftdb::workflow::bpmn {
namespace checkpoint_json {

using Json = nlohmann::json;

inline std::uint64_t unsigned_number(const Json& value) {
 if (value.is_number_unsigned()) return value.get<std::uint64_t>();
 if (value.is_number_integer() && value.get<std::int64_t>() >= 0)
  return static_cast<std::uint64_t>(value.get<std::int64_t>());
 throw std::invalid_argument("expected nonnegative BPMN integer");
}

inline Instant instant(const Json& value) {
 if (!value.is_number_integer() || (value.is_number_unsigned() &&
     value.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<Instant>::max())))
  throw std::invalid_argument("expected BPMN instant");
 return value.get<Instant>();
}

inline Values values(const Json& json) {
 if (!json.is_object() || json.size() > 512) throw std::invalid_argument("expected BPMN scalar variables");
 Values result;
 for (auto item = json.begin(); item != json.end(); ++item) {
  const auto& value = item.value();
  if (value.is_boolean()) result.emplace(item.key(),value.get<bool>());
  else if (value.is_number() && std::isfinite(value.get<double>()))
   result.emplace(item.key(),value.get<double>());
  else if (value.is_string()) result.emplace(item.key(),value.get<std::string>());
  else throw std::invalid_argument("expected a BPMN scalar");
 }
 return result;
}

inline Json values(const Values& vars) {
 auto result = Json::object();
 for (const auto& [key,value] : vars)
  result[key] = std::visit([](const auto& scalar) -> Json { return scalar; },value);
 return result;
}

inline Json scopes(const std::map<std::uint64_t,SubprocessScope>& active) {
 auto encoded = Json::array();
 for (const auto& [id,scope] : active) {
  Json saved = {{"id",id},{"node",scope.element},{"parent",scope.parent},
                {"tokens",scope.marking.tokens},{"resetting",scope.marking.resetting}};
  if (!scope.data.empty()) saved["data"] = values(scope.data);
  encoded.push_back(std::move(saved));
 }
 return encoded;
}

inline std::uint64_t scope_id(const Json& item) {
 if (!item.contains("scope")) return 0;
 const auto id = unsigned_number(item.at("scope"));
 if (!id) throw std::invalid_argument("invalid embedded BPMN scope ID");
 return id;
}

inline Json encode(const Checkpoint& saved) {
 auto work = Json::array(), races = Json::array(), completed = Json::array(), runs = Json::array(), compensation_work = Json::array();
 for (const auto& [id,task] : saved.work) {
  Json active = {{"id",id},{"node",task.element},{"inputs",values(task.inputs)},{"race",task.race}};
  if (task.due) active["due"] = *task.due;
  if (task.attached_to) active["attachedTo"] = task.attached_to;
  if (!task.fired_boundary_timers.empty()) active["firedBoundaryTimers"] = task.fired_boundary_timers;
  if (task.scope) active["scope"] = task.scope;
  if (task.awaiting_reply) active["awaitingReply"] = true;
  if (task.loop_counter) active["loopCounter"] = task.loop_counter;
  work.push_back(std::move(active));
 }
 for (const auto& [id,race] : saved.races) {
  Json active = {{"id",id},{"node",race.element}};
  if (race.scope) active["scope"] = race.scope;
  races.push_back(std::move(active));
 }
 for (const auto& item : saved.completed_activities)
  completed.push_back({{"activity",item.activity},{"handler",item.handler},{"scope",item.scope},{"order",item.order}});
 for (const auto& [id,run] : saved.compensation_runs) {
  Json pending=Json::array();
  for (const auto& item : run.pending)
   pending.push_back({{"activity",item.activity},{"handler",item.handler},{"scope",item.scope},{"order",item.order}});
  Json active=nullptr;
  if (run.active) active={{"activity",run.active->activity},{"handler",run.active->handler},
                          {"scope",run.active->scope},{"order",run.active->order}};
  runs.push_back({{"id",id},{"event",run.event},{"scope",run.scope},{"activation",run.activation},
                  {"pending",std::move(pending)},{"active",std::move(active)}});
 }
 for (const auto& [activation,run] : saved.compensation_work)
  compensation_work.push_back({{"activation",activation},{"run",run}});
 Json result = {{"format",4},{"program",saved.program},{"started",saved.started},
         {"next",saved.next_activation},{"tokens",saved.tokens},{"work",std::move(work)},
         {"data",values(saved.data)},{"resetting",saved.resetting},{"races",std::move(races)},
         {"completedActivities",std::move(completed)},{"compensationRuns",std::move(runs)},
         {"compensationWork",std::move(compensation_work)},{"nextCompletionOrder",saved.next_completion_order}};
 if (!saved.scopes.empty()) result["scopes"] = scopes(saved.scopes);
 if (saved.terminated) result["terminated"] = true;
 if (saved.failed) { result["failed"] = true; result["errorCode"] = saved.error_code; }
 return result;
}

inline ScopeMarking marking(const Json& tokens, const Json& resetting) {
 if (!tokens.is_object() || tokens.size() > 512 || !resetting.is_object() || resetting.size() > 256)
  throw std::invalid_argument("invalid BPMN checkpoint marking");
 ScopeMarking saved;
 for (auto token = tokens.begin(); token != tokens.end(); ++token) {
  const auto count = unsigned_number(token.value());
  if (count < 1 || count > 1024) throw std::invalid_argument("invalid BPMN checkpoint token count");
  saved.tokens.emplace(token.key(),static_cast<std::size_t>(count));
 }
 for (auto gateway = resetting.begin(); gateway != resetting.end(); ++gateway) {
  if (!gateway.value().is_array() || gateway.value().size() > 512)
   throw std::invalid_argument("invalid BPMN checkpoint reset inputs");
  saved.resetting.emplace(gateway.key(),gateway.value().get<std::vector<std::string>>());
 }
 return saved;
}

inline Checkpoint decode(const Json& json) {
 if (!json.is_object() || !json.contains("format"))
  throw std::invalid_argument("unsupported BPMN checkpoint encoding");
 Checkpoint saved;
 const auto format=unsigned_number(json.at("format"));
 const bool has_failure = json.contains("failed") || json.contains("errorCode");
 if ((format!=1 && format!=2 && format!=3 && format!=4) ||
     (format<4 && has_failure) || json.contains("failed") != json.contains("errorCode") ||
     json.size() != (format==1 ? 9u : 13u)+json.contains("scopes")+json.contains("terminated")+
                    (has_failure ? 2u : 0u))
  throw std::invalid_argument("unsupported BPMN checkpoint encoding");
 saved.format=static_cast<std::uint32_t>(format);
 saved.program = json.at("program").get<std::string>();
 saved.started = json.at("started").get<bool>();
 if (json.contains("terminated")) {
  if (json.at("terminated") != true) throw std::invalid_argument("invalid BPMN termination state");
  saved.terminated = true;
 }
 if (json.contains("failed")) {
  if (json.at("failed") != true || !json.at("errorCode").is_string() ||
      json.at("errorCode").get<std::string>().empty() || json.at("errorCode").get<std::string>().size() > 128)
   throw std::invalid_argument("invalid BPMN failure state");
  saved.failed = true;
  saved.error_code = json.at("errorCode").get<std::string>();
 }
 saved.next_activation = unsigned_number(json.at("next"));
 const auto& work = json.at("work");
 const auto& races = json.at("races");
 if (!work.is_array() || work.size() > 1024 || !races.is_array() || races.size() > work.size())
  throw std::invalid_argument("invalid BPMN checkpoint collections");
 auto root = marking(json.at("tokens"),json.at("resetting"));
 saved.tokens = std::move(root.tokens);
 saved.resetting = std::move(root.resetting);
 if (json.contains("scopes")) {
  const auto& active = json.at("scopes");
  if (!active.is_array() || active.empty() || active.size() > work.size())
   throw std::invalid_argument("invalid BPMN checkpoint scopes");
  for (const auto& scope : active) {
   if (!scope.is_object() || scope.size() != 5u+scope.contains("data"))
    throw std::invalid_argument("invalid BPMN checkpoint scope");
   SubprocessScope nested{scope.at("node").get<std::string>(),unsigned_number(scope.at("parent")),
                          marking(scope.at("tokens"),scope.at("resetting")),
                          scope.contains("data") ? values(scope.at("data")) : Values{}};
   if (!saved.scopes.emplace(unsigned_number(scope.at("id")),std::move(nested)).second)
    throw std::invalid_argument("duplicate BPMN scope");
  }
 }
 for (const auto& task : work) {
  if (!task.is_object() || task.size() != 4u+task.contains("due")+task.contains("attachedTo")+
       task.contains("firedBoundaryTimers")+task.contains("scope")+task.contains("awaitingReply")+
       task.contains("loopCounter"))
   throw std::invalid_argument("invalid BPMN checkpoint work");
  const auto id = unsigned_number(task.at("id"));
  const auto due = task.contains("due") ? std::optional<Instant>(instant(task.at("due"))) : std::nullopt;
  CheckpointWork pending{task.at("node").get<std::string>(),values(task.at("inputs")),unsigned_number(task.at("race")),
                         due,0,{},scope_id(task)};
  if (task.contains("loopCounter")) {
   pending.loop_counter = unsigned_number(task.at("loopCounter"));
   if (!pending.loop_counter) throw std::invalid_argument("invalid BPMN standard loop counter");
  }
  if (task.contains("awaitingReply")) {
   if (task.at("awaitingReply") != true) throw std::invalid_argument("invalid BPMN choreography reply state");
   pending.awaiting_reply = true;
  }
  if (task.contains("attachedTo")) {
   pending.attached_to = unsigned_number(task.at("attachedTo"));
   if (!pending.attached_to) throw std::invalid_argument("invalid BPMN boundary owner");
  }
  if (task.contains("firedBoundaryTimers")) {
   const auto& fired = task.at("firedBoundaryTimers");
   if (!fired.is_array() || fired.empty() || fired.size() > 256)
    throw std::invalid_argument("invalid BPMN checkpoint fired boundary timers");
   pending.fired_boundary_timers = fired.get<std::vector<std::string>>();
  }
  if (!saved.work.emplace(id,std::move(pending)).second)
   throw std::invalid_argument("duplicate BPMN activation");
 }
 for (const auto& race : races) {
  if (!race.is_object() || race.size() != 2u+race.contains("scope") || !saved.races.emplace(unsigned_number(race.at("id")),
      CheckpointRace{race.at("node").get<std::string>(),scope_id(race)}).second)
   throw std::invalid_argument("invalid BPMN checkpoint event race");
 }
 saved.data = values(json.at("data"));
 if (format>=2) {
  saved.next_completion_order=unsigned_number(json.at("nextCompletionOrder"));
  const auto& completed=json.at("completedActivities");
  const auto& runs=json.at("compensationRuns");
  const auto& active=json.at("compensationWork");
  if (!completed.is_array() || completed.size()>1024 || !runs.is_array() || runs.size()>1024 ||
      !active.is_array() || active.size()>1024 || !saved.next_completion_order)
   throw std::invalid_argument("invalid BPMN compensation checkpoint collections");
  auto item=[](const Json& value) {
   if (!value.is_object() || value.size()!=4) throw std::invalid_argument("invalid BPMN completed activity checkpoint");
   return CheckpointCompletedActivity{value.at("activity").get<std::string>(),value.at("handler").get<std::string>(),
     unsigned_number(value.at("scope")),unsigned_number(value.at("order"))};
  };
  for (const auto& value:completed) saved.completed_activities.push_back(item(value));
  for (const auto& value:runs) {
   if (!value.is_object() || !value.at("pending").is_array() ||
       value.at("pending").size()>1024)
    throw std::invalid_argument("invalid active BPMN compensation checkpoint");
   if (!value.is_object() || (format<3 ? value.size()!=5 : value.size()!=6))
    throw std::invalid_argument("invalid active BPMN compensation checkpoint");
   CheckpointCompensationRun run{value.at("event").get<std::string>(),unsigned_number(value.at("scope")),
      unsigned_number(value.at("activation")),{},std::nullopt};
   for (const auto& pending:value.at("pending")) run.pending.push_back(item(pending));
   if (format>=3 && !value.at("active").is_null()) run.active=item(value.at("active"));
   if (!saved.compensation_runs.emplace(unsigned_number(value.at("id")),std::move(run)).second)
    throw std::invalid_argument("duplicate active BPMN compensation run");
  }
  for (const auto& value:active)
   if (!value.is_object() || value.size()!=2 ||
       !saved.compensation_work.emplace(unsigned_number(value.at("activation")),unsigned_number(value.at("run"))).second)
    throw std::invalid_argument("invalid active BPMN compensation handler");
 }
 return saved;
}

inline const char* status_name(Status status) {
 switch (status) {
 case Status::ready: return "ready";
 case Status::waiting: return "waiting";
 case Status::blocked: return "blocked";
 case Status::completed: return "completed";
 case Status::terminated: return "terminated";
 case Status::failed: return "failed";
 }
 throw std::logic_error("unrecognized BPMN execution state");
}

inline Json projection(const ExecutionStep& result) {
 auto work = Json::array(), trace = Json::array();
 for (const auto& task : result.work) {
  Json active = {{"activation",task.activation},{"element",task.element},{"inputs",values(task.inputs)}};
  if (!task.trigger.empty()) active["trigger"] = task.trigger;
  if (task.due) active["due"] = *task.due;
  if (task.correlated) active["correlated"] = true;
  if (task.attached_to) active["attachedTo"] = task.attached_to;
  if (task.scope) active["scope"] = task.scope;
  if (task.loop_counter) active["loopCounter"] = task.loop_counter;
  work.push_back(std::move(active));
 }
 for (const auto& event : result.trace)
  trace.push_back({{"type",event.type},{"element",event.element},{"activation",event.activation}});
 Json projection = {{"work",std::move(work)},{"trace",std::move(trace)},{"tokens",result.tokens},
         {"data",values(result.data)},{"complexWaitingForReset",result.complex_waiting_for_reset}};
 if (!result.error_code.empty()) projection["errorCode"] = result.error_code;
 if (!result.scopes.empty()) projection["scopes"] = scopes(result.scopes);
 return projection;
}

}
}
