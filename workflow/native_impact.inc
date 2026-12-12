// Included by native-raft-runtime.cpp after workflow and ontology helpers.
namespace workflow_impact {
using native_query::J;
using native_query::require;
using native_domain::Policy;
namespace dependencies = native_ontology_dependencies;

constexpr int max_scan = 1024;
constexpr const char* definition_policy = "WorkflowDefinition";
constexpr const char* case_policy = "WorkflowCase";

static dependencies::Node impact_node(const J& value) {
 require(value.is_array() && value.size() == 3, "Invalid workflow impact reference");
 if (value.at(0) == "operation")
  return {"operation", native_domain::sec_name(value.at(1)), native_domain::sec_name(value.at(2))};
 return dependencies::node(value);
}

static bool lookup(const std::string& op) { return op == "workflowImpact"; }

static J lookup_body(const J& input) {
 require(input.is_object() && input.contains("op") && input.contains("tenant") &&
         input.contains("catalog") && input.contains("node"), "Invalid workflow impact fields");
 const auto root = impact_node(input.at("node"));
 require(root.kind == "property" || root.kind == "rule" || root.kind == "class" || root.kind == "operation",
         "Workflow impact requires a property, rule, class, or registered operation");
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
 const dependencies::Node& root, J& paths, std::set<std::string>& issues) {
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
   if (root.kind == "operation") {
    bool operation_match = false;
    auto consider_source = [&](const J& mappings) {
     if (!mappings.is_object()) { issues.insert("unregistered-binding"); return; }
     for (auto item = mappings.begin(); item != mappings.end(); ++item) {
      if (!item.value().is_object() || !item.value().contains("sourceOperation")) continue;
      const auto& source = item.value().at("sourceOperation");
      if (!source.is_object() || !source.contains("operation") || !source.contains("version")) {
       issues.insert("unregistered-binding"); continue;
      }
      J scope = {{"tenant", tenant}, {"catalog", pin.at("catalog")}, {"version", pin.at("version")}};
      J resolved;
      try {
       resolved = secured_workflow::workflow_operation_registry::resolve(
           db, source, scope, revision, &policy, historical);
      } catch (const std::exception&) {
       issues.insert("unregistered-binding"); continue;
      }
      if (resolved.is_null()) { issues.insert("unregistered-binding"); continue; }
      if (source.at("operation") == root.id && source.at("version") == root.version)
       operation_match = true;
     }
    };
    if (task.contains("inputs")) consider_source(task.at("inputs"));
    else issues.insert("unregistered-binding");
    if (operation_match) matches.push_back(root);
   }
   for (const auto& [key, path] : reachable) {
    if (root.kind == "operation") break;
    const auto& node = path.back();
    if (node.version != ontology_version) continue;
    const bool rule = node.kind == "rule" && task.value("rule", std::string()) == node.id;
    if (rule || property_match(task, "inputs", node) || property_match(task, "outputs", node)) matches.push_back(node);
   }
   if (matches.empty()) continue;
   // Case position is based on every matched task, even when path details hit the output cap.
   definition.impacted_steps.emplace(step, dependencies::path_json(reachable.at(matches.front().key())));
   for (const auto& match : matches) {
    if (paths.size() >= limit) { issues.insert("path-limit"); break; }
    auto path = reachable.at(match.key());
    auto nodes = dependencies::path_json(path);
    nodes.push_back(J::array({"definition", visible.at("version"), visible.at("definition")}));
    paths.push_back({{"nodes", std::move(nodes)}, {"status", "resolved"}, {"step", step},
                     {"definitionRevision", visible.at("revision")}});
   }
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

static std::string external_position(const J& steps,const std::vector<std::string>& active,
                                     const std::set<std::string>& affected,std::size_t max_steps,
                                     std::map<std::string,std::string>* per_step=nullptr) {
 bool can=false, at=false;
 for(const auto& current:active) {
  std::string status="cannot-reach-affected-step";
  if(affected.count(current)){status="at-affected-step";at=true;}
  else {
   std::vector<std::pair<std::string,std::size_t>> queue{{current,0}};
   std::set<std::string> visited{current};
   bool found=false,limited=false;
   for(std::size_t i=0;i<queue.size()&&!found;++i) {
    if(queue.size()>4096){limited=true;break;}
    const auto& element=queue[i].first;
    const auto depth=queue[i].second;
    if(!steps.contains(element)||!steps.at(element).is_array()){limited=true;break;}
    for(const auto& target:steps.at(element)) {
     const auto next=target.get<std::string>();
     const auto next_depth=depth+1;
     if(affected.count(next)) {
      if(next_depth<=max_steps)found=true;
      else limited=true;
      break;
     }
     if(visited.insert(next).second) {
      if(next_depth>max_steps){limited=true;continue;}
      queue.emplace_back(next,next_depth);
     }
    }
   }
   if(limited)status="unknown";
   else if(found){status="can-reach-affected-step";can=true;}
  }
  if(per_step)(*per_step)[current]=status;
 }
 if(at)return "at-affected-step";
 if(can)return "can-reach-affected-step";
 if(per_step)for(const auto& item:*per_step)if(item.second=="unknown")return "unknown";
 return "cannot-reach-affected-step";
}

static bool project_external_details(const J& details,const std::string& engine,const J& checkpoint,
 const J& body,const Policy& policy,bool historical,dependencies::Graph& ontology_graph,
 const std::map<std::string,std::vector<dependencies::Node>>& reachable,J& paths,J& cases,
 std::set<std::string>& issues) {
 const auto tenant=body.at("tenant").get<std::string>();
 const auto catalog=body.at("catalog").get<std::string>();
 const auto status=checkpoint.at("status").get<std::string>();
 std::map<std::string,J> definitions;
 std::map<std::string,std::set<std::string>> affected;
 bool filtered=false;
 const auto& source=details.at("definitions");
 for(const auto& raw:source) {
  if(raw.at("catalog")!=catalog)continue;
  const auto id=raw.at("definition").get<std::string>();
  const auto version=raw.at("version").get<std::string>();
  const auto key=id+"\n"+version;
  J definition={{"tenant",tenant},{"definition",id},{"version",version},{"revision",raw.at("revision")},
                {"catalog",catalog},{"graph",{{"steps",raw.at("steps")}}},
                {"bindings",{{"ontology",{{"catalog",catalog},{"version",raw.at("ontologyVersion")},
                                           {"publicationRevision",raw.at("publicationRevision")},
                                           {"schemaRevision",raw.at("schemaRevision")}}}}}};
  const auto visible=policy.read(definition_policy,definition,historical);
  if(!has_fields(visible,{"definition","version","revision","graph","bindings"})||
     !visible.at("graph").is_object()||!visible.at("graph").contains("steps")||
     !visible.at("bindings").is_object()||!visible.at("bindings").contains("ontology")||
     !visible.at("bindings").at("ontology").is_object()||
     !has_fields(visible.at("bindings").at("ontology"),{"catalog","version","publicationRevision","schemaRevision"})||
     visible.at("graph").at("steps")!=raw.at("steps"))
   {filtered=true;continue;}
  J authorized=raw;
  authorized["definition"]=visible.at("definition");
  authorized["version"]=visible.at("version");
  authorized["revision"]=visible.at("revision");
  authorized["steps"]=visible.at("graph").at("steps");
  authorized["ontologyVersion"]=visible.at("bindings").at("ontology").at("version");
  authorized["publicationRevision"]=visible.at("bindings").at("ontology").at("publicationRevision");
  authorized["schemaRevision"]=visible.at("bindings").at("ontology").at("schemaRevision");
  definitions.emplace(key,std::move(authorized));
 }
 for(const auto& dependency:details.at("dependencies")) {
  const auto source_node=dependencies::node(dependency.at("source"));
  const auto path=reachable.find(source_node.key());
  if(path==reachable.end())continue;
  if(paths.size()>=body.at("limit").get<std::size_t>()){
   issues.insert("external-impact-result-limit");break;
  }
  const auto def_key=dependency.at("definition").get<std::string>()+"\n"+
                     dependency.at("version").get<std::string>();
  auto found=definitions.find(def_key);
  if(found==definitions.end())continue;
  bool path_visible=true;
  const auto& external_path=dependency.at("path");
  for(std::size_t index=1;index<external_path.size();++index){
   const auto& reference=ontology_graph.get(dependencies::node(external_path[index]));
   if(!reference.visible||reference.value.is_null()){path_visible=false;break;}
  }
  if(!path_visible){filtered=true;continue;}
  const auto step=dependency.at("step").get<std::string>();
  affected[def_key].insert(step);
  auto nodes=dependencies::path_json(path->second);
  for(std::size_t index=1;index<external_path.size();++index)nodes.push_back(external_path[index]);
  nodes.push_back(J::array({"external-definition",dependency.at("version"),dependency.at("definition")}));
  paths.push_back({{"nodes",std::move(nodes)},{"status","resolved"},{"step",step},
                   {"definitionRevision",found->second.at("revision")},{"engine",engine},
                   {"checkpointSequence",checkpoint.at("sequence")},
                   {"checkpointTime",checkpoint.at("checkpointTime")},{"checkpointStatus",status}});
 }
 if(affected.empty()){
  if(filtered)issues.insert("external-details-policy-filtered");
  return filtered;
 }
 for(const auto& external_case:details.at("cases")) {
  if(cases.size()>=body.at("caseDepth").get<std::size_t>()){
   issues.insert("external-impact-result-limit");break;
  }
  const auto key=external_case.at("definition").get<std::string>()+"\n"+
                 external_case.at("version").get<std::string>();
  const auto def=definitions.find(key);
  const auto impacted=affected.find(key);
  if(def==definitions.end()||impacted==affected.end())continue;
  const auto& active=external_case.at("activeSteps");
  std::vector<std::string> active_steps;
  for(const auto& item:active)active_steps.push_back(item.get<std::string>());
  J state={{"tenant",tenant},{"instance",external_case.at("instance")},
           {"definition",external_case.at("definition")},{"version",external_case.at("version")},
           {"state",active_steps.front()},{"activeSteps",active},
           {"instanceRevision",external_case.at("instanceRevision")},
           {"dataRevision",external_case.at("dataRevision")},{"terminal",false}};
  const auto visible=policy.read(case_policy,state,historical);
  if(!has_fields(visible,{"instance","definition","version","state","instanceRevision","dataRevision","terminal","activeSteps"})||
     !visible.at("activeSteps").is_array()||visible.at("activeSteps")!=active)
   {filtered=true;continue;}
  std::map<std::string,std::string> per_step;
  const auto position=external_position(def->second.at("steps"),active_steps,impacted->second,
                                    body.at("caseDepth").get<std::size_t>(),&per_step);
  const bool partial_reachability=std::any_of(per_step.begin(),per_step.end(),
      [](const auto& item){return item.second=="unknown";});
  if(partial_reachability)issues.insert("external-case-reachability-incomplete");
  J reachability=J::array();
  for(const auto& step:active_steps)reachability.push_back({{"element",step},{"status",per_step.at(step)}});
  const auto migration=position=="cannot-reach-affected-step"?"safe-on-pinned-version":
                       position=="can-reach-affected-step"?"may-reach-affected-step":
                       position=="at-affected-step"?"waiting-at-affected-step":"unknown";
  cases.push_back({{"engine",engine},{"engineSourceRevision",checkpoint.at("sourceRevision")},
                   {"engineCheckpointTime",checkpoint.at("checkpointTime")},
                   {"instance",visible.at("instance")},
                   {"definition",{{"definition",visible.at("definition")},{"version",visible.at("version")},
                                  {"revision",def->second.at("revision")},{"catalog",catalog},
                                  {"ontologyVersion",def->second.at("ontologyVersion")},
                                  {"publicationRevision",def->second.at("publicationRevision")},
                                  {"schemaRevision",def->second.at("schemaRevision")}}},
                   {"step",visible.at("state")},{"activeSteps",visible.at("activeSteps")},
                   {"activeStepReachability",std::move(reachability)},{"position",position},
                   {"migrationStatus",migration},
                   {"reachability",position=="unknown"||partial_reachability?"partial":"resolved"},
                   {"instanceRevision",visible.at("instanceRevision")},{"sourceDataRevision",visible.at("dataRevision")},
                   {"checkpointSequence",checkpoint.at("sequence")},{"checkpointStatus",status}});
 }
 if(filtered)issues.insert("external-details-policy-filtered");
 return filtered;
}

static J external_checkpoints(Db& db,const J& body,const Policy& policy,I revision,I at,
 bool historical,dependencies::Graph& ontology_graph,
 const std::map<std::string,std::vector<dependencies::Node>>& reachable,J& paths,J& cases,std::set<std::string>& issues) {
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
  if(!has_fields(visible_registration,{"engine","catalog","subject","maxCheckpointAge"}))continue;
  auto stored=secured_workflow::record(db,secured_workflow::engine_checkpoints,key,revision);
  const auto pending=secured_workflow::record(db,secured_workflow::engine_uploads,key,revision);
  const bool newer_upload=!pending.is_null()&&
      (stored.is_null()||pending.value("sequence",I(0))>stored.at("sequence").get<I>());
  J feed={{"engine",visible_registration.at("engine")},{"catalog",visible_registration.at("catalog")}};
  if(stored.is_null()){
   feed["status"]=newer_upload?"incomplete":"absent";
   issues.insert(newer_upload?"external-engine-checkpoint-incomplete":"external-engine-checkpoint-absent");
   feeds.push_back(std::move(feed));continue;
  }
  stored["tenant"]=tenant;
  const auto visible=policy.read("WorkflowEngineCheckpoint",stored,historical);
  if(!has_fields(visible,{"sequence","checkpointTime","sourceRevision","dependenciesComplete",
                          "definitionsComplete","casesComplete","dependencyCount","definitionCount","caseCount",
                          "sequenceGap","details","committedRevision"})){
   feed["status"]="unavailable";
   issues.insert("external-engine-checkpoint-policy-filtered");
   feeds.push_back(std::move(feed));continue;
  }
  const auto checkpoint_time=visible.at("checkpointTime").get<I>();
  const auto max_age=visible_registration.at("maxCheckpointAge").get<I>();
  const auto age=at-checkpoint_time;
  std::string status;
  if(age<0)status="incomplete";
  else if(age>max_age)status="stale";
  else if(!visible.at("dependenciesComplete").get<bool>()||
          !visible.at("definitionsComplete").get<bool>()||
          !visible.at("casesComplete").get<bool>()||
          visible.at("sequenceGap").get<bool>()||newer_upload)status="incomplete";
  else status="current";
  feed["status"]=status;
  feed["sequence"]=visible.at("sequence");
  feed["checkpointTime"]=checkpoint_time;
  feed["sourceRevision"]=visible.at("sourceRevision");
  feed["raftRevision"]=visible.at("committedRevision");
  feed["maxCheckpointAge"]=max_age;
  if(status=="stale")issues.insert("external-engine-checkpoint-stale");
  else if(status=="incomplete")issues.insert("external-engine-checkpoint-incomplete");
  if(status=="current"){
   J projected=visible;projected["status"]=status;
   if(project_external_details(visible.at("details"),visible_registration.at("engine"),projected,
                                                 body,policy,historical,ontology_graph,
                                                 reachable,paths,cases,issues))
    feed["status"]="incomplete";
  }
  feeds.push_back(std::move(feed));
 }
 return feeds;
}

static J external_task_observation(Db& db,const std::string& tenant,const std::string& instance,
 const Policy& policy,I revision,I fence,I at,bool historical) {
 Statement rows(db.db,"SELECT entity_key,value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                       "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? "
                       "AND (valid_to IS NULL OR valid_to>?) ORDER BY entity_key LIMIT ?");
 rows.text(1,secured_workflow::engine_registrations);rows.text(2,tenant+"/");rows.text(3,tenant+"0");
 rows.integer(4,revision);rows.integer(5,revision);rows.integer(6,at);rows.integer(7,at);
 rows.integer(8,max_scan+1);
 std::vector<J> observations;
 int scanned=0;
 while(rows.row()){
  if(++scanned>max_scan)return nullptr;
  const auto key=rows.str(0);
  auto registration=J::parse(rows.str(1));
  if(registration.value("tenant",std::string())!=tenant)continue;
  registration["tenant"]=tenant;
  const auto visible_registration=policy.read("WorkflowEngineRegistration",registration,historical);
  if(!has_fields(visible_registration,{"engine","catalog","maxCheckpointAge"}))continue;
  const auto stored=secured_workflow::record(db,secured_workflow::engine_checkpoints,key,revision);
  if(stored.is_null())continue;
  // Registration IDs can be rebound to a different catalog. Never serve a checkpoint
  // captured under the previous registration as if it belonged to the new catalog.
  if(stored.value("tenant",std::string())!=tenant||
     stored.value("engine",std::string())!=visible_registration.at("engine").get<std::string>()||
     stored.value("catalog",std::string())!=visible_registration.at("catalog").get<std::string>())continue;
  auto checkpoint_row=stored;
  checkpoint_row["tenant"]=tenant;
  const auto visible=policy.read("WorkflowEngineCheckpoint",checkpoint_row,historical);
  if(!has_fields(visible,{"sequence","checkpointTime","sourceRevision","dependenciesComplete",
                          "definitionsComplete","casesComplete","sequenceGap","details","committedRevision"}))
   continue;
  const auto pending=secured_workflow::record(db,secured_workflow::engine_uploads,key,revision);
  const bool newer_upload=!pending.is_null()&&pending.value("sequence",I(0))>visible.at("sequence").get<I>();
  const I checkpoint_time=visible.at("checkpointTime").get<I>();
  const I age=at-checkpoint_time;
  std::string source_status;
  if(age<0)source_status="incomplete";
  else if(age>visible_registration.at("maxCheckpointAge").get<I>())source_status="stale";
  else if(!visible.at("dependenciesComplete").get<bool>()||
          !visible.at("definitionsComplete").get<bool>()||
          !visible.at("casesComplete").get<bool>()||
          visible.at("sequenceGap").get<bool>()||newer_upload)source_status="incomplete";
  else source_status="current";
  const auto& details=visible.at("details");
  if(!details.is_object()||!details.contains("cases")||!details.at("cases").is_array())continue;
  for(const auto& item:details.at("cases")){
   if(item.value("instance",std::string())!=instance)continue;
   const auto state_name=item.at("activeSteps").at(0);
   J state={{"tenant",tenant},{"instance",instance},{"definition",item.at("definition")},
            {"version",item.at("version")},{"state",state_name},{"activeSteps",item.at("activeSteps")},
            {"instanceRevision",item.at("instanceRevision")},{"dataRevision",item.at("dataRevision")},
            {"terminal",false},{"source","external-engine"}};
   const auto visible_state=policy.read(case_policy,state,historical);
   if(!has_fields(visible_state,{"instance","definition","version","state","activeSteps","instanceRevision","dataRevision","terminal"})||
      visible_state.at("activeSteps")!=item.at("activeSteps"))
    // A matching case whose required fields are masked makes feed identity ambiguous.
    // Do not fall back to another feed that happens to expose the same instance.
    return nullptr;
   const I committed=visible.at("committedRevision").get<I>();
   observations.push_back({
    {"state",visible_state},
    {"checkpoint",{{"kind","external-engine"},{"observedRevision",committed},{"fenceRevision",fence},
                   {"freshness",historical?"historical":source_status},{"sourceFreshness",source_status},
                   {"engine",visible_registration.at("engine")},{"catalog",visible_registration.at("catalog")},
                   {"sequence",visible.at("sequence")},{"checkpointTime",checkpoint_time},
                   {"sourceRevision",visible.at("sourceRevision")},{"sourceDataRevision",item.at("dataRevision")},
                   {"maxCheckpointAge",visible_registration.at("maxCheckpointAge")},
                   {"dependenciesComplete",visible.at("dependenciesComplete")},
                   {"definitionsComplete",visible.at("definitionsComplete")},
                   {"casesComplete",visible.at("casesComplete")},{"sequenceGap",visible.at("sequenceGap")}}},
    {"actions",J::array()},{"proposalActions",J::array()}});
  }
 }
 if(observations.size()!=1)return nullptr;
 J result={{"tenant",tenant},{"instance",instance}};
 result.update(observations.front());
 return result;
}

static J read(Db& db, const J& body, const std::string& actor, const Policy& policy, I fence, I now) {
 const bool revision_pinned = body.value("revisionPinned", false);
 const auto revision = revision_pinned ? body.at("revision").get<I>() : fence;
 const auto at = body.value("at", now);
 require(revision <= fence, "Unavailable workflow impact coordinate");
 const bool historical = revision_pinned || body.contains("at");
 const auto root = impact_node(body.at("node"));
 const bool operation_root = root.kind == "operation";
 dependencies::Graph graph(db, revision, body, actor, policy.admin());
 if (operation_root) {
  J reference = {{"operation", root.id}, {"version", root.version}};
  J registry_scope = {{"tenant", body.at("tenant")}, {"operation", root.id}, {"version", root.version}};
  const auto registered = secured_workflow::workflow_operation_registry::record(db, registry_scope, revision);
  if (registered.is_null() || registered.value("catalog", std::string()) != body.at("catalog").get<std::string>())
   return nullptr;
  const auto visible = policy.read("WorkflowOperation", registered, historical);
  if (!visible.is_object() || visible.value("operation", std::string()) != root.id ||
      visible.value("version", std::string()) != root.version) return nullptr;
  const J ontology_query = {{"op", "ontologyGet"}, {"tenant", body.at("tenant")},
                            {"catalog", registered.at("catalog")},
                            {"version", registered.at("ontologyVersion")}};
  if (!native_ontology::allowed(policy, ontology_query)) return nullptr;
  J scope = {{"tenant", body.at("tenant")}, {"catalog", registered.at("catalog")},
             {"version", registered.at("ontologyVersion")}};
  if (secured_workflow::workflow_operation_registry::resolve(db, reference, scope, revision,
                                                               &policy, historical).is_null()) return nullptr;
 } else {
  const auto& first = graph.get(root);
  if (!first.visible || first.value.is_null()) return nullptr;
 }
 std::map<std::string, std::vector<dependencies::Node>> reachable{{root.key(), {root}}};
 J paths = J::array();
 std::set<std::string> issues;
 if (!operation_root) {
  const auto walk = dependencies::walk(graph, root, true, body.at("depth").get<int>(), body.at("limit").get<int>());
  if (!walk.complete) issues.insert("dependency-incomplete");
  for (const auto& path : walk.paths) {
   if (std::string_view(path.status) == "resolved") reachable.emplace(path.nodes.back().key(), path.nodes);
   paths.push_back({{"nodes", dependencies::path_json(path.nodes)}, {"status", path.status}});
  }
 }
 const auto definitions = impact_definitions(db, body, policy, revision, historical, reachable, root, paths, issues);
 auto cases = impact_cases(db, body, policy, revision, at, definitions, historical, issues);
 J external_feeds = J::array();
 if (!operation_root)
  external_feeds = external_checkpoints(db,body,policy,revision,at,historical,graph,reachable,paths,cases,issues);
 return {{"tenant", body.at("tenant")}, {"catalog", body.at("catalog")}, {"root", root.json()},
         {"dataRevision", revision}, {"at", at},
         {"checkpoint", {{"kind", "raft-journal"}, {"revision", fence}}},
         {"freshness", {{"status", historical ? "historical" : "current"},
                         {"checkpointRevision", fence}, {"dataRevision", revision}}},
         {"coverage", {{"complete", issues.empty()}, {"scope", "authorized-registered-bindings"},
                       {"subprocesses", "single-start-embedded-scopes"},
                        {"externalEngines", operation_root ? "not-applicable" :
                            (external_feeds.empty() ? "none-visible" : "visible-registered")},
                       {"externalCheckpoints", std::move(external_feeds)}, {"issues", issues}}},
         {"paths", std::move(paths)}, {"cases", std::move(cases)}};
}
}

