// Included by native-raft-runtime.cpp after workflow and ontology helpers.
namespace workflow_impact {
using native_query::J;
using native_query::require;
using native_domain::Policy;
namespace dependencies = native_ontology_dependencies;

constexpr int max_scan = 1024;
constexpr const char* definition_policy = "WorkflowDefinition";
constexpr const char* case_policy = "WorkflowCase";

static bool lookup(const std::string& op) { return op == "workflowImpact"; }

static J lookup_body(const J& input) {
 require(input.is_object() && input.contains("op") && input.contains("tenant") &&
         input.contains("catalog") && input.contains("node"), "Invalid workflow impact fields");
 const auto root = dependencies::node(input.at("node"));
 require(root.kind == "property" || root.kind == "rule", "Workflow impact requires a property or rule");
 J body = {{"op", "workflowImpact"}, {"tenant", native_domain::sec_name(input.at("tenant"))},
           {"catalog", native_domain::sec_name(input.at("catalog"))}, {"node", root.json()},
           {"depth", native_query::count(input.value("depth", J(12)), 1, 16)},
           {"caseDepth", native_query::count(input.value("caseDepth", J(64)), 1, 256)},
           {"limit", native_query::count(input.value("limit", J(64)), 1, 128)},
           {"revision", J(input.contains("revision") ? native_ontology_schema::revision(input.at("revision")) : I(0))},
           {"revisionPinned", input.contains("revision")}};
 if (input.contains("at")) body["at"] = native_query::instant(input.at("at"));
 require(input.size() == 4 + input.contains("revision") + input.contains("at") +
                         input.contains("depth") + input.contains("limit") + input.contains("caseDepth"),
         "Invalid workflow impact fields");
 return body;
}

static bool allowed(const Policy& policy, const J& body) {
 return dependencies::allowed(policy, body);
}

static bool has_fields(const J& value, std::initializer_list<const char*> fields) {
 return std::all_of(fields.begin(), fields.end(), [&](const char* field) { return value.contains(field); });
}

struct Definition {
 J pin, graph;
 bool token_program = false;
 J program;
 std::map<std::string, J> impacted_steps;
};

static bool property_match(const J& task, const std::string& direction, const dependencies::Node& node) {
 if (node.kind != "property" || !task.contains(direction) || !task.at(direction).is_object()) return false;
 for (auto item = task.at(direction).begin(); item != task.at(direction).end(); ++item)
  if (item.value().value("property", std::string()) == node.id) return true;
 return false;
}

static std::map<std::string, Definition> impact_definitions(Db& db, const J& body, const Policy& policy,
 I revision, bool historical, const std::map<std::string, std::vector<dependencies::Node>>& reachable,
 J& paths, std::set<std::string>& issues) {
 const auto tenant = body.at("tenant").get<std::string>();
 Statement rows(db.db, "SELECT entity_key,value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                       "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY entity_key LIMIT ?");
 rows.text(1, secured_workflow::definitions); rows.text(2, tenant + "/"); rows.text(3, tenant + "0");
 rows.integer(4, revision); rows.integer(5, revision); rows.integer(6, max_scan + 1);
 std::map<std::string, Definition> result;
 const auto limit = body.at("limit").get<std::size_t>();
 int scanned = 0;
 while (rows.row()) {
  if (++scanned > max_scan) { issues.insert("definition-scan-limit"); break; }
  auto record = J::parse(rows.str(1));
  const auto& key = rows.str(0);
  const auto first_slash = key.find('/'), second_slash = key.find('/', first_slash == std::string::npos ? first_slash : first_slash + 1);
  require(first_slash != std::string::npos && second_slash != std::string::npos, "Invalid workflow definition key");
  record["tenant"] = tenant;
  if (record.contains("graph") && record.at("graph").is_object()) {
   record["definition"] = record.at("graph").at("id").get<std::string>();
   record["version"] = record.at("graph").at("version").get<std::string>();
  } else {
   record["definition"] = key.substr(first_slash + 1, second_slash - first_slash - 1);
   record["version"] = key.substr(second_slash + 1);
  }
  const auto visible = policy.read(definition_policy, record, historical);
  if (!has_fields(visible, {"definition", "version", "revision"})) continue;
  const bool token_program = record.contains("program") && visible.contains("program");
  const bool graph_program = record.contains("graph") && record.at("graph").is_object() &&
                             visible.contains("graph") && visible.at("graph").is_object();
  if (!token_program && !graph_program) {
   if (!record.contains("bindings")) issues.insert("unregistered-binding");
   continue;
  }
  if (!record.contains("bindings")) { issues.insert("unregistered-binding"); continue; }
  if (!visible.contains("bindings")) continue;
  const auto& bindings = visible.at("bindings");
  if (!bindings.is_object() || !bindings.contains("ontology") || !bindings.at("ontology").is_object() ||
      !bindings.contains("tasks") || !bindings.at("tasks").is_array()) {
   issues.insert("unregistered-binding"); continue;
  }
  const auto& pin = bindings.at("ontology");
  if (pin.value("catalog", std::string()) != body.at("catalog")) continue;
  const auto ontology_version = pin.value("version", std::string());
  Definition definition{{{"definition", visible.at("definition")}, {"version", visible.at("version")},
                         {"revision", visible.at("revision")}, {"catalog", pin.at("catalog")},
                         {"ontologyVersion", pin.at("version")},
                         {"publicationRevision", pin.at("publicationRevision")}},
                        token_program ? J::object() : visible.at("graph").at("steps"),
                        token_program, token_program ? visible.at("program") : J(), {}};
  for (const auto& task : bindings.at("tasks")) {
   const auto step = task.at("element").get<std::string>();
   std::vector<dependencies::Node> matches;
   for (const auto& [key, path] : reachable) {
    const auto& node = path.back();
    if (node.version != ontology_version) continue;
    const bool rule = node.kind == "rule" && task.value("rule", std::string()) == node.id;
    if (rule || property_match(task, "inputs", node) || property_match(task, "outputs", node)) matches.push_back(node);
   }
   if (matches.empty()) continue;
   if (paths.size() >= limit) { issues.insert("path-limit"); continue; }
   const auto& match = matches.front();
   auto path = reachable.at(match.key());
   auto nodes = dependencies::path_json(path);
   nodes.push_back(J::array({"definition", visible.at("version"), visible.at("definition")}));
   paths.push_back({{"nodes", std::move(nodes)}, {"status", "resolved"}, {"step", step},
                    {"definitionRevision", visible.at("revision")}});
   definition.impacted_steps.emplace(step, dependencies::path_json(path));
  }
  if (!definition.impacted_steps.empty()) result.emplace(rows.str(0), std::move(definition));
 }
 return result;
}

static const char* position(const Definition& definition, const std::string& state) {
 if (definition.impacted_steps.count(state)) return "at-affected-step";
 std::vector<std::string> queue{state};
 std::set<std::string> visited{state};
 for (std::size_t i = 0; i < queue.size(); ++i) {
  if (!definition.graph.contains(queue[i]) || !definition.graph.at(queue[i]).is_object()) continue;
  for (auto item = definition.graph.at(queue[i]).begin(); item != definition.graph.at(queue[i]).end(); ++item) {
   const auto next = item.value().get<std::string>();
   if (definition.impacted_steps.count(next)) return "can-reach-affected-step";
   if (visited.insert(next).second) queue.push_back(next);
  }
 }
 return "cannot-reach-affected-step";
}

static J impact_cases(Db& db, const J& body, const Policy& policy, I revision, I at,
 const std::map<std::string, Definition>& definitions, bool historical, std::set<std::string>& issues) {
 J result = J::array();
 if (definitions.empty()) return result;
 const auto tenant = body.at("tenant").get<std::string>();
 const auto limit = body.at("limit").get<std::size_t>();
 auto cursor = tenant + "/";
 const auto upper = tenant + "0";
 for (int count = 0; count <= max_scan; ++count) {
  Statement next(db.db, "SELECT entity_key FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                        "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? ORDER BY entity_key LIMIT 1");
  next.text(1, secured_workflow::events); next.text(2, cursor); next.text(3, upper);
  next.integer(4, revision); next.integer(5, revision); next.integer(6, at);
  if (!next.row()) break;
  if (count == max_scan) { issues.insert("case-scan-limit"); break; }
  const auto key = next.str(0);
  const auto separator = key.rfind(':');
  require(separator != std::string::npos, "Invalid workflow journal key");
  const auto instance = key.substr(tenant.size() + 1, separator - tenant.size() - 1);
  cursor = key.substr(0, separator) + ";";
  const J identity = {{"tenant", tenant}, {"instance", instance}};
  const auto state = secured_workflow::case_state(db, identity, revision, at);
  if (state.is_null() || state.value("terminal", false)) continue;
  const auto found = definitions.find(secured_workflow::definition_id(state));
  if (found == definitions.end()) continue;
  const auto visible = policy.read(case_policy, state, historical);
  if (!has_fields(visible, {"instance", "definition", "version", "state", "instanceRevision", "dataRevision", "terminal"})) continue;
  if (result.size() >= limit) { issues.insert("case-limit"); break; }
  const auto& definition = found->second;
  J active_steps = J::array();
  J active_step_reachability = J::array();
  std::string case_position;
  std::string reachability = "resolved";
  if (!definition.token_program) {
   case_position = position(definition, visible.at("state"));
  } else {
#if defined(RAFTDB_BPMN_EXECUTION)
   const auto event_revision = visible.at("instanceRevision").get<I>();
   const auto event_key = secured_workflow::case_key(identity) + ":" + std::to_string(event_revision);
   Statement checkpoint_row(db.db, "SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=? "
                                   "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) LIMIT 1");
   checkpoint_row.text(1, secured_workflow::events); checkpoint_row.text(2, event_key);
   checkpoint_row.integer(3, revision); checkpoint_row.integer(4, revision);
   if (!checkpoint_row.row()) {
    issues.insert("token-checkpoint-unavailable");
    reachability = "unavailable"; case_position = "unknown";
   } else {
    const auto journal = J::parse(checkpoint_row.str(0));
    try {
     namespace bpmn = raftdb::workflow::bpmn;
     const auto program = bpmn::Program::compile(definition.program.at("sourceXml").get<std::string>(),
                                                 definition.pin.at("version").get<std::string>());
     const auto checkpoint = bpmn::checkpoint_json::decode(journal.at("checkpoint"));
     require(checkpoint.program == program.fingerprint() &&
             checkpoint.program == definition.program.at("fingerprint"),
             "Workflow impact checkpoint program mismatch");
     const auto execution = bpmn::Execution::restore(program, checkpoint);
     const auto snapshot = execution.snapshot();
     std::set<std::string> affected;
     for (const auto& [element, path] : definition.impacted_steps) affected.insert(element);
     bool affected_active = false, can_reach = false, unknown = false;
     J step_reachability = J::array();
     for (const auto& work : snapshot.work) {
      active_steps.push_back(work.element);
      std::string status;
      if (affected.count(work.element)) {
       affected_active = true;
       status = "at-affected-step";
      } else {
       const auto path = program.reachability_after(work.element, affected,
                                                     body.at("caseDepth").get<std::size_t>());
       switch (path.status) {
        case bpmn::Reachability::can_reach:
         can_reach = true;
         status = "can-reach-affected-step";
         break;
        case bpmn::Reachability::cannot_reach:
         status = "cannot-reach-affected-step";
         break;
        case bpmn::Reachability::unknown:
         unknown = true;
         status = "unknown";
         issues.insert("token-case-reachability-unknown");
         if (path.traversal_limit) issues.insert("token-case-traversal-limit");
         break;
       }
      }
      step_reachability.push_back({{"element", work.element}, {"status", status}});
     }
     if (unknown) reachability = "partial";
     if (affected_active) case_position = "at-affected-step";
     else if (can_reach) case_position = "can-reach-affected-step";
     else if (unknown || snapshot.work.empty()) {
      if (snapshot.work.empty()) issues.insert("token-case-reachability-unknown");
      reachability = "unknown";
      case_position = "unknown";
     } else case_position = "cannot-reach-affected-step";
     active_step_reachability = std::move(step_reachability);
    } catch (const std::exception&) {
     issues.insert("token-checkpoint-invalid");
     reachability = "unavailable"; case_position = "unknown";
    }
   }
#else
   issues.insert("token-runtime-unavailable");
   reachability = "unavailable"; case_position = "unknown";
#endif
  }
  J item = {{"instance", visible.at("instance")}, {"definition", definition.pin},
            {"step", visible.at("state")}, {"instanceRevision", visible.at("instanceRevision")},
            {"eventRevision", visible.at("dataRevision")}, {"position", case_position}};
  if (definition.token_program) {
   item["activeSteps"] = std::move(active_steps);
   item["activeStepReachability"] = std::move(active_step_reachability);
   item["reachability"] = reachability;
  }
  result.push_back(std::move(item));
 }
 return result;
}

static J external_checkpoints(Db& db,const J& body,const Policy& policy,I revision,I at,
                                  bool historical,std::set<std::string>& issues) {
 J feeds=J::array();
 const auto tenant=body.at("tenant").get<std::string>();
 const auto catalog=body.at("catalog").get<std::string>();
 Statement rows(db.db,"SELECT entity_key,value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                       "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? "
                       "AND (valid_to IS NULL OR valid_to>?) ORDER BY entity_key LIMIT ?");
 rows.text(1,secured_workflow::engine_registrations);rows.text(2,tenant+"/");rows.text(3,tenant+"0");
 rows.integer(4,revision);rows.integer(5,revision);rows.integer(6,at);rows.integer(7,at);
 rows.integer(8,max_scan+1);
 int scanned=0;
 while(rows.row()){
  if(++scanned>max_scan){issues.insert("external-engine-registration-scan-limit");break;}
  const auto key=rows.str(0);
  auto registration=J::parse(rows.str(1));
  if(registration.value("catalog",std::string())!=catalog)continue;
  registration["tenant"]=tenant;
  const auto visible_registration=policy.read("WorkflowEngineRegistration",registration,historical);
  if(!has_fields(visible_registration,{"engine","catalog","subject","maxCheckpointAge"})){
   issues.insert("external-engine-visibility-limited");continue;
  }
  auto checkpoint=secured_workflow::record(db,secured_workflow::engine_checkpoints,key,revision);
  J feed={{"engine",visible_registration.at("engine")},{"catalog",visible_registration.at("catalog")}};
  if(checkpoint.is_null()){
   feed["status"]="absent";
   issues.insert("external-engine-checkpoint-absent");
   feeds.push_back(std::move(feed));continue;
  }
  checkpoint["tenant"]=tenant;
  const auto visible_checkpoint=policy.read("WorkflowEngineCheckpoint",checkpoint,historical);
  if(!has_fields(visible_checkpoint,{"sequence","checkpointTime","sourceRevision","dependenciesComplete",
                                     "definitionsComplete","casesComplete","dependencyCount","definitionCount","caseCount","sequenceGap"})){
   feed["status"]="unavailable";
   issues.insert("external-engine-checkpoint-policy-filtered");
   feeds.push_back(std::move(feed));continue;
  }
  const auto checkpoint_time=visible_checkpoint.at("checkpointTime").get<I>();
  const auto max_age=visible_registration.at("maxCheckpointAge").get<I>();
  const auto age=at-checkpoint_time;
  std::string status;
  if(age<0)status="incomplete";
  else if(age>max_age)status="stale";
  else if(!visible_checkpoint.at("dependenciesComplete").get<bool>()||
          !visible_checkpoint.at("definitionsComplete").get<bool>()||
          !visible_checkpoint.at("casesComplete").get<bool>()||
          visible_checkpoint.at("sequenceGap").get<bool>())
   status="incomplete";
  else status="current";
  feed["status"]=status;
  feed["sequence"]=visible_checkpoint.at("sequence");
  feed["checkpointTime"]=checkpoint_time;
  feed["sourceRevision"]=visible_checkpoint.at("sourceRevision");
  feed["dependencyCount"]=visible_checkpoint.at("dependencyCount");
  feed["definitionCount"]=visible_checkpoint.at("definitionCount");
  feed["caseCount"]=visible_checkpoint.at("caseCount");
  feed["maxCheckpointAge"]=max_age;
  if(status=="stale")issues.insert("external-engine-checkpoint-stale");
  else if(status=="incomplete")issues.insert("external-engine-checkpoint-incomplete");
  else if(status=="current")
   // The feed currently advertises aggregate completeness only; individual external paths/cases
   // are not projected until their checkpoint detail format is supported.
   issues.insert("external-engine-impact-details-unavailable");
  feeds.push_back(std::move(feed));
 }
 return feeds;
}

static J read(Db& db, const J& body, const std::string& actor, const Policy& policy, I fence, I now) {
 const bool revision_pinned = body.value("revisionPinned", false);
 const auto revision = revision_pinned ? body.at("revision").get<I>() : fence;
 const auto at = body.value("at", now);
 require(revision <= fence, "Unavailable workflow impact coordinate");
 const bool historical = revision_pinned || body.contains("at");
 const auto root = dependencies::node(body.at("node"));
 dependencies::Graph graph(db, revision, body, actor, policy.admin());
 const auto& first = graph.get(root);
 if (!first.visible || first.value.is_null()) return nullptr;
 const auto walk = dependencies::walk(graph, root, true, body.at("depth").get<int>(), body.at("limit").get<int>());
 std::map<std::string, std::vector<dependencies::Node>> reachable{{root.key(), {root}}};
 J paths = J::array();
 std::set<std::string> issues;
 if (!walk.complete) issues.insert("dependency-incomplete");
 for (const auto& path : walk.paths) {
  if (std::string_view(path.status) == "resolved") reachable.emplace(path.nodes.back().key(), path.nodes);
  paths.push_back({{"nodes", dependencies::path_json(path.nodes)}, {"status", path.status}});
 }
 const auto definitions = impact_definitions(db, body, policy, revision, historical, reachable, paths, issues);
 auto cases = impact_cases(db, body, policy, revision, at, definitions, historical, issues);
 auto external_feeds = external_checkpoints(db,body,policy,revision,at,historical,issues);
 return {{"tenant", body.at("tenant")}, {"catalog", body.at("catalog")}, {"root", root.json()},
         {"dataRevision", revision}, {"at", at},
         {"checkpoint", {{"kind", "raft-journal"}, {"revision", fence}}},
         {"freshness", {{"status", historical ? "historical" : "current"},
                         {"checkpointRevision", fence}, {"dataRevision", revision}}},
         {"coverage", {{"complete", issues.empty()}, {"scope", "authorized-registered-bindings"},
                       {"subprocesses", "single-start-embedded-scopes"},
                       {"externalEngines", external_feeds.empty() ? "unregistered" : "registered"},
                       {"externalCheckpoints", std::move(external_feeds)}, {"issues", issues}}},
         {"paths", std::move(paths)}, {"cases", std::move(cases)}};
}
}

