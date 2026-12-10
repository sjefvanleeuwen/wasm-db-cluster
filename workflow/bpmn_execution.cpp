#include "bpmn_execution.hpp"
#include "bpmn_document.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <libxml/xpathInternals.h>

namespace raftdb::workflow::bpmn {
namespace {

constexpr auto model_ns = "http://www.omg.org/spec/BPMN/20100524/MODEL";
constexpr auto diagram_ns = "http://www.omg.org/spec/BPMN/20100524/DI";
constexpr auto xpath_uri = "http://www.w3.org/1999/XPath";
constexpr auto xsi_ns = "http://www.w3.org/2001/XMLSchema-instance";
constexpr std::size_t max_nodes = 256, max_flows = 512, max_live = 1024;
constexpr std::size_t max_dispatches = 4096;

enum class Kind { start, end, task, work, exclusive, parallel, inclusive };

struct Node {
 std::string id;
 Kind kind;
 std::vector<std::size_t> incoming, outgoing;
 std::optional<std::size_t> fallback;
 std::map<std::string,std::string> input_map, output_map;
};

struct Flow {
 std::string id;
 std::size_t target;
 std::string condition;
};

struct Process {
 std::string id, version;
 std::vector<Node> nodes;
 std::vector<Flow> flows;
 std::map<std::string,std::string> aliases;
 std::size_t initial = 0;
};

struct Pending {
 std::size_t node;
 Values inputs;
};

struct State {
 bool started = false;
 std::vector<std::size_t> tokens;
 std::map<std::uint64_t,Pending> work;
 Values data;
 std::uint64_t next = 1;
};

bool in_ns(xmlNode* node, const char* uri) {
 return node->ns && xmlStrEqual(node->ns->href, BAD_CAST uri);
}

bool is(xmlNode* node, const char* name) {
 return xml::is(node, name) && in_ns(node, model_ns);
}

std::string attr(xmlNode* node, const char* name, const char* ns = nullptr) {
 auto* found = ns ? xmlGetNsProp(node, BAD_CAST name, BAD_CAST ns)
                  : xmlGetNoNsProp(node, BAD_CAST name);
 if (!found) return {};
 std::string value(reinterpret_cast<const char*>(found));
 xmlFree(found);
 return value;
}

std::string trim(std::string value) {
 const auto first = value.find_first_not_of(" \r\n\t");
 if (first == std::string::npos) return {};
 return value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1);
}

bool metadata(xmlNode* node) {
 return is(node,"documentation") || is(node,"extensionElements");
}

std::vector<xmlNode*> elements(xmlNode* node) {
 std::vector<xmlNode*> result;
 for (auto* child = node->children; child; child = child->next)
  if (child->type == XML_ELEMENT_NODE && !metadata(child)) result.push_back(child);
 return result;
}

[[noreturn]] void reject(xmlNode* node, const std::string& reason) {
 const auto id = attr(node,"id");
 const std::string type(reinterpret_cast<const char*>(node->name));
 throw std::invalid_argument(type + (id.empty() ? "" : " " + id) + ": " + reason);
}

bool identifier(const std::string& id) {
 return !id.empty() && id.size() <= 128 && id.find('\0') == std::string::npos &&
        xmlValidateNCName(BAD_CAST id.c_str(), 0) == 0;
}

std::string required_id(xmlNode* node) {
 auto id = attr(node,"id");
 if (!identifier(id)) reject(node, "a valid ID is required");
 return id;
}

void check_value(const Scalar& value) {
 if (const auto* number = std::get_if<double>(&value); number && !std::isfinite(*number))
  throw std::invalid_argument("BPMN numbers must be finite");
 if (const auto* str = std::get_if<std::string>(&value);
     str && (str->size() > 8192 || str->find('\0') != std::string::npos ||
             !xmlCheckUTF8(BAD_CAST str->c_str())))
  throw std::invalid_argument("BPMN strings must be UTF-8 and at most 8192 bytes");
}

using Compiled = std::unique_ptr<xmlXPathCompExpr, decltype(&xmlXPathFreeCompExpr)>;

std::string expression(xmlNode* node, const std::string& default_language) {
 const auto type = attr(node,"type",xsi_ns);
 if (!type.empty()) {
  const auto separator = type.find(':');
  const auto prefix = separator == std::string::npos ? "" : type.substr(0,separator);
  const auto local = separator == std::string::npos ? type : type.substr(separator+1);
  const auto* ns = xmlSearchNs(node->doc, node, prefix.empty() ? nullptr : BAD_CAST prefix.c_str());
  if (local != "tFormalExpression" || !ns || !xmlStrEqual(ns->href, BAD_CAST model_ns))
   reject(node,"only BPMN FormalExpression is supported");
 }
 auto language = attr(node,"language");
 if (language.empty()) language = default_language;
 if (language != xpath_uri) reject(node,"only XPath 1.0 expressions are supported");
 if (!elements(node).empty() || !attr(node,"evaluatesToTypeRef").empty())
  reject(node,"only scalar XPath expressions are supported");
 auto result = trim(xml::content(node));
 if (result.empty() || result.size() > 1024)
  reject(node,"a non-empty XPath expression of at most 1024 bytes is required");
 const Compiled compiled(xmlXPathCompile(BAD_CAST result.c_str()), xmlXPathFreeCompExpr);
 if (!compiled) reject(node,"invalid XPath expression");
 return result;
}

xmlXPathObject* xpath_value(const Scalar& value) {
 if (const auto* flag = std::get_if<bool>(&value)) return xmlXPathNewBoolean(*flag);
 if (const auto* number = std::get_if<double>(&value)) return xmlXPathNewFloat(*number);
 return xmlXPathNewString(BAD_CAST std::get<std::string>(value).c_str());
}

struct XPathValues {
 const Process& process;
 const Values& data;

 static xmlXPathObject* lookup(void* context, const xmlChar* name, const xmlChar* ns) {
  if (ns) return nullptr;
  const auto& variables = *static_cast<const XPathValues*>(context);
  const auto* key = reinterpret_cast<const char*>(name);
  const auto alias = variables.process.aliases.find(key);
  const auto found = alias == variables.process.aliases.end()
   ? variables.data.find(key) : variables.data.find(alias->second);
  return found == variables.data.end() ? nullptr : xpath_value(found->second);
 }
};

bool evaluate(const Process& process, const Values& data, const Flow& flow) {
 if (flow.condition.empty()) return true;
 const std::unique_ptr<xmlXPathContext, decltype(&xmlXPathFreeContext)> context(
  xmlXPathNewContext(nullptr), xmlXPathFreeContext);
 if (!context) throw std::bad_alloc();
 XPathValues values{process,data};
 xmlXPathRegisterVariableLookup(context.get(), XPathValues::lookup, &values);
 const std::unique_ptr<xmlXPathObject, decltype(&xmlXPathFreeObject)> result(
  xmlXPathEvalExpression(BAD_CAST flow.condition.c_str(), context.get()), xmlXPathFreeObject);
 if (!result) throw std::invalid_argument("cannot evaluate XPath for " + flow.id);
 return xmlXPathCastToBoolean(result.get()) != 0;
}

Kind node_kind(xmlNode* node) {
 if (is(node,"startEvent")) return Kind::start;
 if (is(node,"endEvent")) return Kind::end;
 if (is(node,"task")) return Kind::task;
 if (is(node,"userTask") || is(node,"manualTask") || is(node,"serviceTask")) return Kind::work;
 if (is(node,"exclusiveGateway")) return Kind::exclusive;
 if (is(node,"parallelGateway")) return Kind::parallel;
 if (is(node,"inclusiveGateway")) return Kind::inclusive;
 reject(node,"unsupported executable element");
}

void ports(xmlNode* definition, std::set<std::string>& inputs, std::set<std::string>& outputs) {
 xmlNode* input_set = nullptr;
 xmlNode* output_set = nullptr;
 for (auto* port : elements(definition)) {
  if (is(port,"inputSet") || is(port,"outputSet")) {
   auto*& set = is(port,"inputSet") ? input_set : output_set;
   if (set) reject(port,"only one input and one output set are supported");
   set = port;
   continue;
  }
  if (!is(port,"dataInput") && !is(port,"dataOutput"))
   reject(port,"unsupported input/output specification");
  const auto collection = attr(port,"isCollection");
  if (!attr(port,"itemSubjectRef").empty() || (!collection.empty() && collection!="false" && collection!="0") ||
      !elements(port).empty()) reject(port,"only untyped scalar ports are supported");
  auto& declared = is(port,"dataInput") ? inputs : outputs;
  declared.insert(required_id(port));
 }
 for (auto* set : {input_set,output_set}) {
  if (!set) continue;
  const bool input = is(set,"inputSet");
  const auto& declared = input ? inputs : outputs;
  std::set<std::string> seen;
  for (auto* member : elements(set)) {
   const auto ref = trim(xml::content(member));
   if (!is(member,input ? "dataInputRefs" : "dataOutputRefs") ||
       !declared.count(ref) || !seen.insert(ref).second)
    reject(member,"set must reference unique ordinary ports declared on this activity");
  }
  if (seen != declared) reject(set,"set must cover all declared ports on this activity");
 }
}

void map_port(xmlNode* association, const Process& process, Node& node,
              const std::set<std::string>& declared) {
 std::string source, target;
 for (auto* ref : elements(association)) {
  if (is(ref,"sourceRef") && source.empty()) source = trim(xml::content(ref));
  else if (is(ref,"targetRef") && target.empty()) target = trim(xml::content(ref));
  else reject(association,"only direct single-source data mappings are supported");
 }
 const bool input = is(association,"dataInputAssociation");
 const auto& port = input ? target : source;
 const auto& object = input ? source : target;
 const auto alias = process.aliases.find(object);
 if (!declared.count(port) || alias == process.aliases.end())
  reject(association,"mapping requires a declared task port and a process data object");
 auto& mapped = input ? node.input_map : node.output_map;
 if (mapped.count(port) || (!input && std::any_of(mapped.begin(),mapped.end(),
     [&](const auto& entry) { return entry.second == alias->second; })))
  reject(association,"data mapping has more than one writer");
 mapped.emplace(port,alias->second);
}

void node_details(xmlNode* element, const Process& process, Node& node) {
 for (const auto* flag : {"isForCompensation","instantiate"}) {
  const auto value = attr(element,flag);
  if (!value.empty() && value != "false" && value != "0")
   reject(element,std::string("unsupported executable attribute ") + flag);
 }
 for (const auto* quantity : {"startQuantity","completionQuantity"}) {
  const auto value = attr(element,quantity);
  if (!value.empty() && value != "1")
   reject(element,std::string("unsupported executable attribute ") + quantity);
 }
 if (!attr(element,"operationRef").empty())
  reject(element,"bound services require an operation runtime");
 std::set<std::string> inputs, outputs;
 std::vector<xmlNode*> associations;
 bool has_ports = false;
 for (auto* child : elements(element)) {
  if (is(child,"incoming") || is(child,"outgoing")) continue;
  if (node.kind == Kind::work && is(child,"ioSpecification") && !has_ports) {
   ports(child,inputs,outputs);
   has_ports = true;
  } else if (node.kind == Kind::work &&
             (is(child,"dataInputAssociation") || is(child,"dataOutputAssociation"))) {
   associations.push_back(child);
  } else reject(child,"unsupported executable node metadata");
 }
 for (auto* association : associations)
  map_port(association,process,node,is(association,"dataInputAssociation") ? inputs : outputs);
}

Process load_process(const xml::BpmnBundle& bundle) {
 const auto inspection = bundle.inspect();
 if (!inspection.diagnostics.empty()) {
  const auto& issue = inspection.diagnostics.front();
  throw std::invalid_argument(issue.element.file + "/" + issue.element.id + ": " + issue.reason);
 }
 const auto documents = bundle.xml_documents();
 const auto doc = xml::parse(documents.at(bundle.entry()));
 auto* definitions = xmlDocGetRootElement(doc.get());
 xmlNode* process = nullptr;
 for (auto* child : elements(definitions)) {
  if (is(child,"process") && !process) process = child;
  else if (is(child,"extension")) {
   const auto required = attr(child,"mustUnderstand");
   if (!required.empty() && required != "false" && required != "0")
    reject(child,"required extension has no BPMN execution implementation");
  } else if (!in_ns(child,diagram_ns)) reject(child,"unsupported execution definition");
 }
 if (!process) reject(definitions,"one executable process is required");
 const auto executable = attr(process,"isExecutable");
 if (executable != "true" && executable != "1") reject(process,"declare isExecutable=true");

 Process result;
 result.id = required_id(process);
 result.version = bundle.version();
 const auto language = attr(definitions,"expressionLanguage");
 std::vector<xmlNode*> nodes, flows;
 std::map<std::string,std::size_t> node_ids;
 std::map<std::string,std::size_t> flow_ids;
 std::vector<xmlNode*> aliases;
 std::size_t starts = 0, ends = 0;
 for (auto* child : elements(process)) {
  if (is(child,"sequenceFlow")) flows.push_back(child);
  else if (is(child,"dataObjectReference")) aliases.push_back(child);
  else if (is(child,"dataObject")) {
   const auto collection = attr(child,"isCollection");
   if (!attr(child,"itemSubjectRef").empty() || (!collection.empty() && collection!="false" && collection!="0") ||
       !elements(child).empty()) reject(child,"only untyped scalar data objects are supported");
   const auto id = required_id(child);
   result.aliases.emplace(id,id);
  } else {
   const auto id = required_id(child);
   const auto kind = node_kind(child);
   if (kind == Kind::start) {
    result.initial = nodes.size();
    ++starts;
   }
   if (kind == Kind::end) ++ends;
   node_ids.emplace(id,nodes.size());
   nodes.push_back(child);
   result.nodes.push_back({id,kind,{},{},{},{},{}});
  }
 }
 if (nodes.size() > max_nodes || flows.size() > max_flows || result.aliases.size()+aliases.size() > max_nodes)
  reject(process,"executable model exceeds its node, flow or data-object limit");
 if (starts != 1 || ends == 0) reject(process,"one None start and at least one None end event are required");
 for (auto* alias : aliases) {
  const auto target = attr(alias,"dataObjectRef");
  const auto found = result.aliases.find(target);
  if (found == result.aliases.end() || found->first != found->second ||
      !attr(alias,"itemSubjectRef").empty() || !elements(alias).empty())
   reject(alias,"data-object reference must address a scalar object in this process");
  result.aliases.emplace(required_id(alias),target);
 }
 for (std::size_t i = 0; i < nodes.size(); ++i) node_details(nodes[i],result,result.nodes[i]);
 for (auto* flow : flows) {
  const auto id = required_id(flow);
  const auto source = node_ids.find(attr(flow,"sourceRef"));
  const auto target = node_ids.find(attr(flow,"targetRef"));
  if (source == node_ids.end() || target == node_ids.end())
   reject(flow,"sequence flow must connect two nodes in this process");
  auto& from = result.nodes[source->second];
  auto& to = result.nodes[target->second];
  std::string condition;
  for (auto* child : elements(flow)) {
   if (!is(child,"conditionExpression") || !condition.empty() ||
       (from.kind != Kind::exclusive && from.kind != Kind::inclusive))
    reject(flow,"only exclusive and inclusive gateways may have a condition");
   condition = expression(child,language.empty() ? xpath_uri : language);
  }
  const auto index = result.flows.size();
  flow_ids.emplace(id,index);
  from.outgoing.push_back(index);
  to.incoming.push_back(index);
  result.flows.push_back({id,target->second,std::move(condition)});
 }
 for (std::size_t i = 0; i < nodes.size(); ++i) {
  auto& node = result.nodes[i];
  if (node.incoming.empty() != (node.kind == Kind::start) ||
      node.outgoing.empty() != (node.kind == Kind::end))
   reject(nodes[i],"start has no incoming flow, end has no outgoing flow, and all other sides require a flow");
  const auto fallback = attr(nodes[i],"default");
  if (fallback.empty()) continue;
  const auto found = flow_ids.find(fallback);
  if ((node.kind != Kind::exclusive && node.kind != Kind::inclusive) ||
      found == flow_ids.end() || std::find(node.outgoing.begin(),node.outgoing.end(),found->second)==node.outgoing.end() ||
      !result.flows[found->second].condition.empty())
   reject(nodes[i],"default must be an unconditional outgoing flow of a decision gateway");
  node.fallback = found->second;
 }
 return result;
}

}

struct Execution::Impl {
 Process model;
 State state;

 explicit Impl(Process process) : model(std::move(process)) {
  state.tokens.resize(model.flows.size());
 }

 ExecutionStep snapshot(const State& current, std::vector<TraceEvent> trace = {}) const {
  ExecutionStep result{Status::ready, std::move(trace), {}, {}, current.data};
  for (std::size_t i = 0; i < current.tokens.size(); ++i)
   if (current.tokens[i]) result.tokens.emplace(model.flows[i].id,current.tokens[i]);
  for (const auto& [activation, work] : current.work)
   result.work.push_back({activation,model.nodes[work.node].id,work.inputs});
  if (current.started) result.status = !result.work.empty() ? Status::waiting
     : result.tokens.empty() ? Status::completed : Status::blocked;
  return result;
 }

 // Table 13.3 checks directed paths that have yet to enter this join.
 // Pending work can emit a token along any outgoing flow when it completes.
 bool delays_join(const State& current, std::size_t join, std::vector<std::size_t> path) const {
  bool reaches_empty = false;
  std::vector<bool> visited(model.flows.size());
  while (!path.empty()) {
   const auto flow = path.back();
   path.pop_back();
   if (visited[flow]) continue;
   visited[flow] = true;
   const auto target = model.flows[flow].target;
   if (target == join) {
    if (current.tokens[flow]) return false;
    reaches_empty = true;
   } else {
    const auto& edges = model.nodes[target].outgoing;
    path.insert(path.end(),edges.begin(),edges.end());
   }
  }
  return reaches_empty;
 }

 bool enabled(const State& current, std::size_t index) const {
  const auto& node = model.nodes[index];
  if (node.kind == Kind::start) return false;
  const auto has_token = [&](std::size_t edge) { return current.tokens[edge] != 0; };
  if (node.kind == Kind::parallel)
   return std::all_of(node.incoming.begin(),node.incoming.end(),has_token);
  if (std::none_of(node.incoming.begin(),node.incoming.end(),has_token)) return false;
  if (node.kind != Kind::inclusive || std::all_of(node.incoming.begin(),node.incoming.end(),has_token))
   return true;
  for (std::size_t i = 0; i < model.flows.size(); ++i)
   if (has_token(i) && delays_join(current,index,{i})) return false;
  for (const auto& [activation, work] : current.work)
   if (delays_join(current,index,model.nodes[work.node].outgoing)) return false;
  return true;
 }

 void leave(State& current, std::vector<TraceEvent>& trace, const Node& node,
            std::uint64_t activation) const {
  trace.push_back({"activity.leave",node.id,activation});
  const bool choice = node.kind == Kind::exclusive || node.kind == Kind::inclusive;
  std::vector<std::size_t> outgoing;
  for (auto edge : node.outgoing) {
   if (edge == node.fallback) continue;
   if (choice && !evaluate(model,current.data,model.flows[edge])) continue;
   outgoing.push_back(edge);
   if (node.kind == Kind::exclusive) break;
  }
  if (choice && outgoing.empty()) {
   if (!node.fallback) throw std::invalid_argument("no outgoing condition matched at " + node.id);
   outgoing.push_back(*node.fallback);
  }
  for (auto edge : outgoing) {
   ++current.tokens[edge];
   trace.push_back({"flow.take",model.flows[edge].id,activation});
  }
 }

 void enter(State& current, std::vector<TraceEvent>& trace, std::size_t index) const {
  const auto& node = model.nodes[index];
  for (const auto edge : node.incoming) {
   if (!current.tokens[edge]) continue;
   --current.tokens[edge];
   if (node.kind != Kind::parallel && node.kind != Kind::inclusive) break;
  }
  if (current.next == std::numeric_limits<std::uint64_t>::max())
   throw std::overflow_error("BPMN activation counter exhausted");
  const auto activation = current.next++;
  trace.push_back({"activity.enter",node.id,activation});
  trace.push_back({"activity.start",node.id,activation});
  if (node.kind == Kind::work) {
   Pending work{index,{}};
   for (const auto& [port,key] : node.input_map) {
    const auto found = current.data.find(key);
    if (found == current.data.end()) throw std::invalid_argument("missing task input " + node.id + "/" + port);
    work.inputs.emplace(port,found->second);
   }
   current.work.emplace(activation,std::move(work));
   trace.push_back({"activity.wait",node.id,activation});
   return;
  }
  trace.push_back({"activity.end",node.id,activation});
  leave(current,trace,node,activation);
 }

 ExecutionStep settle(State next, std::vector<TraceEvent> trace) {
  for (std::size_t operations = 0; operations < max_dispatches; ++operations) {
   auto live = next.work.size();
   for (auto count : next.tokens) live += count;
   if (live > max_live) throw std::invalid_argument("BPMN process exceeded its live token limit");
   std::size_t i = 0;
   while (i < model.nodes.size() && !enabled(next,i)) ++i;
   if (i == model.nodes.size()) {
    auto result = snapshot(next,std::move(trace));
    state = std::move(next);
    return result;
   }
   enter(next,trace,i);
  }
  throw std::invalid_argument("BPMN process did not settle within the immediate dispatch limit");
 }
};

Execution::Execution(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Execution::Execution(Execution&&) noexcept = default;
Execution& Execution::operator=(Execution&&) noexcept = default;
Execution::~Execution() = default;

Execution Execution::load(const std::filesystem::path& entry, std::string version) {
 return Execution(std::make_unique<Impl>(load_process(xml::BpmnBundle::read(entry,std::move(version)))));
}

const std::string& Execution::process() const { return impl_->model.id; }
const std::string& Execution::version() const { return impl_->model.version; }
ExecutionStep Execution::snapshot() const { return impl_->snapshot(impl_->state); }

ExecutionStep Execution::start(const Values& input) {
 if (impl_->state.started) throw std::logic_error("BPMN process has already started");
 if (input.size() > max_nodes) throw std::invalid_argument("too many initial BPMN variables");
 auto next = impl_->state;
 for (const auto& [key,value] : input) {
  if (!identifier(key)) throw std::invalid_argument("invalid BPMN variable name");
  check_value(value);
  const auto alias = impl_->model.aliases.find(key);
  const auto& canonical = alias == impl_->model.aliases.end() ? key : alias->second;
  if (!next.data.emplace(canonical,value).second)
   throw std::invalid_argument("BPMN variable supplied twice: " + canonical);
 }
 std::vector<TraceEvent> trace;
 next.started = true;
 impl_->enter(next,trace,impl_->model.initial);
 return impl_->settle(std::move(next),std::move(trace));
}

ExecutionStep Execution::complete(std::uint64_t activation, const Values& output) {
 auto next = impl_->state;
 const auto work = next.work.find(activation);
 if (work == next.work.end()) throw std::invalid_argument("unknown or completed BPMN activation");
 const auto& node = impl_->model.nodes[work->second.node];
 if (output.size() != node.output_map.size())
  throw std::invalid_argument("completion must supply all mapped outputs for " + node.id);
 for (const auto& [port,key] : node.output_map) {
  const auto value = output.find(port);
  if (value == output.end()) throw std::invalid_argument("missing task output " + node.id + "/" + port);
  check_value(value->second);
  next.data[key] = value->second;
 }
 next.work.erase(work);
 std::vector<TraceEvent> trace{{"activity.end",node.id,activation}};
 impl_->leave(next,trace,node,activation);
 return impl_->settle(std::move(next),std::move(trace));
}

}
