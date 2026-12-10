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

inline Json encode(const Checkpoint& saved) {
 auto work = Json::array(), races = Json::array();
 for (const auto& [id,task] : saved.work) {
  Json active = {{"id",id},{"node",task.element},{"inputs",values(task.inputs)},{"race",task.race}};
  if (task.due) active["due"] = *task.due;
  if (task.attached_to) active["attachedTo"] = task.attached_to;
  if (!task.fired_boundary_timers.empty()) active["firedBoundaryTimers"] = task.fired_boundary_timers;
  work.push_back(std::move(active));
 }
 for (const auto& [id,gateway] : saved.races) races.push_back({{"id",id},{"node",gateway}});
 return {{"format",saved.format},{"program",saved.program},{"started",saved.started},
         {"next",saved.next_activation},{"tokens",saved.tokens},{"work",std::move(work)},
         {"data",values(saved.data)},{"resetting",saved.resetting},{"races",std::move(races)}};
}

inline Checkpoint decode(const Json& json) {
 if (!json.is_object() || json.size() != 9 || unsigned_number(json.at("format")) != 1)
  throw std::invalid_argument("unsupported BPMN checkpoint encoding");
 Checkpoint saved;
 saved.program = json.at("program").get<std::string>();
 saved.started = json.at("started").get<bool>();
 saved.next_activation = unsigned_number(json.at("next"));
 const auto& tokens = json.at("tokens");
 const auto& work = json.at("work");
 const auto& races = json.at("races");
 const auto& resetting = json.at("resetting");
 if (!tokens.is_object() || tokens.size() > 512 || !work.is_array() || work.size() > 1024 ||
     !races.is_array() || races.size() > work.size() || !resetting.is_object() || resetting.size() > 256)
  throw std::invalid_argument("invalid BPMN checkpoint collections");
 for (auto token = tokens.begin(); token != tokens.end(); ++token) {
  const auto count = unsigned_number(token.value());
  if (count < 1 || count > 1024) throw std::invalid_argument("invalid BPMN checkpoint token count");
  saved.tokens.emplace(token.key(),static_cast<std::size_t>(count));
 }
 for (const auto& task : work) {
  if (!task.is_object() || task.size() != 4u+task.contains("due")+task.contains("attachedTo")+
       task.contains("firedBoundaryTimers"))
   throw std::invalid_argument("invalid BPMN checkpoint work");
  const auto id = unsigned_number(task.at("id"));
  const auto due = task.contains("due") ? std::optional<Instant>(instant(task.at("due"))) : std::nullopt;
  CheckpointWork pending{task.at("node").get<std::string>(),values(task.at("inputs")),unsigned_number(task.at("race")),due,0,{}};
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
  if (!race.is_object() || race.size() != 2 || !saved.races.emplace(unsigned_number(race.at("id")),
      race.at("node").get<std::string>()).second)
   throw std::invalid_argument("invalid BPMN checkpoint event race");
 }
 saved.data = values(json.at("data"));
 for (auto gateway = resetting.begin(); gateway != resetting.end(); ++gateway) {
  if (!gateway.value().is_array() || gateway.value().size() > 512)
   throw std::invalid_argument("invalid BPMN checkpoint reset inputs");
  saved.resetting.emplace(gateway.key(),gateway.value().get<std::vector<std::string>>());
 }
 return saved;
}

inline const char* status_name(Status status) {
 switch (status) {
 case Status::ready: return "ready";
 case Status::waiting: return "waiting";
 case Status::blocked: return "blocked";
 case Status::completed: return "completed";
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
  work.push_back(std::move(active));
 }
 for (const auto& event : result.trace)
  trace.push_back({{"type",event.type},{"element",event.element},{"activation",event.activation}});
 return {{"work",std::move(work)},{"trace",std::move(trace)},{"tokens",result.tokens},
         {"data",values(result.data)},{"complexWaitingForReset",result.complex_waiting_for_reset}};
}

}
}
