#include "bpmn_execution.hpp"
#include "bpmn_message.hpp"
#include "bpmn_document.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <libxml/xpathInternals.h>
#include <openssl/evp.h>
#include <regex>

namespace raftdb::workflow::bpmn {
namespace {

constexpr auto model_ns = "http://www.omg.org/spec/BPMN/20100524/MODEL";
constexpr auto diagram_ns = "http://www.omg.org/spec/BPMN/20100524/DI";
constexpr auto xpath_uri = "http://www.w3.org/1999/XPath";
constexpr auto xsi_ns = "http://www.w3.org/2001/XMLSchema-instance";
constexpr auto xsd_ns = "http://www.w3.org/2001/XMLSchema";
constexpr std::size_t max_nodes = 256, max_flows = 512, max_live = 1024;
constexpr std::size_t max_nested_values = 1024;
constexpr std::uint64_t max_loop_iterations = 1000000;
constexpr std::size_t process_scope = max_nodes, max_scope_depth = 16;
constexpr std::size_t max_dispatches = 4096;
constexpr std::size_t max_call_targets = 8;

enum class Kind { start, end, task, work, subprocess, call, catch_event, boundary, receive, signal_throw, escalation_throw, compensate_throw, choreography_task,
                  exclusive, parallel, inclusive, event_based, complex };
enum class Trigger { message, signal, escalation, error };

struct SharedEventDefinition {
 Trigger type;
 std::string trigger;
};
enum class ScalarType { boolean, number, string, decimal, integer, date_time };

struct Binding {
 std::string context_variable, payload_variable;
 std::optional<ScalarType> type;
};

struct Node {
 std::string id;
 Kind kind;
 std::size_t container;
 std::vector<std::size_t> incoming, outgoing;
 std::optional<std::size_t> fallback;
 std::map<std::string,std::string> input_map, output_map;
 std::map<std::string,ScalarType> input_types, output_types;
 std::string activation_condition, trigger, reply;
 bool event_gateway_instantiate = false;
 std::optional<Trigger> trigger_type;
 std::optional<Instant> duration;
 std::string loop_condition;
 std::optional<std::uint64_t> loop_maximum;
 std::optional<std::uint64_t> multi_instance_cardinality;
 std::string multi_instance_completion_condition;
 std::optional<std::size_t> attached_to;
 std::vector<std::size_t> boundaries;
 bool interrupting = true;
 bool terminate = false;
 bool error_end = false;
 std::string error_code;
 bool loop_test_before = false;
 bool compensation_handler = false;
 bool compensation_boundary = false;
 bool compensation_throw = false;
 bool has_io_specification = false;
 std::optional<std::size_t> compensation_target;
};

struct Flow {
 std::string id;
 std::size_t source, target;
 std::string condition;
};

struct ScopeDefinition {
 std::size_t initial = 0;
 std::vector<std::size_t> nodes;
};

struct DataReference {
 std::string object;
 std::size_t container;
 std::optional<ScalarType> type;
};

struct Process {
 std::string id, version;
 std::vector<Node> nodes;
 std::vector<Flow> flows;
 std::map<std::string,std::size_t> node_ids, flow_ids;
 std::map<std::string,DataReference> data_refs;
 std::map<std::string,ScalarType> item_definitions;
 std::map<std::string,Trigger> triggers;
 std::map<std::string,SharedEventDefinition> event_definitions;
 std::map<std::string,std::vector<Binding>> message_keys;
 std::map<std::size_t,ScopeDefinition> scopes;
 std::map<std::string,std::string> errors;
};

struct Pending {
 std::size_t node;
 Values inputs;
 std::uint64_t race;
 std::optional<Instant> due;
 std::uint64_t attached_to = 0;
 std::set<std::size_t> fired_boundary_timers;
 std::uint64_t scope = 0;
 bool awaiting_reply = false;
 std::uint64_t loop_counter = 0;
};

struct Race {
 std::size_t node;
 std::uint64_t scope;
};

struct Marking {
 std::map<std::size_t,std::size_t> tokens;
 std::map<std::size_t,std::set<std::size_t>> resetting;

 std::size_t count(std::size_t flow) const {
  const auto found = tokens.find(flow);
  return found == tokens.end() ? 0 : found->second;
 }
};

struct ActiveScope {
 std::size_t container;
 std::uint64_t parent;
 Marking marking;
 Values data;
};

struct State {
 bool started = false;
 bool terminated = false;
 bool failed = false;
 std::string error_code;
 // Scope zero is the process. Every other scope is keyed by its owning activity activation.
 std::map<std::uint64_t,ActiveScope> scopes{{0,{process_scope,0,{},{}}}};
 std::map<std::uint64_t,Pending> work;
 std::uint64_t next = 1;
 std::map<std::uint64_t,Race> races;
 struct CompletedActivity { std::size_t activity, handler; std::uint64_t scope, order; };
 std::vector<CompletedActivity> completed_activities;
 struct CompensationRun { std::size_t event; std::uint64_t scope, activation; std::vector<CompletedActivity> pending;
  std::optional<CompletedActivity> active; };
 std::map<std::uint64_t,CompensationRun> compensation_runs;
 std::map<std::uint64_t,std::uint64_t> compensation_work;
 std::uint64_t next_completion_order = 1;
};

bool visible(const Process& process, std::size_t container, std::size_t from) {
 while (from != container && from != process_scope) from = process.nodes[from].container;
 return from == container;
}

std::optional<std::uint64_t> enclosing_scope(const State& state, std::uint64_t id, std::size_t container) {
 for (;;) {
  const auto& scope = state.scopes.at(id);
  if (scope.container == container) return id;
  if (!id) return std::nullopt;
  id = scope.parent;
 }
}

const Scalar* data_value(const Process& process, const State& state, std::uint64_t scope, const std::string& key) {
 const auto reference = process.data_refs.find(key);
 const std::string* object = &key;
 std::uint64_t owner = 0;
 if (reference != process.data_refs.end()) {
  const auto declared = enclosing_scope(state,scope,reference->second.container);
  if (!declared) return nullptr;
  object = &reference->second.object;
  owner = enclosing_scope(state,*declared,process.data_refs.at(*object).container).value();
 }
 const auto& data = state.scopes.at(owner).data;
 const auto found = data.find(*object);
 return found == data.end() ? nullptr : &found->second;
}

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

Instant timer_duration(xmlNode* definition) {
 const auto children = elements(definition);
 if (children.size() != 1 || !is(children.front(),"timeDuration") || !elements(children.front()).empty())
  reject(definition,"only a literal timeDuration is supported for this timer");
 const auto text = trim(xml::content(children.front()));
 static const std::regex syntax(R"(^P(?:([0-9]+)D)?(?:T(?:([0-9]+)H)?(?:([0-9]+)M)?(?:([0-9]+)(?:\.([0-9]{1,3}))?S)?)?$)");
 std::smatch parts;
 if (text.size() > 64 || !std::regex_match(text,parts,syntax) || text.back()=='P' || text.back()=='T')
  reject(definition,"invalid ISO 8601 day/time duration");
 constexpr Instant units[] = {86400000,3600000,60000,1000,1};
 Instant duration = 0;
 for (std::size_t i = 1; i < parts.size(); ++i) {
  if (!parts[i].matched) continue;
  auto amount = parts[i].str();
  if (i == 5) amount.append(3-amount.size(),'0');
  Instant parsed = 0;
  if (std::from_chars(amount.data(),amount.data()+amount.size(),parsed).ec != std::errc{} ||
      parsed > (std::numeric_limits<Instant>::max()-duration)/units[i-1])
   reject(definition,"BPMN timer duration is out of range");
  duration += parsed*units[i-1];
 }
 return duration;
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

std::string collapse_xsd_whitespace(const std::string& value) {
 const auto first=value.find_first_not_of(" \t\r\n");
 if (first==std::string::npos) return {};
 const auto last=value.find_last_not_of(" \t\r\n");
 return value.substr(first,last-first+1);
}

int decimal_field(const std::ssub_match& field) {
 int value=0;
 const auto text=field.str();
 const auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),value);
 if (error!=std::errc{} || end!=text.data()+text.size()) return -1;
 return value;
}

bool valid_xsd_lexical(const std::string& value, const char* type_name) {
 const auto lexical=collapse_xsd_whitespace(value);
 if (std::strcmp(type_name,"decimal")==0) {
  static const std::regex pattern(R"([+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+))");
  return std::regex_match(lexical,pattern);
 }
 if (std::strcmp(type_name,"integer")==0) {
  static const std::regex pattern(R"([+-]?[0-9]+)");
  return std::regex_match(lexical,pattern);
 }
 if (std::strcmp(type_name,"dateTime")!=0) return false;

 // This engine profile accepts four-digit Gregorian years (1 through 9999),
 // fractional seconds, and timezone offsets through +/-14:00.
 static const std::regex pattern(
     R"(([0-9]{4})-([0-9]{2})-([0-9]{2})T([0-9]{2}):([0-9]{2}):([0-9]{2})(\.[0-9]+)?(Z|([+-])([0-9]{2}):([0-9]{2}))?)");
 std::smatch parts;
 if (!std::regex_match(lexical,parts,pattern)) return false;
 const auto year=decimal_field(parts[1]), month=decimal_field(parts[2]), day=decimal_field(parts[3]);
 const auto hour=decimal_field(parts[4]), minute=decimal_field(parts[5]), second=decimal_field(parts[6]);
 if (year<1 || month<1 || month>12 || hour<0 || hour>24 ||
     minute<0 || minute>59 || second<0 || second>60) return false;
 static constexpr int month_days[]{31,28,31,30,31,30,31,31,30,31,30,31};
 const bool leap=year%4==0 && (year%100!=0 || year%400==0);
 const auto max_day=month_days[month-1]+(month==2 && leap ? 1 : 0);
 if (day<1 || day>max_day) return false;
 if (hour==24) {
  if (minute!=0 || second!=0) return false;
  const auto fraction=parts[7].str();
  if (fraction.find_first_not_of(".0")!=std::string::npos) return false;
 }
 if (parts[9].matched) {
  const auto zone_hour=decimal_field(parts[10]), zone_minute=decimal_field(parts[11]);
  if (zone_hour<0 || zone_hour>14 || zone_minute<0 || zone_minute>59 ||
      (zone_hour==14 && zone_minute!=0)) return false;
 }
 return true;
}

bool matches_type(const Scalar& value, const std::optional<ScalarType>& type) {
 if (!type) return true;
 switch (*type) {
 case ScalarType::boolean: return std::holds_alternative<bool>(value);
 case ScalarType::number: return std::holds_alternative<double>(value);
 case ScalarType::string: return std::holds_alternative<std::string>(value);
 case ScalarType::decimal:
 case ScalarType::integer:
 case ScalarType::date_time: {
  const auto* lexical = std::get_if<std::string>(&value);
  if (!lexical) return false;
  const auto* name = *type == ScalarType::decimal ? "decimal"
                   : *type == ScalarType::integer ? "integer" : "dateTime";
  return valid_xsd_lexical(*lexical,name);
 }
 }
 return false;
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
 const State& state;
 std::uint64_t scope;
 const Values* local;

 static xmlXPathObject* lookup(void* context, const xmlChar* name, const xmlChar* ns) {
  if (ns) return nullptr;
  const auto& variables = *static_cast<const XPathValues*>(context);
  const auto* key = reinterpret_cast<const char*>(name);
  if (variables.local) {
   const auto found = variables.local->find(key);
   if (found != variables.local->end()) return xpath_value(found->second);
  }
  const auto* value = data_value(variables.process,variables.state,variables.scope,key);
  return value ? xpath_value(*value) : nullptr;
 }
};

bool evaluate(const Process& process, const State& state, std::uint64_t scope, const std::string& expression,
              const std::string& element, const Values* local = nullptr) {
 if (expression.empty()) return true;
 const std::unique_ptr<xmlXPathContext, decltype(&xmlXPathFreeContext)> context(
  xmlXPathNewContext(nullptr), xmlXPathFreeContext);
 if (!context) throw std::bad_alloc();
 XPathValues values{process,state,scope,local};
 xmlXPathRegisterVariableLookup(context.get(), XPathValues::lookup, &values);
 const std::unique_ptr<xmlXPathObject, decltype(&xmlXPathFreeObject)> result(
  xmlXPathEvalExpression(BAD_CAST expression.c_str(), context.get()), xmlXPathFreeObject);
 if (!result) throw std::invalid_argument("cannot evaluate XPath for " + element);
 return xmlXPathCastToBoolean(result.get()) != 0;
}

Kind node_kind(xmlNode* node) {
 if (is(node,"startEvent")) return Kind::start;
 if (is(node,"endEvent")) return Kind::end;
 if (is(node,"task")) return Kind::task;
 if (is(node,"userTask") || is(node,"manualTask") || is(node,"serviceTask")) return Kind::work;
 if (is(node,"subProcess")) return Kind::subprocess;
 if (is(node,"callActivity")) return Kind::call;
 if (is(node,"intermediateCatchEvent")) return Kind::catch_event;
 if (is(node,"intermediateThrowEvent")) return Kind::signal_throw;
 if (is(node,"boundaryEvent")) return Kind::boundary;
 if (is(node,"receiveTask")) return Kind::receive;
 if (is(node,"choreographyTask")) return Kind::choreography_task;
 if (is(node,"exclusiveGateway")) return Kind::exclusive;
 if (is(node,"parallelGateway")) return Kind::parallel;
 if (is(node,"inclusiveGateway")) return Kind::inclusive;
 if (is(node,"eventBasedGateway")) return Kind::event_based;
 if (is(node,"complexGateway")) return Kind::complex;
 reject(node,"unsupported executable element");
}

bool decision(Kind kind) {
 return kind == Kind::exclusive || kind == Kind::inclusive || kind == Kind::complex;
}

bool external(Kind kind) {
 return kind == Kind::work || kind == Kind::catch_event || kind == Kind::boundary || kind == Kind::receive ||
        kind == Kind::choreography_task;
}

bool boundary_owner(Kind kind) {
 return kind == Kind::work || kind == Kind::receive || kind == Kind::subprocess || kind == Kind::call ||
        kind == Kind::choreography_task;
}

std::pair<std::string,std::string> qname(xmlNode* node, const std::string& value) {
 const auto target = attr(xmlDocGetRootElement(node->doc),"targetNamespace");
 const auto separator = value.find(':');
 if (separator == std::string::npos) return {target,value};
 const auto prefix = value.substr(0,separator);
 const auto* ns = xmlSearchNs(node->doc,node,BAD_CAST prefix.c_str());
 if (!ns || !ns->href) reject(node,"unbound BPMN QName");
 return {reinterpret_cast<const char*>(ns->href),value.substr(separator+1)};
}

std::string local_reference(xmlNode* node, const std::string& value) {
 const auto [ns,id] = qname(node,value);
 if (ns != attr(xmlDocGetRootElement(node->doc),"targetNamespace") || !identifier(id))
  reject(node,"expected a local BPMN reference");
 return id;
}

std::string trigger_reference(xmlNode* node, const Process& process, Trigger type) {
 const char* reference_attribute = type == Trigger::message ? "messageRef" :
  type == Trigger::signal ? "signalRef" : "escalationRef";
 const auto id = local_reference(node,attr(node,reference_attribute));
 const auto found = process.triggers.find(id);
 if (found == process.triggers.end() || found->second != type)
  reject(node,"event must reference a local trigger definition of the corresponding type");
 return id;
}

std::optional<SharedEventDefinition> event_definition(xmlNode* node, const Process& process) {
 if (is(node,"eventDefinitionRef")) {
  if (!elements(node).empty()) reject(node,"eventDefinitionRef must contain one local reference");
  const auto id=local_reference(node,trim(xml::content(node)));
  const auto found=process.event_definitions.find(id);
  if (found==process.event_definitions.end())
   reject(node,"eventDefinitionRef must resolve to a supported local shared Message or Signal Event Definition");
  return found->second;
 }
 const bool message=is(node,"messageEventDefinition");
 const bool signal=is(node,"signalEventDefinition");
 const bool escalation=is(node,"escalationEventDefinition");
 const bool error=is(node,"errorEventDefinition");
 if (!message && !signal && !escalation && !error) return std::nullopt;
 if (!elements(node).empty() || !attr(node,"operationRef").empty())
  reject(node,"trigger definitions cannot contain payload or nested metadata");
 if (error) {
  if (!attr(node,"structureRef").empty())
   reject(node,"payload-bearing Error Event Definitions are outside the execution profile");
  const auto reference=local_reference(node,attr(node,"errorRef"));
  const auto declared=process.errors.find(reference);
  if (declared==process.errors.end())
   reject(node,"Error Event Definition must reference one local data-free Error");
  return SharedEventDefinition{Trigger::error,declared->second};
 }
 const auto type=message ? Trigger::message : signal ? Trigger::signal : Trigger::escalation;
 return SharedEventDefinition{type,trigger_reference(node,process,type)};
}

std::optional<ScalarType> item_type(const Process& process, xmlNode* owner, const std::string& reference) {
 if (reference.empty()) return std::nullopt;
 const auto id = local_reference(owner,reference);
 const auto found = process.item_definitions.find(id);
 if (found == process.item_definitions.end()) reject(owner,"typed scalar reference must name a supported local ItemDefinition");
 return found->second;
}

void ports(xmlNode* definition, const Process& process, Node& node,
           std::set<std::string>& inputs, std::set<std::string>& outputs) {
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
  if ((!collection.empty() && collection!="false" && collection!="0") || !elements(port).empty())
   reject(port,"only non-collection scalar ports are supported");
  auto& declared = is(port,"dataInput") ? inputs : outputs;
  auto& types = is(port,"dataInput") ? node.input_types : node.output_types;
  const auto id = required_id(port);
  declared.insert(id);
  if (const auto type = item_type(process,port,attr(port,"itemSubjectRef"))) types.emplace(id,*type);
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
 std::optional<std::string> source, target;
 for (auto* ref : elements(association)) {
  if (is(ref,"sourceRef") && !source) source = trim(xml::content(ref));
  else if (is(ref,"targetRef") && !target) target = trim(xml::content(ref));
  else reject(association,"only direct single-source data mappings are supported");
 }
 if (!source || !target) reject(association,"mapping requires one source and one target");
 const bool input = is(association,"dataInputAssociation");
 const auto& port = input ? *target : *source;
 const auto& object = input ? *source : *target;
 const auto reference = process.data_refs.find(object);
 if (!declared.count(port) || reference == process.data_refs.end() ||
     !visible(process,reference->second.container,node.container))
  reject(association,"mapping requires a declared task port and a visible data object or reference");
 const auto& canonical = reference->second.object;
 const auto& port_types = input ? node.input_types : node.output_types;
 const auto port_type = port_types.find(port);
 if (port_type != port_types.end() && reference->second.type &&
     port_type->second != *reference->second.type)
  reject(association,"task port and data object ItemDefinitions must match");
 auto& mapped = input ? node.input_map : node.output_map;
 if (mapped.count(port) || (!input && std::any_of(mapped.begin(),mapped.end(),
     [&](const auto& entry) { return entry.second == canonical; })))
  reject(association,"data mapping has more than one writer");
 mapped.emplace(port,canonical);
}

void parse_standard_loop(xmlNode* child, Node& node, const std::string& language) {
 const auto before = attr(child,"testBefore");
 if (!before.empty() && before != "true" && before != "1" && before != "false" && before != "0")
  reject(child,"testBefore must be a Boolean");
 node.loop_test_before = before == "true" || before == "1";
 const auto maximum = attr(child,"loopMaximum");
 if (!maximum.empty()) {
  std::uint64_t parsed = 0;
  const auto converted = std::from_chars(maximum.data(),maximum.data()+maximum.size(),parsed);
  if (converted.ec != std::errc{} || converted.ptr != maximum.data()+maximum.size() ||
      parsed > max_loop_iterations)
   reject(child,"loopMaximum must be an integer from 0 through 1000000 in this execution profile");
  node.loop_maximum = parsed;
 }
 const auto loop_children = elements(child);
 if (loop_children.size() > 1 || (!loop_children.empty() && !is(loop_children.front(),"loopCondition")))
  reject(child,"standardLoopCharacteristics supports at most one loopCondition expression");
 if (!loop_children.empty()) node.loop_condition = expression(loop_children.front(),language);
 if (node.loop_condition.empty())
  reject(child,"an executable standard loop requires a loopCondition expression");
}

void parse_multi_instance(xmlNode* child, Node& node, const std::string& language) {
 const auto sequential = attr(child,"isSequential");
 if (sequential != "true" && sequential != "1")
  reject(child,"only explicitly sequential multi-instance activities are supported");
 xmlNode* cardinality_element = nullptr;
 xmlNode* completion_element = nullptr;
 for (auto* definition : elements(child)) {
  if (is(definition,"loopCardinality") && !cardinality_element) cardinality_element = definition;
  else if (is(definition,"completionCondition") && !completion_element) completion_element = definition;
  else reject(definition,"sequential multi-instance supports one literal loopCardinality and at most one completionCondition; data items are unsupported");
 }
 if (!cardinality_element) reject(child,"sequential multi-instance requires one literal loopCardinality");
 if (!elements(cardinality_element).empty()) reject(cardinality_element,"loopCardinality must be a literal integer");
 const auto text = trim(xml::content(cardinality_element));
 std::uint64_t cardinality = 0;
 const auto parsed = std::from_chars(text.data(),text.data()+text.size(),cardinality);
 if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data()+text.size() ||
     cardinality > max_loop_iterations)
  reject(cardinality_element,"loopCardinality must be an integer from 0 through 1000000");
 node.multi_instance_cardinality = cardinality;
 if (completion_element) node.multi_instance_completion_condition = expression(completion_element,language);
}

void node_details(xmlNode* element, const Process& process, Node& node, const std::string& language) {
 const bool catches = node.kind == Kind::catch_event || node.kind == Kind::boundary;
 for (const auto* flag : {"isForCompensation","instantiate","parallelMultiple"}) {
  const auto value = attr(element,flag);
  if (std::string(flag) == "instantiate" && node.kind == Kind::event_based) {
   if (value == "true" || value == "1") node.event_gateway_instantiate = true;
   else if (!value.empty() && value != "false" && value != "0")
    reject(element,"event-based gateway instantiate must be a boolean");
   continue;
  }
  if (std::string(flag) == "isForCompensation" && (value == "true" || value == "1")) {
   if (node.kind != Kind::work) reject(element,"only a User, Manual, or Service Task can be a compensation handler");
   node.compensation_handler = true;
  } else if (!value.empty() && value != "false" && value != "0")
   reject(element,std::string("unsupported executable attribute ") + flag);
 }
 if (node.kind == Kind::event_based) {
  const auto type = attr(element,"eventGatewayType");
  if (!type.empty() && type != "Exclusive" && type != "Parallel")
   reject(element,"event-based gateway type must be Exclusive or Parallel");
  if (type == "Parallel")
   reject(element,"Parallel Event-Based Gateway behavior is not supported by this execution profile");
 }
 for (const auto* quantity : {"startQuantity","completionQuantity"}) {
  const auto value = attr(element,quantity);
  if (!value.empty() && value != "1")
   reject(element,std::string("unsupported executable attribute ") + quantity);
 }
 if (!attr(element,"operationRef").empty())
  reject(element,"bound services require an operation runtime");
 if (node.kind == Kind::call) {
  bool has_loop = false;
  for (auto* child : elements(element))
   if (is(child,"incoming") || is(child,"outgoing")) continue;
   else if (is(child,"standardLoopCharacteristics") && !has_loop) {
    has_loop = true;
    parse_standard_loop(child,node,language);
   } else reject(child,"Call Activity data ports, Multi-Instance, and extensions require a separate execution profile");
  return;
 }
 if (node.kind == Kind::subprocess) {
  bool has_loop = false;
  bool has_multi_instance = false;
  for (auto* child : elements(element)) {
   if (is(child,"standardLoopCharacteristics")) {
    if (has_loop || has_multi_instance)
     reject(child,"only one Standard Loop or sequential Multi-Instance characteristic is supported");
    has_loop = true;
    parse_standard_loop(child,node,language);
   } else if (is(child,"multiInstanceLoopCharacteristics")) {
    if (has_loop || has_multi_instance)
     reject(child,"only one Standard Loop or sequential Multi-Instance characteristic is supported");
    has_multi_instance = true;
    parse_multi_instance(child,node,language);
   }
  }
  const auto event = attr(element,"triggeredByEvent");
  if (!event.empty() && event != "false" && event != "0")
   reject(element,"event subprocesses require a separate execution profile");
  return; // Its children are compiled in their lexical scope.
 }
 if (node.kind == Kind::receive) {
  node.trigger = trigger_reference(element,process,Trigger::message);
  node.trigger_type = Trigger::message;
 }
 if (node.kind == Kind::boundary && xmlHasProp(element,BAD_CAST "cancelActivity")) {
  const auto cancels = attr(element,"cancelActivity");
  if (cancels != "true" && cancels != "1" && cancels != "false" && cancels != "0")
   reject(element,"cancelActivity must be a Boolean");
  node.interrupting = cancels == "true" || cancels == "1";
 }
 const auto gateway_type = attr(element,"eventGatewayType");
 if (node.kind == Kind::event_based && !gateway_type.empty() && gateway_type != "Exclusive")
  reject(element,"only in-process exclusive event-based gateways are supported");
 std::set<std::string> inputs, outputs;
 std::vector<xmlNode*> associations;
 bool has_ports = false;
 bool has_loop = false;
 bool has_multi_instance = false;
 for (auto* child : elements(element)) {
  if (is(child,"incoming") || is(child,"outgoing")) continue;
  if (node.kind == Kind::end && !node.terminate && !node.error_end &&
      is(child,"errorEventDefinition")) {
   if (!elements(child).empty() || !attr(child,"structureRef").empty())
    reject(child,"this execution profile supports data-free Error End Events only");
   const auto reference = local_reference(child,attr(child,"errorRef"));
   const auto declared = process.errors.find(reference);
   if (declared == process.errors.end())
    reject(child,"Error End Event must reference one local Error with an NCName errorCode");
   node.error_end = true;
   node.error_code = declared->second;
   continue;
  }
  if (node.kind == Kind::end && !node.terminate && !node.error_end &&
      is(child,"terminateEventDefinition") && elements(child).empty()) {
   node.terminate = true;
   continue;
  }
  if (node.kind == Kind::complex && is(child,"activationCondition") && node.activation_condition.empty()) {
   node.activation_condition = expression(child,language);
   continue;
  }
  if (node.kind == Kind::boundary && is(child,"compensateEventDefinition")) {
   if (node.compensation_boundary || !node.trigger.empty() || node.duration ||
       xmlHasProp(child,BAD_CAST "activityRef"))
    reject(child,"the bounded compensation profile supports one attached compensation boundary without activityRef");
   node.compensation_boundary = true;
   continue;
  }
  if (node.kind == Kind::signal_throw) {
   if (is(child,"compensateEventDefinition")) {
    const auto wait=attr(child,"waitForCompletion").empty() ? attr(element,"waitForCompletion") : attr(child,"waitForCompletion");
    if (!wait.empty() && wait!="true" && wait!="1")
     reject(child,"asynchronous compensation (waitForCompletion=false) is outside the execution profile");
    if (node.compensation_throw || node.trigger_type || xmlHasProp(child,BAD_CAST "activityRef"))
     reject(child,"the bounded compensation profile supports one process-scope throw without activityRef");
    node.kind = Kind::compensate_throw;
    node.compensation_throw = true;
    continue;
   }
   const auto definition=event_definition(child,process);
   if (!node.trigger.empty() || !definition ||
       (definition->type!=Trigger::signal && definition->type!=Trigger::escalation))
    reject(child,"intermediate throw events support exactly one Signal or Escalation Event Definition");
   node.trigger_type=definition->type;
   node.trigger=definition->trigger;
   if (definition->type==Trigger::escalation) node.kind=Kind::escalation_throw;
   continue;
  }
  if (catches && node.trigger.empty() && !node.duration &&
      is(child,"timerEventDefinition")) {
   if (node.compensation_boundary)
    reject(child,"a compensation boundary cannot combine compensation with another trigger");
   node.duration = timer_duration(child);
   continue;
  }
  if (catches && node.trigger.empty() && !node.duration &&
      (is(child,"messageEventDefinition") || is(child,"signalEventDefinition") ||
       is(child,"escalationEventDefinition") || is(child,"errorEventDefinition") ||
       is(child,"eventDefinitionRef"))) {
   if (node.compensation_boundary)
    reject(child,"a compensation boundary cannot combine compensation with another trigger");
   const auto definition=event_definition(child,process);
   if (!definition) reject(child,"event definition reference is unsupported");
   if ((definition->type==Trigger::escalation || definition->type==Trigger::error) &&
       node.kind!=Kind::boundary)
    reject(child,"Escalation and Error Catch are supported only as Boundary Events in this profile");
   node.trigger_type=definition->type;
   node.trigger=definition->trigger;
   continue;
  }
  if (is(child,"standardLoopCharacteristics")) {
   if (has_loop || has_multi_instance || node.kind != Kind::work)
    reject(child,"the execution profile supports one standard loop on user, manual, or service tasks");
   has_loop = true;
   parse_standard_loop(child,node,language);
   continue;
  }
  if (is(child,"multiInstanceLoopCharacteristics")) {
   if (has_loop || has_multi_instance || node.kind != Kind::work)
    reject(child,"sequential multi-instance is supported only once on user, manual, or service tasks and cannot combine with Standard Loop");
   has_multi_instance = true;
   parse_multi_instance(child,node,language);
   continue;
  }
  if (node.kind == Kind::work && is(child,"ioSpecification") && !has_ports) {
   ports(child,process,node,inputs,outputs);
   has_ports = true;
   node.has_io_specification = true;
  } else if (node.kind == Kind::work &&
             (is(child,"dataInputAssociation") || is(child,"dataOutputAssociation"))) {
   associations.push_back(child);
  } else reject(child,"unsupported executable node metadata");
 }
 if (node.kind == Kind::boundary && node.trigger_type == Trigger::error && !node.interrupting)
  reject(element,"BPMN Error Boundary Events are always interrupting");
 for (auto* association : associations)
  map_port(association,process,node,is(association,"dataInputAssociation") ? inputs : outputs);
 if (catches && node.trigger.empty() && !node.duration && !node.compensation_boundary)
  reject(element,"declare one supported in-process message, signal, escalation boundary or duration timer catch definition");
 if (node.kind == Kind::signal_throw && node.trigger.empty())
  reject(element,"intermediate throw event requires one supported Signal or Escalation Event Definition");
 if (node.kind == Kind::compensate_throw && !node.compensation_throw)
  reject(element,"compensation throw event requires one compensateEventDefinition");
 if (node.kind == Kind::complex && node.activation_condition.empty())
  reject(element,"complex gateway needs an XPath activation condition");
}

std::string variable_path(xmlNode* owner, const char* field, const std::string& language) {
 const auto children = elements(owner);
 if (children.size() != 1 || !is(children.front(),field))
  reject(owner,std::string("expected one ") + field + " correlation expression");
 const auto path = expression(children.front(),language);
 const auto key = path.substr(1);
 if (path.front() != '$' || !identifier(key))
  reject(owner,"correlation expression must reference one scalar XPath variable");
 return key;
}

std::optional<ScalarType> correlation_type(xmlNode* property) {
 const auto declared = attr(property,"type");
 if (declared.empty()) return std::nullopt;
 const auto [ns,kind] = qname(property,declared);
 if (ns == xsd_ns) {
  if (kind == "boolean") return ScalarType::boolean;
  if (kind == "double") return ScalarType::number;
  if (kind == "string") return ScalarType::string;
 }
 reject(property,"correlation property type must be XML Schema boolean, double, or string");
}

void load_correlation(Process& model, xmlNode* subscription, xmlNode* collaboration,
                      const std::map<std::string,xmlNode*>& properties, const std::string& language) {
 if (!subscription) {
  if (collaboration || !properties.empty())
   reject(collaboration ? collaboration : properties.begin()->second,"an executable scalar correlation subscription is required");
  return;
 }
 if (!collaboration) reject(subscription,"correlation key must be declared in a local collaboration");
 const auto key_id = local_reference(subscription,attr(subscription,"correlationKeyRef"));
 xmlNode* key = nullptr;
 std::size_t participants = 0;
 for (auto* child : elements(collaboration)) {
  if (is(child,"correlationKey") && !key && attr(child,"id") == key_id) key = child;
  else if (is(child,"participant") && elements(child).empty()) {
   const auto target = attr(child,"processRef");
   if (!target.empty()) {
    if (local_reference(child,target) != model.id)
     reject(child,"correlation collaboration must reference the executable process in this document");
    ++participants;
   }
  } else if (is(child,"messageFlow") && elements(child).empty()) continue;
  else reject(child,"unsupported correlation collaboration element");
 }
 if (!key || participants != 1) reject(collaboration,"declare one executable participant and its correlation key");
 std::map<std::string,std::string> context;
 for (auto* binding : elements(subscription)) {
  if (!is(binding,"correlationPropertyBinding")) reject(binding,"expected a correlation property binding");
  const auto id = local_reference(binding,attr(binding,"correlationPropertyRef"));
  const auto variable = variable_path(binding,"dataPath",language);
  const auto reference = model.data_refs.find(variable);
  if (reference == model.data_refs.end() || reference->second.container != process_scope)
   reject(binding,"correlation binding must address a process data object");
  if (!context.emplace(id,reference->second.object).second) reject(binding,"duplicate correlation property binding");
 }
 std::set<std::string> members;
 for (auto* ref : elements(key)) {
  if (!is(ref,"correlationPropertyRef")) reject(ref,"expected a correlation property reference");
  const auto id = local_reference(ref,trim(xml::content(ref)));
  if (!members.insert(id).second || !context.count(id) || !properties.count(id))
   reject(key,"correlation key requires a unique local property and binding for every member");
  auto* property = properties.at(id);
  const auto type = correlation_type(property);
  std::set<std::string> messages;
  for (auto* path : elements(property)) {
   if (!is(path,"correlationPropertyRetrievalExpression"))
    reject(path,"expected a correlation property retrieval expression");
   const auto message = trigger_reference(path,model,Trigger::message);
   if (!messages.insert(message).second)
    reject(path,"duplicate retrieval expression for a message");
   model.message_keys[message].push_back({context.at(id),variable_path(path,"messagePath",language),type});
  }
  if (messages.empty()) reject(property,"correlation property requires a retrieval expression");
 }
 if (members.empty() || members.size() != context.size() || members.size() != properties.size())
  reject(subscription,"correlation subscription must bind exactly the properties of one key");
 for (const auto& entry : model.message_keys) {
  const auto& message = entry.first;
  if (entry.second.size() != members.size())
   reject(key,"each correlated message needs retrieval expressions for every key member");
  if (std::none_of(model.nodes.begin(),model.nodes.end(),[&message](const Node& node) {
      return node.trigger_type == Trigger::message && node.trigger == message;
     })) reject(key,"correlated message must have a receive activity in the process");
 }
}

void load_scope(Process& model, xmlNode* element, std::size_t container, std::size_t depth,
                std::vector<xmlNode*>& nodes, std::vector<std::pair<xmlNode*,std::size_t>>& flows,
                std::vector<std::pair<xmlNode*,std::size_t>>& aliases, xmlNode*& subscription,
                const std::map<std::string,xmlNode*>& process_definitions,
                const std::set<std::string>& global_task_ids, std::set<std::string>& called_processes) {
 if (depth > max_scope_depth) reject(element,"embedded subprocess nesting limit exceeded");
 auto& scope = model.scopes[container];
 const bool choreography = is(element,"choreography");
 std::size_t starts = 0, instantiated_event_gateway_starts = 0, ends = 0;
 for (auto* child : elements(element)) {
  if (choreography && (is(child,"participant") || is(child,"messageFlow"))) continue;
  if (container != process_scope && (is(child,"incoming") || is(child,"outgoing"))) continue;
  if (is(element,"subProcess") &&
      (is(child,"standardLoopCharacteristics") || is(child,"multiInstanceLoopCharacteristics"))) continue;
  if (is(child,"sequenceFlow")) {
   if (flows.size() == max_flows) reject(child,"executable model exceeds its flow limit");
   flows.emplace_back(child,container);
   continue;
  }
  if (is(child,"association")) continue; // Resolved after scoped node IDs are loaded.
  if (!choreography && container == process_scope && is(child,"correlationSubscription") && !subscription) {
   subscription = child;
   continue;
  }
  if (!choreography && is(child,"dataObjectReference")) {
   aliases.emplace_back(child,container);
   continue;
  }
  if (!choreography && is(child,"dataObject")) {
   const auto collection = attr(child,"isCollection");
   if ((!collection.empty() && collection!="false" && collection!="0") || !elements(child).empty())
    reject(child,"only non-collection scalar data objects are supported");
   const auto id = required_id(child);
   const auto type = item_type(model,child,attr(child,"itemSubjectRef"));
   model.data_refs.emplace(id,DataReference{id,container,type});
   continue;
  }
  const auto id = required_id(child);
  const auto kind = node_kind(child);
  if (choreography ? kind != Kind::start && kind != Kind::end && kind != Kind::boundary &&
                     kind != Kind::choreography_task : kind == Kind::choreography_task)
   reject(child,"element is outside the executable choreography profile");
  const auto index = nodes.size();
  if (index == max_nodes) reject(child,"executable model exceeds its node limit");
  if (kind == Kind::start) {
   scope.initial = index;
   ++starts;
  }
  if (kind == Kind::event_based && is(element,"process") &&
      (attr(child,"instantiate") == "true" || attr(child,"instantiate") == "1"))
   ++instantiated_event_gateway_starts;
  if (kind == Kind::end) ++ends;
  scope.nodes.push_back(index);
  model.node_ids.emplace(id,index);
  nodes.push_back(child);
  auto& node = model.nodes.emplace_back();
  node.id = id;
  node.kind = kind;
  node.container = container;
  if (kind == Kind::subprocess)
   load_scope(model,child,index,depth+1,nodes,flows,aliases,subscription,
              process_definitions,global_task_ids,called_processes);
  if (kind == Kind::call) {
   const auto target_id = local_reference(child,attr(child,"calledElement"));
   const auto target = process_definitions.find(target_id);
   if (target == process_definitions.end()) {
    if (global_task_ids.count(target_id))
     reject(child,"Call Activity to a global task requires a separate execution profile");
    reject(child,"calledElement must resolve to a local executable process");
   }
   if (called_processes.size() >= max_call_targets + 1 || !called_processes.insert(target_id).second)
    reject(child,"the execution profile supports up to eight distinct local process Call Activity targets; repeated targets and recursion are unsupported");
   const auto executable = attr(target->second,"isExecutable");
   if (executable != "true" && executable != "1")
    reject(child,"called process must declare isExecutable=true");
   load_scope(model,target->second,index,depth+1,nodes,flows,aliases,subscription,
              process_definitions,global_task_ids,called_processes);
  }
 }
 if (is(element,"process")) {
  if (starts > 1 || starts + instantiated_event_gateway_starts == 0 || ends == 0)
   reject(element,"a process needs at least one supported start source and one end event");
 } else if (starts != 1 || ends == 0)
  reject(element,"one None start and at least one end event per scope are required");
}

void choreography_exchange(xmlNode* element, Node& node, const std::map<std::string,std::string>& senders) {
 const auto loop = attr(element,"loopType");
 if (!loop.empty() && loop != "None") reject(element,"choreography loop markers are unsupported");
 const auto initiator = local_reference(element,attr(element,"initiatingParticipantRef"));
 for (auto* child : elements(element)) {
  if (is(child,"incoming") || is(child,"outgoing") || is(child,"participantRef")) continue;
  if (!is(child,"messageFlowRef")) reject(child,"unsupported executable choreography task metadata");
  const auto flow = local_reference(child,trim(xml::content(child)));
  const auto sender = senders.find(flow);
  if (sender == senders.end()) reject(child,"expected a local choreography message flow");
  auto& reference = sender->second == initiator ? node.trigger : node.reply;
  if (!reference.empty()) reject(child,"expected one message flow in each direction");
  reference = flow;
 }
 if (node.trigger.empty() || node.reply.empty()) reject(element,"an initiating message and a reply are required");
 node.trigger_type = Trigger::message;
}

Process load_process(const xml::BpmnBundle& bundle, const std::string& source_xml) {
 const auto inspection = bundle.inspect();
 if (!inspection.diagnostics.empty()) {
  const auto& issue = inspection.diagnostics.front();
  throw std::invalid_argument(issue.element.file + "/" + issue.element.id + ": " + issue.reason);
 }
 const auto doc = xml::parse(source_xml);
 auto* definitions = xmlDocGetRootElement(doc.get());
 xmlNode *process = nullptr, *collaboration = nullptr, *subscription = nullptr;
 std::map<std::string,xmlNode*> properties;
 std::map<std::string,std::pair<xmlNode*,std::string>> shared_event_definition_nodes;
 std::map<std::string,xmlNode*> process_definitions;
 std::set<std::string> global_task_ids;
 Process result;
 for (auto* child : elements(definitions)) {
  if (is(child,"process")) {
   const auto id = required_id(child);
   process_definitions.emplace(id,child);
   if (!process) process = child;
  } else if (is(child,"choreography") && !process) process = child;
  else if (is(child,"globalTask") || is(child,"globalUserTask") || is(child,"globalManualTask") ||
          is(child,"globalScriptTask") || is(child,"globalBusinessRuleTask"))
   global_task_ids.insert(required_id(child));
  else if (is(child,"collaboration") && !collaboration) collaboration = child;
  else if (is(child,"correlationProperty")) properties.emplace(required_id(child),child);
  else if (is(child,"itemDefinition")) {
   const auto collection = attr(child,"isCollection");
   const auto item_kind = attr(child,"itemKind");
   const auto structure = attr(child,"structureRef");
   if ((!collection.empty() && collection!="false" && collection!="0") ||
       (!item_kind.empty() && item_kind!="Information") || !elements(child).empty() || structure.empty())
    reject(child,"only non-collection XML Schema scalar ItemDefinitions are supported");
   const auto [ns,type_name] = qname(child,structure);
   if (ns != xsd_ns) reject(child,"ItemDefinition must name a supported XML Schema scalar type");
   ScalarType type;
   if (type_name=="string") type=ScalarType::string;
   else if (type_name=="boolean") type=ScalarType::boolean;
   else if (type_name=="double") type=ScalarType::number;
   else if (type_name=="decimal") type=ScalarType::decimal;
   else if (type_name=="integer") type=ScalarType::integer;
   else if (type_name=="dateTime") type=ScalarType::date_time;
   else reject(child,"supported XML Schema scalar types are string, boolean, double, decimal, integer, and dateTime");
   const auto id=required_id(child);
   if (!result.item_definitions.emplace(id,type).second)
    reject(child,"duplicate ItemDefinition ID");
  }
  else if (is(child,"extension")) {
   const auto required = attr(child,"mustUnderstand");
   if (!required.empty() && required != "false" && required != "0")
    reject(child,"required extension has no BPMN execution implementation");
  } else if (is(child,"error")) {
   if (!attr(child,"structureRef").empty() || !elements(child).empty())
    reject(child,"only data-free Error definitions are supported by this execution profile");
   const auto id = required_id(child);
   const auto code = attr(child,"errorCode");
   if (!identifier(code) || !result.errors.emplace(id,code).second)
    reject(child,"Error requires a unique ID and an NCName errorCode");
  } else if (is(child,"message") || is(child,"signal") || is(child,"escalation")) {
   if (!elements(child).empty() || !attr(child,"itemRef").empty() || !attr(child,"structureRef").empty())
    reject(child,"message, signal and escalation payload schemas are outside the execution profile");
   const auto type = is(child,"message") ? Trigger::message :
    is(child,"signal") ? Trigger::signal : Trigger::escalation;
   if (type == Trigger::escalation &&
       std::any_of(result.triggers.begin(),result.triggers.end(),[](const auto& entry) {
        return entry.second == Trigger::escalation;
       })) reject(child,"only one local Escalation definition is supported");
   if (!result.triggers.emplace(required_id(child),type).second)
    reject(child,"duplicate local trigger definition ID");
  } else if (is(child,"signalEventDefinition") || is(child,"messageEventDefinition")) {
   if (!elements(child).empty() || !attr(child,"operationRef").empty())
    reject(child,"shared Message and Signal Event Definitions cannot contain payload or nested metadata");
   const auto id=required_id(child);
   const auto reference=attr(child,is(child,"messageEventDefinition") ? "messageRef" : "signalRef");
   if (!shared_event_definition_nodes.emplace(id,std::make_pair(child,reference)).second)
    reject(child,"duplicate shared event definition ID");
  } else if (!in_ns(child,diagram_ns)) reject(child,"unsupported execution definition");
 }
 for (const auto& [id,definition] : shared_event_definition_nodes) {
  const auto type=is(definition.first,"messageEventDefinition") ? Trigger::message : Trigger::signal;
  const auto trigger=local_reference(definition.first,definition.second);
  const auto found=result.triggers.find(trigger);
  if (found==result.triggers.end() || found->second!=type)
   reject(definition.first,"shared event definition must reference a local trigger of the corresponding type");
  result.event_definitions.emplace(id,SharedEventDefinition{type,trigger});
 }
 if (!process) reject(definitions,"one executable process or choreography is required");
 const bool choreography = is(process,"choreography");
 std::map<std::string,std::string> senders;
 if (choreography) {
  if (collaboration || !properties.empty())
   reject(process,"executable choreography requires standalone message flows");
  for (auto* child : elements(process)) {
   if (is(child,"participant") && (!attr(child,"processRef").empty() || !elements(child).empty()))
    reject(child,"only plain choreography participants are supported");
   if (!is(child,"messageFlow")) continue;
   if (!elements(child).empty()) reject(child,"unsupported executable choreography message flow metadata");
   if (!attr(child,"messageRef").empty()) trigger_reference(child,result,Trigger::message);
   senders.emplace(required_id(child),local_reference(child,attr(child,"sourceRef")));
  }
 } else {
  const auto executable = attr(process,"isExecutable");
  if (executable != "true" && executable != "1") reject(process,"declare isExecutable=true");
 }

 result.id = required_id(process);
 result.version = bundle.version();
 auto language = attr(definitions,"expressionLanguage");
 if (language.empty()) language = xpath_uri;
 std::vector<xmlNode*> nodes;
 std::vector<std::pair<xmlNode*,std::size_t>> flows, aliases;
 auto& node_ids = result.node_ids;
 auto& flow_ids = result.flow_ids;
 std::set<std::string> called_processes{result.id};
 load_scope(result,process,process_scope,0,nodes,flows,aliases,subscription,
            process_definitions,global_task_ids,called_processes);
 if (!choreography && process_definitions.size() != called_processes.size())
  reject(definitions,"the execution profile requires the entry process and up to eight uniquely called local processes");
 if (choreography && !process_definitions.empty())
  reject(definitions,"standalone choreography cannot contain executable process definitions");
 if (result.data_refs.size()+aliases.size() > max_nodes)
  reject(process,"executable model exceeds its data-object limit");
 for (const auto& [alias,container] : aliases) {
  const auto target = attr(alias,"dataObjectRef");
  const auto found = result.data_refs.find(target);
  if (found == result.data_refs.end() || found->first != found->second.object ||
      !visible(result,found->second.container,container) || !elements(alias).empty())
   reject(alias,"data-object reference must address a visible scalar object");
  const auto alias_type=item_type(result,alias,attr(alias,"itemSubjectRef"));
  if (alias_type && !found->second.type)
   reject(alias,"typed data-object reference cannot strengthen an untyped target");
  if (alias_type && alias_type != found->second.type)
   reject(alias,"data-object reference ItemDefinition must match its target");
  result.data_refs.emplace(required_id(alias),DataReference{target,container,found->second.type});
 }
 for (std::size_t i = 0; i < nodes.size(); ++i) {
  auto& node = result.nodes[i];
  if (node.kind == Kind::choreography_task) {
   choreography_exchange(nodes[i],node,senders);
   continue;
  }
  node_details(nodes[i],result,node,language);
  if (choreography && node.error_end)
   reject(nodes[i],"Error End Events require a root process scope");
  if ((node.compensation_handler || node.compensation_boundary || node.compensation_throw) &&
      node.container != process_scope)
   reject(nodes[i],"the executable compensation profile is process-scope only");
  if (node.compensation_handler && (node.has_io_specification || !node.input_map.empty() || !node.output_map.empty() ||
      node.multi_instance_cardinality || !node.loop_condition.empty()))
   reject(nodes[i],"compensation handlers cannot have ports or loops in this profile");
  if (choreography && node.terminate)
   reject(nodes[i],"Terminate End Events require a process scope");
  if (node.kind != Kind::boundary) continue;
  const auto owner = node_ids.find(local_reference(nodes[i],attr(nodes[i],"attachedToRef")));
  if (choreography && (!node.duration || !node.interrupting))
   reject(nodes[i],"executable choreography boundaries require an interrupting duration timer");
  if (owner == node_ids.end() || result.nodes[owner->second].container != node.container ||
      !boundary_owner(result.nodes[owner->second].kind))
   reject(nodes[i],"boundary event requires a supported activity in its own scope");
  if (node.trigger_type==Trigger::error &&
      result.nodes[owner->second].kind!=Kind::subprocess &&
      result.nodes[owner->second].kind!=Kind::call)
   reject(nodes[i],"this Error Boundary profile is limited to embedded Subprocess and local Call Activity owners");
  node.attached_to = owner->second;
  result.nodes[owner->second].boundaries.push_back(i);
 }
 std::map<std::size_t,std::size_t> compensation_handlers;
 std::function<void(xmlNode*)> resolve_associations = [&](xmlNode* parent) {
  for (auto* child : elements(parent)) {
   if (is(child,"association")) {
    const auto source = node_ids.find(attr(child,"sourceRef"));
    const auto target = node_ids.find(attr(child,"targetRef"));
    const bool touches_compensation = (source!=node_ids.end() && result.nodes[source->second].compensation_boundary) ||
      (target!=node_ids.end() && result.nodes[target->second].compensation_boundary);
    if (!touches_compensation) continue;
    if (source == node_ids.end() || target == node_ids.end() ||
        !result.nodes[source->second].compensation_boundary ||
        !result.nodes[target->second].compensation_handler ||
        result.nodes[source->second].container != result.nodes[target->second].container ||
        !elements(child).empty())
     reject(child,"the execution profile accepts only a direct association from a compensation boundary to one marked handler in the same process scope");
    if (!compensation_handlers.emplace(source->second,target->second).second)
     reject(child,"each compensation boundary has exactly one associated handler");
   } else resolve_associations(child);
  }
 };
 resolve_associations(definitions);
 for (std::size_t i = 0; i < result.nodes.size(); ++i)
  if (result.nodes[i].compensation_handler && !result.nodes[i].boundaries.empty())
   reject(nodes[i],"compensation handler activities cannot have attached boundary events in this profile");
 for (std::size_t i = 0; i < result.nodes.size(); ++i) {
  auto& node = result.nodes[i];
  if (node.compensation_boundary) {
   const auto handler = compensation_handlers.find(i);
   if (handler == compensation_handlers.end()) reject(nodes[i],"compensation boundary requires one associated compensation handler");
   auto& owner=result.nodes[*node.attached_to];
   if (owner.kind != Kind::work || owner.container != process_scope || owner.compensation_target.has_value() ||
       owner.has_io_specification ||
       owner.multi_instance_cardinality || !owner.loop_condition.empty())
    reject(nodes[i],"only a process-scope non-looping User, Manual, or Service Task without I/O mappings can register one compensation handler");
   owner.compensation_target = handler->second;
  }
 }
 for (const auto& [boundary,handler] : compensation_handlers) {
  (void)handler;
  if (!result.nodes[boundary].compensation_boundary)
   reject(nodes[boundary],"compensation association must originate at a compensation boundary");
 }
 std::set<std::size_t> registered_handlers;
 for (const auto& [boundary,handler] : compensation_handlers) {
  (void)boundary;
  if (!registered_handlers.insert(handler).second)
   reject(nodes[handler],"a compensation handler is associated with one activity only in this profile");
 }
 for (const auto& node : result.nodes) if (node.compensation_target)
  for (const auto boundary : node.boundaries)
   if (!result.nodes[boundary].compensation_boundary)
    reject(nodes[boundary],"compensation-enabled activities cannot combine compensation with other boundary triggers in this profile");
 const auto error_ends = std::count_if(result.nodes.begin(),result.nodes.end(),
  [](const Node& node) { return node.error_end; });
 if (error_ends != result.errors.size() || error_ends > 1)
  reject(definitions,"the execution profile supports one local, data-free Error End and its matching Error definition");
 load_correlation(result,subscription,collaboration,properties,language);
 for (const auto& [flow,container] : flows) {
  const auto id = required_id(flow);
  const auto source = node_ids.find(attr(flow,"sourceRef"));
  const auto target = node_ids.find(attr(flow,"targetRef"));
  if (source == node_ids.end() || target == node_ids.end() ||
      result.nodes[source->second].container != container || result.nodes[target->second].container != container)
   reject(flow,"sequence flow must connect two nodes in its own scope");
  auto& from = result.nodes[source->second];
  auto& to = result.nodes[target->second];
  std::string condition;
  bool condition_seen = false;
  const bool ignored_default_condition =
    (from.kind == Kind::exclusive || from.kind == Kind::inclusive ||
     from.kind == Kind::complex) &&
    attr(nodes[source->second],"default") == id;
  for (auto* child : elements(flow)) {
   if (!is(child,"conditionExpression") || condition_seen || !decision(from.kind))
    reject(flow,"only exclusive, inclusive and complex gateways may have a condition");
   condition_seen = true;
   if (!ignored_default_condition) condition = expression(child,language);
  }
  const auto index = result.flows.size();
  flow_ids.emplace(id,index);
  from.outgoing.push_back(index);
  to.incoming.push_back(index);
  result.flows.push_back({id,source->second,target->second,std::move(condition)});
 }
 for (std::size_t i = 0; i < nodes.size(); ++i) {
  auto& node = result.nodes[i];
  if (node.kind == Kind::boundary) {
   if (!node.incoming.empty() || (node.compensation_boundary ? !node.outgoing.empty() : node.outgoing.empty()))
    reject(nodes[i],"boundary event requires outgoing sequence flow and forbids incoming flow");
  } else if (node.compensation_handler) {
   if (!node.incoming.empty() || !node.outgoing.empty())
    reject(nodes[i],"compensation handlers stay outside normal sequence flow");
  } else {
   const bool event_gateway_start = node.kind == Kind::event_based && node.event_gateway_instantiate;
   if (event_gateway_start &&
       (node.container != process_scope || !node.incoming.empty()))
    reject(nodes[i],"an instantiated Event-Based Gateway must be a process-level start with no incoming flow");
   const bool start_source = node.kind == Kind::start || event_gateway_start;
   if (node.incoming.empty() != start_source ||
       node.outgoing.empty() != (node.kind == Kind::end))
    reject(nodes[i],"start has no incoming flow, end has no outgoing flow, and all other sides require a flow");
  }
  if (node.kind == Kind::event_based) {
   bool receives = false, catches_messages = false;
   if (node.outgoing.size() < 2) reject(nodes[i],"event-based gateway needs at least two alternatives");
   for (auto flow : node.outgoing) {
    const auto& target = result.nodes[result.flows[flow].target];
    if ((target.kind != Kind::catch_event && target.kind != Kind::receive) || target.incoming.size() != 1)
     reject(nodes[i],"each alternative must be an exclusively attached catch event or receive task");
    if (!target.boundaries.empty()) reject(nodes[i],"event-based alternatives cannot have boundary events");
    receives = receives || target.kind == Kind::receive;
    catches_messages = catches_messages || (target.kind == Kind::catch_event && target.trigger_type == Trigger::message);
   }
   if (receives && catches_messages)
    reject(nodes[i],"an event-based gateway cannot mix receive tasks and message catch events");
  }
  if (node.kind == Kind::complex) {
   for (auto flow : node.incoming)
    if (result.flows[flow].id == "waitingForStart")
     reject(nodes[i],"the incoming flow ID waitingForStart is reserved for gateway expressions");
  }
  const auto fallback = attr(nodes[i],"default");
  if (fallback.empty()) continue;
  const auto found = flow_ids.find(fallback);
  if (!decision(node.kind) ||
      found == flow_ids.end() || std::find(node.outgoing.begin(),node.outgoing.end(),found->second)==node.outgoing.end())
   reject(nodes[i],"default must be an outgoing flow of a decision gateway");
  node.fallback = found->second;
 }
 return result;
}

std::string program_fingerprint(const std::string& version, const std::string& source) {
 const auto frame = "raftdb-bpmn-token-v1\n" + version + '\n' + source;
 std::array<unsigned char,32> digest{};
 unsigned int length = 0;
 if (EVP_Digest(frame.data(),frame.size(),digest.data(),&length,EVP_sha256(),nullptr) != 1 ||
     length != digest.size())
  throw std::runtime_error("cannot fingerprint BPMN program");
 constexpr char digits[] = "0123456789abcdef";
 std::string result;
 result.reserve(digest.size()*2);
 for (unsigned char byte : digest) {
  result += digits[byte >> 4];
  result += digits[byte & 15];
 }
 return result;
}

}

struct Program::Data {
 std::string source;
 Process model;
 std::string fingerprint;

 explicit Data(const xml::BpmnBundle& bundle)
  : source(bundle.xml_documents().at(bundle.entry())), model(load_process(bundle,source)),
    fingerprint(program_fingerprint(model.version,source)) {}
};

Program::Program(std::shared_ptr<const Data> data) : data_(std::move(data)) {}

Program Program::load(const std::filesystem::path& entry, std::string version) {
 return Program(std::make_shared<Data>(xml::BpmnBundle::read(entry,std::move(version))));
}

Program Program::compile(const std::string& source, std::string version) {
 return Program(std::make_shared<Data>(xml::BpmnBundle::from_source(source,std::move(version))));
}

const std::string& Program::process() const { return data_->model.id; }
const std::string& Program::version() const { return data_->model.version; }
const std::string& Program::source() const { return data_->source; }
const std::string& Program::fingerprint() const { return data_->fingerprint; }
bool Program::has_element(const std::string& id) const { return data_->model.node_ids.count(id) != 0; }

ReachabilityResult Program::reachability_after(const std::string& element,
                                                const std::set<std::string>& targets,
                                                std::size_t max_depth) const {
 const auto& model = data_->model;
 const auto source = model.node_ids.find(element);
 if (source == model.node_ids.end() || max_depth == 0) return {Reachability::unknown, true};
 const auto valid_scope = [&](std::size_t scope_id) {
  const auto found = model.scopes.find(scope_id);
  if (found == model.scopes.end() || found->second.nodes.empty()) return false;
  const auto initial = found->second.initial;
  if (initial >= model.nodes.size() || model.nodes[initial].kind != Kind::start ||
      std::find(found->second.nodes.begin(),found->second.nodes.end(),initial) == found->second.nodes.end())
   return false;
  return std::count_if(found->second.nodes.begin(),found->second.nodes.end(),
                       [&](std::size_t node) { return model.nodes[node].kind == Kind::start; }) == 1;
 };
 const auto supported = [&](std::size_t index) {
  const auto& node = model.nodes[index];
  return node.boundaries.empty() &&
         (node.container == process_scope || valid_scope(node.container)) &&
         (node.kind != Kind::subprocess || valid_scope(index)) &&
         node.kind != Kind::catch_event && node.kind != Kind::boundary &&
         node.kind != Kind::receive && node.kind != Kind::choreography_task &&
         node.kind != Kind::inclusive && node.kind != Kind::event_based &&
         node.kind != Kind::complex && node.loop_condition.empty();
 };
 const auto fallback_depends_on_conditions = [&](std::size_t node_index,std::size_t flow_index) {
  const auto& node = model.nodes[node_index];
  return node.kind == Kind::exclusive && node.fallback && *node.fallback == flow_index &&
         std::any_of(node.outgoing.begin(),node.outgoing.end(),[&](std::size_t sibling) {
          return sibling != flow_index && !model.flows[sibling].condition.empty();
         });
 };
 struct Visit { std::size_t node, depth; bool uncertain; };
 std::vector<Visit> queue;
 std::map<std::pair<std::size_t,bool>,std::size_t> visited;
 bool unresolved = !supported(source->second);
 bool truncated = false;
 bool uncertain_target = false;
 const auto enqueue = [&](std::size_t node,std::size_t depth,bool uncertain) {
  if (depth > max_depth) { truncated = true; return; }
  const auto state = std::make_pair(node,uncertain);
  const auto previous = visited.find(state);
  if (previous != visited.end() && previous->second <= depth) return;
  visited[state] = depth;
  queue.push_back({node,depth,uncertain});
 };
 if (model.nodes[source->second].kind == Kind::subprocess) {
  const auto scope = model.scopes.find(source->second);
  if (scope == model.scopes.end() || !valid_scope(source->second)) unresolved = true;
  else enqueue(scope->second.initial,1,unresolved);
 } else {
  for (const auto flow_index : model.nodes[source->second].outgoing) {
   const auto& flow = model.flows[flow_index];
   enqueue(flow.target,1,unresolved || !flow.condition.empty());
  }
 }
 for (std::size_t cursor = 0; cursor < queue.size(); ++cursor) {
  const auto visit = queue[cursor];
  const auto& node = model.nodes[visit.node];
  if (targets.count(node.id)) {
   if (!visit.uncertain) return {Reachability::can_reach,false};
   uncertain_target = true;
   continue;
  }
  const bool node_uncertain = visit.uncertain || !supported(visit.node);
  if (!supported(visit.node)) unresolved = true;
  if (node.kind == Kind::subprocess || node.kind == Kind::call) {
   const auto scope = model.scopes.find(visit.node);
   if (scope == model.scopes.end() || !valid_scope(visit.node)) unresolved = true;
   else enqueue(scope->second.initial,visit.depth+1,node_uncertain);
   continue;
  }
  if (node.kind == Kind::end && node.container != process_scope) {
   const auto parent = node.container;
   if (parent >= model.nodes.size() || model.nodes[parent].kind != Kind::subprocess) {
    unresolved = true;
    continue;
   }
   const bool parent_uncertain = node_uncertain || !supported(parent);
   if (!supported(parent)) unresolved = true;
   for (const auto flow_index : model.nodes[parent].outgoing) {
    const auto& flow = model.flows[flow_index];
    enqueue(flow.target,visit.depth+1,parent_uncertain || !flow.condition.empty() ||
            fallback_depends_on_conditions(parent,flow_index));
   }
   continue;
  }
  for (const auto flow_index : node.outgoing) {
   const auto& flow = model.flows[flow_index];
   enqueue(flow.target,visit.depth+1,node_uncertain || !flow.condition.empty() ||
           fallback_depends_on_conditions(visit.node,flow_index));
  }
 }
 if (uncertain_target || unresolved || truncated)
  return {Reachability::unknown,truncated};
 return {Reachability::cannot_reach,false};
}

struct Execution::Impl {
 std::shared_ptr<const Program::Data> program;
 const Process& model;
 State state;

 explicit Impl(std::shared_ptr<const Program::Data> pinned)
  : program(std::move(pinned)), model(program->model) {}

 ScopeMarking save_marking(const Marking& marking) const {
  ScopeMarking saved;
  for (const auto& [flow,count] : marking.tokens) saved.tokens.emplace(model.flows[flow].id,count);
  for (const auto& [gateway,consumed] : marking.resetting) {
   auto& marked = saved.resetting[model.nodes[gateway].id];
   for (auto flow : consumed) marked.push_back(model.flows[flow].id);
  }
  return saved;
 }

 SubprocessScope save_scope(const ActiveScope& scope) const {
  return {model.nodes[scope.container].id,scope.parent,save_marking(scope.marking),scope.data};
 }

 Checkpoint checkpoint() const {
  Checkpoint result;
  result.program = program->fingerprint;
  result.started = state.started;
  result.terminated = state.terminated;
  result.failed = state.failed;
  result.error_code = state.error_code;
  result.next_activation = state.next;
  result.next_completion_order = state.next_completion_order;
  for (const auto& completed : state.completed_activities)
   result.completed_activities.push_back({model.nodes[completed.activity].id,
      model.nodes[completed.handler].id,completed.scope,completed.order});
  for (const auto& [id,run] : state.compensation_runs) {
   CheckpointCompensationRun saved{model.nodes[run.event].id,run.scope,run.activation,{},std::nullopt};
   for (const auto& item : run.pending)
    saved.pending.push_back({model.nodes[item.activity].id,model.nodes[item.handler].id,item.scope,item.order});
   if (run.active) saved.active=CheckpointCompletedActivity{model.nodes[run.active->activity].id,
      model.nodes[run.active->handler].id,run.active->scope,run.active->order};
   result.compensation_runs.emplace(id,std::move(saved));
  }
  result.compensation_work = state.compensation_work;
  const auto& root = state.scopes.at(0);
  result.data = root.data;
  auto marking = save_marking(root.marking);
  result.tokens = std::move(marking.tokens);
  result.resetting = std::move(marking.resetting);
  for (const auto& [id,scope] : state.scopes)
   if (id) result.scopes.emplace(id,save_scope(scope));
  for (const auto& [activation,work] : state.work) {
  CheckpointWork pending{model.nodes[work.node].id,work.inputs,work.race,work.due,work.attached_to,{},work.scope,
                          work.awaiting_reply,work.loop_counter};
   for (auto boundary : work.fired_boundary_timers)
    pending.fired_boundary_timers.push_back(model.nodes[boundary].id);
   result.work.emplace(activation,std::move(pending));
  }
  for (const auto& [activation,race] : state.races)
   result.races.emplace(activation,CheckpointRace{model.nodes[race.node].id,race.scope});
  return result;
 }

 void restore_marking(ActiveScope& scope, const std::map<std::string,std::size_t>& tokens,
                      const std::map<std::string,std::vector<std::string>>& resetting, std::size_t& live) const {
  for (const auto& [id,count] : tokens) {
   const auto at = model.flow_ids.find(id);
   if (at == model.flow_ids.end() || model.nodes[model.flows[at->second].source].container != scope.container ||
       count == 0 || count > max_live-live)
    throw std::invalid_argument("invalid sequence-flow tokens in BPMN checkpoint scope");
   scope.marking.tokens.emplace(at->second,count);
   live += count;
  }
  for (const auto& [id,flows] : resetting) {
   const auto at = model.node_ids.find(id);
   if (at == model.node_ids.end() || model.nodes[at->second].kind != Kind::complex ||
       model.nodes[at->second].container != scope.container || flows.empty() || flows.size() > model.flows.size())
    throw std::invalid_argument("invalid complex gateway in BPMN checkpoint scope");
   auto& consumed = scope.marking.resetting[at->second];
   for (const auto& flow : flows) {
    const auto index = model.flow_ids.find(flow);
    if (index == model.flow_ids.end() || model.flows[index->second].target != at->second ||
        !consumed.insert(index->second).second)
     throw std::invalid_argument("invalid complex gateway inputs in BPMN checkpoint");
   }
  }
 }

 void restore_data(ActiveScope& scope, const Values& data) const {
  for (const auto& [key,value] : data) {
   const auto reference = model.data_refs.find(key);
   const bool canonical = reference != model.data_refs.end() && reference->second.object == key &&
                          reference->second.container == scope.container;
   const bool root_variable = scope.container == process_scope && reference == model.data_refs.end();
   if (!identifier(key) || (!canonical && !root_variable))
    throw std::invalid_argument("invalid data name for BPMN checkpoint scope");
   check_value(value);
   if (reference != model.data_refs.end() && !matches_type(value,reference->second.type))
    throw std::invalid_argument("BPMN checkpoint data violates its declared ItemDefinition");
  }
  scope.data = data;
 }

 bool in_scope(const State& current, std::uint64_t scope, std::uint64_t activation, const Node& node) const {
  const auto found = current.scopes.find(scope);
  return scope < activation && found != current.scopes.end() && found->second.container == node.container;
 }

 void restore(const Checkpoint& saved) {
  if ((saved.format != 1 && saved.format != 2 && saved.format != 3 && saved.format != 4) || saved.program != program->fingerprint)
   throw std::invalid_argument("checkpoint belongs to a different BPMN program or format");
  if (!saved.started) {
   if (saved.next_activation != 1 || !saved.tokens.empty() || !saved.work.empty() ||
       !saved.data.empty() || !saved.resetting.empty() || !saved.races.empty() || !saved.scopes.empty() ||
       !saved.completed_activities.empty() || !saved.compensation_runs.empty() || !saved.compensation_work.empty() ||
       saved.terminated || saved.failed || !saved.error_code.empty())
    throw std::invalid_argument("unstarted BPMN checkpoint contains execution state");
   return;
  }
  if (saved.next_activation < 2 || saved.tokens.size() > model.flows.size() ||
      saved.resetting.size() > model.nodes.size() || saved.races.size() > saved.work.size() ||
      saved.scopes.size() > saved.work.size() || saved.work.size() > max_live || saved.data.size() > 2*max_nodes ||
      saved.completed_activities.size() > max_live || saved.compensation_runs.size() > max_live ||
      saved.compensation_work.size() > max_live || !saved.next_completion_order)
   throw std::invalid_argument("BPMN checkpoint exceeds execution bounds");
  if (saved.terminated && (!saved.tokens.empty() || !saved.work.empty() || !saved.resetting.empty() ||
      !saved.races.empty() || !saved.scopes.empty() ||
      std::none_of(model.nodes.begin(),model.nodes.end(),[](const Node& node) {
       return node.container == process_scope && node.terminate;
      })))
   throw std::invalid_argument("invalid terminated BPMN checkpoint");
  if (saved.failed && (saved.format < 4 || saved.terminated || saved.error_code.empty() || saved.error_code.size() > 128 ||
      !saved.tokens.empty() || !saved.work.empty() || !saved.resetting.empty() || !saved.races.empty() ||
      !saved.scopes.empty() || !saved.compensation_runs.empty() || !saved.compensation_work.empty() ||
      std::none_of(model.nodes.begin(),model.nodes.end(),[&](const Node& node) {
       return node.error_end && node.error_code == saved.error_code;
      })))
   throw std::invalid_argument("invalid failed BPMN checkpoint");
  if (!saved.failed && !saved.error_code.empty())
   throw std::invalid_argument("BPMN checkpoint error code requires a failed state");
  State loaded;
  loaded.started = true;
  loaded.terminated = saved.terminated;
  loaded.failed = saved.failed;
  loaded.error_code = saved.error_code;
  loaded.next = saved.next_activation;
  loaded.next_completion_order = saved.next_completion_order;
  auto restore_completed = [&](const CheckpointCompletedActivity& item) {
   const auto activity=model.node_ids.find(item.activity), handler=model.node_ids.find(item.handler);
   if (activity==model.node_ids.end() || handler==model.node_ids.end() || !item.order ||
       item.order>=saved.next_completion_order || item.scope!=0 ||
       model.nodes[activity->second].compensation_target!=std::optional<std::size_t>(handler->second))
    throw std::invalid_argument("invalid completed activity in BPMN compensation checkpoint");
   return State::CompletedActivity{activity->second,handler->second,item.scope,item.order};
  };
  std::set<std::uint64_t> completion_orders;
  std::uint64_t previous_order=0;
  for (const auto& item : saved.completed_activities) {
   auto restored=restore_completed(item);
   if (!completion_orders.insert(restored.order).second || restored.order<=previous_order)
    throw std::invalid_argument("unordered or duplicate BPMN compensation completion order");
   previous_order=restored.order;
   loaded.completed_activities.push_back(restored);
  }
  for (const auto& [id,run] : saved.compensation_runs) {
   const auto event=model.node_ids.find(run.event);
   if (id!=run.activation || id<2 || id>=loaded.next || event==model.node_ids.end() ||
       model.nodes[event->second].kind!=Kind::compensate_throw || run.scope!=0)
    throw std::invalid_argument("invalid active BPMN compensation run");
   State::CompensationRun restored{event->second,run.scope,run.activation,{},std::nullopt};
   previous_order=0;
   for (const auto& item : run.pending) {
    auto completed=restore_completed(item);
    if (!completion_orders.insert(completed.order).second || completed.order<=previous_order)
     throw std::invalid_argument("unordered or duplicate pending BPMN compensation order");
    previous_order=completed.order;
    restored.pending.push_back(completed);
   }
   if (run.active) {
    auto active=restore_completed(*run.active);
    if (!completion_orders.insert(active.order).second || active.order<=previous_order)
     throw std::invalid_argument("invalid active completed activity in BPMN compensation checkpoint");
    restored.active=active;
   }
   loaded.compensation_runs.emplace(id,std::move(restored));
  }
  for (const auto& [activation,run] : saved.compensation_work) {
   if (activation<2 || activation>=loaded.next || !loaded.compensation_runs.count(run) ||
       !loaded.compensation_work.emplace(activation,run).second)
    throw std::invalid_argument("invalid active compensation handler in BPMN checkpoint");
  }
  std::map<std::uint64_t,std::size_t> active_handlers;
  for (const auto& [activation,run] : loaded.compensation_work) { (void)activation; ++active_handlers[run]; }
  if (loaded.compensation_runs.size()!=loaded.compensation_work.size() ||
      std::any_of(loaded.compensation_runs.begin(),loaded.compensation_runs.end(),[&](const auto& run) {
       return active_handlers[run.first]!=1;
      }))
   throw std::invalid_argument("incomplete active BPMN compensation run in checkpoint");
  auto live = saved.work.size();
  auto& root = loaded.scopes.at(0);
  restore_marking(root,saved.tokens,saved.resetting,live);
  restore_data(root,saved.data);
  std::size_t nested_values = 0;
  for (const auto& [id,scope] : saved.scopes) {
   const auto node = model.node_ids.find(scope.element);
   const auto owner = saved.work.find(id);
   if (id < 2 || id >= loaded.next || node == model.node_ids.end() ||
       (model.nodes[node->second].kind != Kind::subprocess && model.nodes[node->second].kind != Kind::call) ||
       !in_scope(loaded,scope.parent,id,model.nodes[node->second]) ||
       owner == saved.work.end() || owner->second.element != scope.element || owner->second.scope != scope.parent)
    throw std::invalid_argument("invalid embedded subprocess in BPMN checkpoint");
   if (scope.data.size() > max_nested_values-nested_values)
    throw std::invalid_argument("BPMN checkpoint exceeds nested data limit");
   nested_values += scope.data.size();
   auto& child = loaded.scopes.emplace(id,ActiveScope{node->second,scope.parent,{},{}}).first->second;
   restore_marking(child,scope.marking.tokens,scope.marking.resetting,live);
   restore_data(child,scope.data);
  }
  for (const auto& [activation,race] : saved.races) {
   const auto at = model.node_ids.find(race.element);
   const bool root_start_race = activation == 1 && race.scope == 0 && at != model.node_ids.end() &&
       model.nodes[at->second].kind == Kind::event_based &&
       model.nodes[at->second].event_gateway_instantiate &&
       model.nodes[at->second].container == process_scope;
   if ((activation < 2 && !root_start_race) || activation >= loaded.next || at == model.node_ids.end() ||
       model.nodes[at->second].kind != Kind::event_based || saved.work.count(activation) ||
       !in_scope(loaded,race.scope,activation,model.nodes[at->second]))
    throw std::invalid_argument("invalid event race in BPMN checkpoint");
   loaded.races.emplace(activation,Race{at->second,race.scope});
  }
  std::map<std::uint64_t,std::set<std::size_t>> alternatives, listeners;
  for (const auto& [activation,work] : saved.work) {
   const auto at = model.node_ids.find(work.element);
   if (activation < 2 || activation >= loaded.next || at == model.node_ids.end())
    throw std::invalid_argument("invalid work activation in BPMN checkpoint");
   const auto& node = model.nodes[at->second];
   const bool compensation_pending=loaded.compensation_work.count(activation)!=0;
   if (!in_scope(loaded,work.scope,activation,node) ||
       (!external(node.kind) && node.kind != Kind::subprocess && node.kind != Kind::call) ||
       ((node.kind == Kind::subprocess || node.kind == Kind::call) && !saved.scopes.count(activation)) ||
       (work.awaiting_reply && node.kind != Kind::choreography_task) ||
       (compensation_pending != node.compensation_handler) ||
       ((!node.loop_condition.empty() || node.multi_instance_cardinality.has_value()) != (work.loop_counter != 0)) ||
       work.loop_counter > max_loop_iterations ||
       (node.loop_maximum && work.loop_counter > *node.loop_maximum) ||
       (node.multi_instance_cardinality && work.loop_counter > *node.multi_instance_cardinality) ||
       work.inputs.size() != node.input_map.size() ||
       work.due.has_value() != node.duration.has_value())
    throw std::invalid_argument("invalid work inputs in BPMN checkpoint");
   for (const auto& [key,value] : work.inputs) {
    if (!node.input_map.count(key)) throw std::invalid_argument("unknown work input in BPMN checkpoint");
    check_value(value);
    const auto type = node.input_types.find(key);
    if (type != node.input_types.end() && !matches_type(value,type->second))
     throw std::invalid_argument("work input violates its declared ItemDefinition in BPMN checkpoint");
    const auto mapped = model.data_refs.find(node.input_map.at(key));
    if (mapped == model.data_refs.end() || !matches_type(value,mapped->second.type))
     throw std::invalid_argument("work input violates its mapped data object's ItemDefinition in BPMN checkpoint");
   }
   Pending pending{at->second,work.inputs,work.race,work.due,work.attached_to,{},work.scope,
                   work.awaiting_reply,work.loop_counter};
   for (const auto& id : work.fired_boundary_timers) {
    const auto timer = model.node_ids.find(id);
    if (timer == model.node_ids.end()) throw std::invalid_argument("unknown fired BPMN boundary timer");
    const auto& boundary = model.nodes[timer->second];
    if (boundary.attached_to != at->second || !boundary.duration || boundary.interrupting ||
        !pending.fired_boundary_timers.insert(timer->second).second)
     throw std::invalid_argument("invalid fired BPMN boundary timer in checkpoint");
   }
   if (node.attached_to) {
    const auto owner = loaded.work.find(work.attached_to);
    if (work.race || owner == loaded.work.end() || owner->second.node != *node.attached_to ||
        owner->second.scope != work.scope ||
        owner->second.fired_boundary_timers.count(at->second) ||
        !listeners[work.attached_to].insert(at->second).second)
     throw std::invalid_argument("invalid BPMN boundary attachment in checkpoint");
   } else {
    if (compensation_pending) {
     if (work.attached_to || work.race || work.scope!=0 || !model.nodes[at->second].compensation_handler)
      throw std::invalid_argument("invalid pending BPMN compensation handler");
    } else {
     if (node.incoming.empty()) throw std::invalid_argument("pending BPMN work has no incoming flow");
     const auto origin = model.flows[node.incoming.front()].source;
     const bool racing = model.nodes[origin].kind == Kind::event_based;
     if (work.attached_to || racing != (work.race != 0) || (racing &&
         (work.race >= activation || !loaded.races.count(work.race) || loaded.races.at(work.race).node != origin ||
          loaded.races.at(work.race).scope != work.scope ||
          !alternatives[work.race].insert(at->second).second)))
      throw std::invalid_argument("invalid pending event alternative in BPMN checkpoint");
    }
   }
   loaded.work.emplace(activation,std::move(pending));
  }
  for (const auto& [activation,race] : loaded.races)
   if (alternatives[activation].size() != model.nodes[race.node].outgoing.size())
    throw std::invalid_argument("incomplete event race in BPMN checkpoint");
  for (const auto& [activation,work] : loaded.work) {
   const auto found = listeners.find(activation);
   const auto armed = found == listeners.end() ? 0u : found->second.size();
   const auto expected_listeners=std::count_if(model.nodes[work.node].boundaries.begin(),
      model.nodes[work.node].boundaries.end(),[&](std::size_t boundary) {
       return !model.nodes[boundary].compensation_boundary;
      });
   if (armed+work.fired_boundary_timers.size() != expected_listeners)
    throw std::invalid_argument("incomplete BPMN boundary activity in checkpoint");
  }
  for (const auto& [activation,run] : loaded.compensation_work) {
   const auto active=loaded.work.find(activation);
   const auto active_run=loaded.compensation_runs.find(run);
   if (active==loaded.work.end() || active_run==loaded.compensation_runs.end() ||
       !model.nodes[active->second.node].compensation_handler || !active_run->second.active ||
       active_run->second.active->handler!=active->second.node)
    throw std::invalid_argument("active compensation run has no matching handler work in checkpoint");
  }
  for (const auto& [id,run] : loaded.compensation_runs) {
   (void)id;
   if (run.active && std::none_of(loaded.compensation_work.begin(),loaded.compensation_work.end(),
       [&](const auto& entry) { return entry.second==run.activation; }))
    throw std::invalid_argument("active completed activity has no matching compensation handler work");
  }
  if (next_enabled(loaded) || completed_scope(loaded))
   throw std::invalid_argument("BPMN checkpoint has enabled internal work");
  state = std::move(loaded);
 }

 ExecutionStep snapshot(const State& current, std::vector<TraceEvent> trace = {}) const {
  const auto& root = current.scopes.at(0);
  auto marking = save_marking(root.marking);
  ExecutionStep result{Status::ready,std::move(trace),std::move(marking.tokens),{},root.data,
                       std::move(marking.resetting),{}};
  for (const auto& [id,scope] : current.scopes)
   if (id) result.scopes.emplace(id,save_scope(scope));
  for (const auto& [activation, work] : current.work) {
   const auto& node = model.nodes[work.node];
   if (!external(node.kind)) continue;
  result.work.push_back({activation,node.id,work.inputs,work.awaiting_reply ? node.reply : node.trigger,work.due,
                          model.message_keys.count(node.trigger)!=0,work.attached_to,work.scope,work.loop_counter});
  }
  result.error_code = current.error_code;
  if (current.failed) result.status = Status::failed;
  else if (current.terminated) result.status = Status::terminated;
  else if (current.started) result.status = !result.work.empty() ? Status::waiting
     : result.tokens.empty() && result.scopes.empty() ? Status::completed : Status::blocked;
  return result;
 }

 // Tables 13.3 and 13.5 check paths that have yet to enter the join. Active
 // work can emit a token along any outgoing flow when it completes.
 bool delays_join(const Marking& marking, std::size_t join, std::vector<std::size_t> path,
                  const std::set<std::size_t>* consumed) const {
  bool reaches_empty = false;
  std::vector<bool> visited(model.flows.size());
  while (!path.empty()) {
   const auto flow = path.back();
   path.pop_back();
   if (visited[flow]) continue;
   visited[flow] = true;
   const auto target = model.flows[flow].target;
   if (target == join) {
    if (marking.count(flow) || (consumed && consumed->count(flow))) return false;
    reaches_empty = true;
   } else {
    const auto& edges = model.nodes[target].outgoing;
    path.insert(path.end(),edges.begin(),edges.end());
   }
  }
  return reaches_empty;
 }

 bool synchronized(const State& current, std::uint64_t scope, std::size_t index,
                   const std::set<std::size_t>* consumed = nullptr) const {
  const auto& marking = current.scopes.at(scope).marking;
  for (const auto& token : marking.tokens)
   if (delays_join(marking,index,{token.first},consumed)) return false;
  for (const auto& [activation,work] : current.work)
   if (work.scope == scope && delays_join(marking,index,model.nodes[work.node].outgoing,consumed)) return false;
  for (const auto& [activation,run] : current.compensation_runs) {
   (void)activation;
   if (run.scope == scope && delays_join(marking,index,model.nodes[run.event].outgoing,consumed)) return false;
  }
  return true;
 }

 Values gateway_values(const Marking& marking, const Node& node, bool resetting) const {
  Values values{{"waitingForStart",!resetting}};
  for (auto flow : node.incoming)
   values.emplace(model.flows[flow].id,static_cast<double>(marking.count(flow)));
  return values;
 }

 bool enabled(const State& current, std::uint64_t scope, std::size_t index) const {
  const auto& node = model.nodes[index];
  if (node.kind == Kind::start || node.kind == Kind::boundary || node.compensation_handler) return false;
  const auto& marking = current.scopes.at(scope).marking;
  const auto has_token = [&](std::size_t edge) { return marking.count(edge) != 0; };
  if (node.kind == Kind::parallel)
   return std::all_of(node.incoming.begin(),node.incoming.end(),has_token);
  if (node.kind == Kind::complex) {
   const auto phase = marking.resetting.find(index);
   if (phase != marking.resetting.end()) return synchronized(current,scope,index,&phase->second);
   if (std::none_of(node.incoming.begin(),node.incoming.end(),has_token)) return false;
   const auto values = gateway_values(marking,node,false);
   return evaluate(model,current,scope,node.activation_condition,node.id,&values);
  }
  if (std::none_of(node.incoming.begin(),node.incoming.end(),has_token)) return false;
  if (node.kind != Kind::inclusive || std::all_of(node.incoming.begin(),node.incoming.end(),has_token))
   return true;
  return synchronized(current,scope,index);
 }

 void leave(State& current, std::vector<TraceEvent>& trace, const Node& node,
            std::uint64_t activation, std::uint64_t scope, bool resetting = false) const {
  trace.push_back({"activity.leave",node.id,activation});
  auto& marking = current.scopes.at(scope).marking;
  const bool choice = decision(node.kind);
  const auto local = node.kind == Kind::complex ? gateway_values(marking,node,resetting) : Values{};
  std::vector<std::size_t> outgoing;
  for (auto edge : node.outgoing) {
   if (edge == node.fallback) continue;
   const auto& flow = model.flows[edge];
   if (choice && !evaluate(model,current,scope,flow.condition,flow.id,local.empty() ? nullptr : &local)) continue;
   outgoing.push_back(edge);
   if (node.kind == Kind::exclusive) break;
  }
  if (choice && outgoing.empty()) {
   if (node.fallback) outgoing.push_back(*node.fallback);
   else if (!resetting) throw std::invalid_argument("no outgoing condition matched at " + node.id);
  }
  for (auto edge : outgoing) {
   ++marking.tokens[edge];
   trace.push_back({"flow.take",model.flows[edge].id,activation});
  }
 }

 std::uint64_t begin(State& current, std::vector<TraceEvent>& trace, const Node& node) const {
  if (current.next == std::numeric_limits<std::uint64_t>::max())
   throw std::overflow_error("BPMN activation counter exhausted");
  const auto activation = current.next++;
  trace.push_back({"activity.enter",node.id,activation});
  trace.push_back({"activity.start",node.id,activation});
  return activation;
 }

 void arm(State& current, std::vector<TraceEvent>& trace, std::size_t index, std::uint64_t activation,
          std::uint64_t scope, Instant effective, std::uint64_t race, std::uint64_t attached_to = 0,
          std::uint64_t loop_counter = 0) const {
  const auto& node = model.nodes[index];
  Pending work{index,{},race,{},attached_to,{},scope,false,loop_counter};
  if (node.duration) {
   if (effective > std::numeric_limits<Instant>::max()-*node.duration)
    throw std::invalid_argument("BPMN timer due time is out of range");
   work.due = effective+*node.duration;
   trace.push_back({"activity.timer",node.id,activation});
  }
  for (const auto& [port,key] : node.input_map) {
   const auto* value = data_value(model,current,scope,key);
   if (!value) throw std::invalid_argument("missing task input " + node.id + "/" + port);
   const auto type=node.input_types.find(port);
   if (type!=node.input_types.end() && !matches_type(*value,type->second))
    throw std::invalid_argument("task input violates its declared ItemDefinition " + node.id + "/" + port);
   work.inputs.emplace(port,*value);
  }
  current.work.emplace(activation,std::move(work));
  trace.push_back({"activity.wait",node.id,activation});
 }

 bool loop_condition(const State& current, std::uint64_t scope, const Node& node,
                     std::uint64_t counter) const {
  Values local{{"loopCounter",static_cast<double>(counter)}};
  return evaluate(model,current,scope,node.loop_condition,node.id,&local);
 }

 bool multi_instance_complete(const State& current, std::uint64_t scope, const Node& node,
                              std::uint64_t completed) const {
  if (node.multi_instance_completion_condition.empty()) return false;
  // Sequential instances are created one at a time, after the previous instance completes.
  // At this evaluation point all created instances are completed and none remain active.
  Values local{{"numberOfInstances",static_cast<double>(completed)},
               {"numberOfActiveInstances",0.0},
               {"numberOfCompletedInstances",static_cast<double>(completed)},
               {"numberOfTerminatedInstances",0.0}};
  return evaluate(model,current,scope,node.multi_instance_completion_condition,node.id,&local);
 }

 void arm_boundary(State& current, std::vector<TraceEvent>& trace, std::size_t index,
                   std::uint64_t owner, Instant effective) const {
  if (model.nodes[index].compensation_boundary) return;
  const auto activation = begin(current,trace,model.nodes[index]);
  arm(current,trace,index,activation,current.work.at(owner).scope,effective,0,owner);
 }

 void start_compensation(State& current, std::vector<TraceEvent>& trace, std::uint64_t run_id) const {
  auto& run=current.compensation_runs.at(run_id);
  if (run.pending.empty()) {
   if (run.active) throw std::logic_error("compensation run completed with an active handler");
   const auto event=run.event;
   const auto scope=run.scope;
   current.compensation_runs.erase(run_id);
   const auto& node=model.nodes[event];
   trace.push_back({"compensation.complete",node.id,run_id});
   leave(current,trace,node,run_id,scope);
   return;
  }
  const auto item=run.pending.back();
  run.pending.pop_back();
  run.active=item;
  const auto& handler=model.nodes[item.handler];
  const auto activation=begin(current,trace,handler);
  current.work.emplace(activation,Pending{item.handler,{},0,{},0,{},item.scope,false,0});
  current.compensation_work.emplace(activation,run_id);
  trace.push_back({"compensation.execute",model.nodes[item.activity].id,activation});
  trace.push_back({"activity.wait",handler.id,activation});
 }

 void begin_compensation(State& current, std::vector<TraceEvent>& trace, std::size_t event,
                        std::uint64_t activation, std::uint64_t scope) const {
  State::CompensationRun run{event,scope,activation,{},std::nullopt};
  std::sort(current.completed_activities.begin(),current.completed_activities.end(),
            [](const auto& a,const auto& b) { return a.order < b.order; });
  for (const auto& completed : current.completed_activities)
   if (completed.scope == scope) run.pending.push_back(completed);
  current.completed_activities.erase(std::remove_if(current.completed_activities.begin(),
    current.completed_activities.end(),[&](const auto& completed) { return completed.scope == scope; }),
    current.completed_activities.end());
  current.compensation_runs.emplace(activation,std::move(run));
  trace.push_back({"compensation.start",model.nodes[event].id,activation});
  start_compensation(current,trace,activation);
 }

 void discard(std::vector<TraceEvent>& trace, std::uint64_t activation, const Pending& pending) const {
  const auto& id = model.nodes[pending.node].id;
  trace.push_back({"activity.discard",id,activation});
  trace.push_back({"activity.leave",id,activation});
 }

 void withdraw_boundaries(State& current, std::vector<TraceEvent>& trace, std::uint64_t owner) const {
  for (auto work = current.work.begin(); work != current.work.end();) {
   if (work->second.attached_to != owner) {
    ++work;
    continue;
   }
   discard(trace,work->first,work->second);
   work = current.work.erase(work);
  }
 }

 void withdraw_scope_contents(State& current, std::vector<TraceEvent>& trace, std::uint64_t scope_id) const {
  std::set<std::uint64_t> withdrawn{scope_id};
  // Parents have smaller activation IDs, so each child is visited after its parent.
  for (const auto& [id,scope] : current.scopes)
   if (withdrawn.count(scope.parent)) withdrawn.insert(id);
  for (auto work = current.work.begin(); work != current.work.end();) {
   if (!withdrawn.count(work->second.scope)) {
    ++work;
    continue;
   }
   discard(trace,work->first,work->second);
   work = current.work.erase(work);
  }
  for (auto race = current.races.begin(); race != current.races.end();) {
   if (!withdrawn.count(race->second.scope)) {
    ++race;
    continue;
   }
   const auto& id = model.nodes[race->second.node].id;
   trace.push_back({"activity.discard",id,race->first});
   trace.push_back({"activity.leave",id,race->first});
   race = current.races.erase(race);
  }
  withdrawn.erase(scope_id);
  for (const auto id : withdrawn) current.scopes.erase(id);
  current.scopes.at(scope_id).marking = {};
 }

 void enter(State& current, std::vector<TraceEvent>& trace, std::size_t index, Instant effective,
            std::uint64_t scope, std::uint64_t race = 0) const {
  const auto& node = model.nodes[index];
  auto& marking = current.scopes.at(scope).marking;
  const auto phase = marking.resetting.find(index);
  const bool resetting = phase != marking.resetting.end();
  std::set<std::size_t> consumed;
  for (const auto edge : node.incoming) {
   const auto token = marking.tokens.find(edge);
   if (token == marking.tokens.end() || (resetting && phase->second.count(edge))) continue;
   if (!--token->second) marking.tokens.erase(token);
   if (node.kind == Kind::complex) {
    if (!resetting) consumed.insert(edge);
   } else if (node.kind != Kind::parallel && node.kind != Kind::inclusive) break;
  }
  if ((node.multi_instance_cardinality && *node.multi_instance_cardinality == 0) ||
      (!node.loop_condition.empty() &&
       ((node.loop_maximum && *node.loop_maximum == 0) ||
        (node.loop_test_before && !loop_condition(current,scope,node,1))))) {
   trace.push_back({"activity.loop.skip",node.id,0});
   for (auto edge : node.outgoing) {
    ++marking.tokens[edge];
    trace.push_back({"flow.take",model.flows[edge].id,0});
   }
   return;
  }
  const auto activation = begin(current,trace,node);
  if (node.kind == Kind::event_based) {
   // Arm all alternatives together before the scheduler can advance another node.
   current.races.emplace(activation,Race{index,scope});
   for (auto edge : node.outgoing) {
    const auto& flow = model.flows[edge];
    ++marking.tokens[edge];
    trace.push_back({"flow.take",flow.id,activation});
    enter(current,trace,flow.target,effective,scope,activation);
   }
   return;
  }
  if (node.kind == Kind::compensate_throw) {
   begin_compensation(current,trace,index,activation,scope);
   return;
  }
  if (node.kind == Kind::signal_throw || node.kind == Kind::escalation_throw) {
   if (node.trigger_type == Trigger::signal) broadcast_signal(current,trace,node.trigger,effective);
   else broadcast_escalation(current,trace,node.trigger,scope,effective);
   if (!current.scopes.count(scope)) return; // An interrupting handler may cancel this scope.
   trace.push_back({"activity.end",node.id,activation});
   leave(current,trace,node,activation,scope,resetting);
   return;
  }
  if (external(node.kind)) {
   const auto iteration = (!node.loop_condition.empty() || node.multi_instance_cardinality) ? 1 : 0;
   arm(current,trace,index,activation,scope,effective,race,0,iteration);
   for (const auto boundary : node.boundaries) arm_boundary(current,trace,boundary,activation,effective);
   return;
  }
  if (node.kind == Kind::subprocess || node.kind == Kind::call) {
   current.work.emplace(activation,Pending{index,{},0,{},0,{},scope,false,(!node.loop_condition.empty() || node.multi_instance_cardinality) ? 1 : 0});
   current.scopes.emplace(activation,ActiveScope{index,scope,{},{}});
   for (const auto boundary : node.boundaries) arm_boundary(current,trace,boundary,activation,effective);
   enter(current,trace,model.scopes.at(index).initial,effective,activation);
   return;
  }
  if (node.error_end) {
   raise_error(current,trace,node.id,node.error_code,scope,activation,effective);
   return;
  }
  trace.push_back({"activity.end",node.id,activation});
  leave(current,trace,node,activation,scope,resetting);
  if (node.terminate) {
   trace.push_back({"scope.terminate",node.id,activation});
   withdraw_scope_contents(current,trace,scope);
   if (scope) finish_subprocess(current,trace,scope,effective,true);
   else current.terminated = true;
   return;
  }
  if (node.kind == Kind::complex) {
   trace.push_back({resetting ? "gateway.reset" : "gateway.activate",node.id,activation});
   if (resetting) marking.resetting.erase(phase);
   else marking.resetting.emplace(index,std::move(consumed));
  }
 }

 std::optional<std::pair<std::uint64_t,std::size_t>> next_enabled(const State& current) const {
  for (const auto& [id,scope] : current.scopes)
   for (auto node : model.scopes.at(scope.container).nodes)
    if (enabled(current,id,node)) return std::pair{id,node};
  return std::nullopt;
 }

 std::uint64_t completed_scope(const State& current) const {
  if (current.scopes.size() == 1) return 0;
  // A nested subprocess owner remains work in its containing scope until it finishes.
  std::set<std::uint64_t> occupied;
  for (const auto& entry : current.work) occupied.insert(entry.second.scope);
  for (const auto& [id,scope] : current.scopes)
   if (id && scope.marking.tokens.empty() && !occupied.count(id))
    return id;
  return 0;
 }

 void finish_subprocess(State& current, std::vector<TraceEvent>& trace, std::uint64_t id,
                       Instant effective, bool terminated = false) const {
  const auto owner = current.work.find(id);
  const auto node_index = owner->second.node;
  const auto& node = model.nodes[node_index];
  const auto scope = owner->second.scope;
  const auto loop_counter = owner->second.loop_counter;
  bool repeat_loop = false;
  std::uint64_t next_loop_counter = 0;
  const bool completion_met = !terminated &&
   node.multi_instance_cardinality &&
   multi_instance_complete(current,scope,node,loop_counter);
  if (!terminated && node.multi_instance_cardinality &&
      loop_counter < *node.multi_instance_cardinality && !completion_met) {
   next_loop_counter = loop_counter+1;
   repeat_loop = true;
  } else if (!terminated && !node.loop_condition.empty() &&
             (!node.loop_maximum || loop_counter < *node.loop_maximum)) {
   if (loop_counter == std::numeric_limits<std::uint64_t>::max() || loop_counter >= max_loop_iterations)
    throw std::invalid_argument("BPMN subprocess loop exceeded the execution profile iteration limit");
   next_loop_counter = loop_counter+1;
   repeat_loop = loop_condition(current,scope,node,node.loop_test_before ? next_loop_counter : loop_counter);
  }
  if (repeat_loop) {
   withdraw_boundaries(current,trace,id);
   current.work.erase(id);
   current.scopes.erase(id);
   trace.push_back({"activity.end",node.id,id});
   const auto next_activation = begin(current,trace,node);
   current.work.emplace(next_activation,Pending{node_index,{},0,{},0,{},scope,false,next_loop_counter});
   current.scopes.emplace(next_activation,ActiveScope{node_index,scope,{},{}});
   for (const auto boundary : node.boundaries) arm_boundary(current,trace,boundary,next_activation,effective);
   enter(current,trace,model.scopes.at(node_index).initial,effective,next_activation);
   return;
  }
  withdraw_boundaries(current,trace,id);
  current.work.erase(owner);
  current.scopes.erase(id);
  trace.push_back({"activity.end",node.id,id});
  leave(current,trace,node,id,scope);
 }

 ExecutionStep settle(State next, std::vector<TraceEvent> trace, Instant effective) {
  for (std::size_t operations = 0; operations < max_dispatches; ++operations) {
   auto live = next.work.size();
   std::size_t nested_values = 0;
   for (const auto& [id,scope] : next.scopes) {
    for (const auto& token : scope.marking.tokens) live += token.second;
    if (id) nested_values += scope.data.size();
   }
   if (live > max_live) throw std::invalid_argument("BPMN process exceeded its live token limit");
   if (nested_values > max_nested_values) throw std::invalid_argument("BPMN process exceeded its nested data limit");
   if (const auto available = next_enabled(next)) {
    enter(next,trace,available->second,effective,available->first);
    continue;
   }
   if (const auto complete = completed_scope(next)) {
    finish_subprocess(next,trace,complete,effective);
    continue;
   }
   auto result = snapshot(next,std::move(trace));
   state = std::move(next);
   return result;
  }
  throw std::invalid_argument("BPMN process did not settle within the immediate dispatch limit");
 }

 void resolve_event(State& next, std::vector<TraceEvent>& trace,
                    std::uint64_t activation, Instant effective) const {
  const auto work = next.work.find(activation);
  const auto index = work->second.node;
  const auto& node = model.nodes[index];
  const auto race = work->second.race;
  const auto owner = work->second.attached_to;
  const auto scope = work->second.scope;
  const bool timed = work->second.due.has_value();
  next.work.erase(work);
  trace.push_back({timed ? "activity.timeout" : "activity.catch",node.id,activation});
  if (node.kind == Kind::choreography_task)
   trace.push_back({"choreography.reply",node.reply,activation});
  if (owner) {
   if (node.interrupting) {
    const auto activity = next.work.find(owner);
    if (next.scopes.count(owner)) {
     withdraw_scope_contents(next,trace,owner);
     next.scopes.erase(owner);
    }
    discard(trace,owner,activity->second);
    next.work.erase(activity);
    withdraw_boundaries(next,trace,owner);
   } else if (timed) {
    next.work.at(owner).fired_boundary_timers.insert(index);
   }
  } else if (race) {
   for (auto other = next.work.begin(); other != next.work.end();) {
    if (other->second.race != race) {
     ++other;
     continue;
    }
    discard(trace,other->first,other->second);
    other = next.work.erase(other);
   }
   const auto gateway = next.races.find(race);
   const auto& id = model.nodes[gateway->second.node].id;
   trace.push_back({"activity.end",id,race});
   trace.push_back({"activity.leave",id,race});
   next.races.erase(gateway);
  } else if (!node.boundaries.empty()) withdraw_boundaries(next,trace,activation);
  trace.push_back({"activity.end",node.id,activation});
  leave(next,trace,node,activation,scope);
  if (owner && !node.interrupting && !timed) arm_boundary(next,trace,index,owner,effective);
 }

 void broadcast_signal(State& next, std::vector<TraceEvent>& trace,
                       const std::string& reference, Instant effective) const {
  std::vector<std::uint64_t> listeners;
  for (const auto& [activation,work] : next.work) {
   const auto& node = model.nodes[work.node];
   if (node.trigger_type == Trigger::signal && node.trigger == reference)
    listeners.push_back(activation);
  }
  for (const auto activation : listeners) {
   if (next.work.count(activation)) resolve_event(next,trace,activation,effective);
  }
 }

 void broadcast_escalation(State& next, std::vector<TraceEvent>& trace,
                           const std::string& reference, std::uint64_t scope,
                           Instant effective) const {
  std::vector<std::uint64_t> listeners;
  for (const auto& [activation,work] : next.work) {
   const auto& node = model.nodes[work.node];
   if (node.kind == Kind::boundary && node.trigger_type == Trigger::escalation &&
       node.trigger == reference && work.attached_to && work.scope == scope &&
       next.work.count(work.attached_to)) listeners.push_back(activation);
  }
  if (listeners.size() > 1)
   throw std::invalid_argument("Escalation Throw Event matches more than one active local boundary");
  if (!listeners.empty()) resolve_event(next,trace,listeners.front(),effective);
 }

 void raise_error(State& next, std::vector<TraceEvent>& trace, const std::string& node_id,
                  const std::string& code, std::uint64_t scope, std::uint64_t activation,
                  Instant effective) const {
  trace.push_back({"activity.throw",node_id,activation});
  trace.push_back({"activity.leave",node_id,activation});
  trace.push_back({"process.error",code,activation});
  auto cursor=scope;
  for (std::size_t depth=0; depth<=max_scope_depth; ++depth) {
   std::vector<std::uint64_t> matches;
   if (cursor) {
    const auto active_scope=next.scopes.find(cursor);
    if (active_scope==next.scopes.end()) break;
    for (const auto& [id,work] : next.work) {
     const auto& boundary=model.nodes[work.node];
     if (boundary.kind==Kind::boundary && boundary.trigger_type==Trigger::error &&
         boundary.trigger==code && work.attached_to==cursor &&
         work.scope==active_scope->second.parent && next.work.count(cursor))
      matches.push_back(id);
    }
   }
   if (matches.size()>1)
    throw std::invalid_argument("BPMN Error matches more than one active local boundary");
   if (!matches.empty()) {
    resolve_event(next,trace,matches.front(),effective);
    return;
   }
   if (!cursor) break;
   cursor=next.scopes.at(cursor).parent;
  }
  withdraw_scope_contents(next,trace,0);
  next.completed_activities.clear();
  next.compensation_runs.clear();
  next.compensation_work.clear();
  next.failed=true;
  next.error_code=code;
 }

 ExecutionStep resolve_event(std::uint64_t activation, Instant effective) {
  auto next = state;
  std::vector<TraceEvent> trace;
  resolve_event(next,trace,activation,effective);
  return settle(std::move(next),std::move(trace),effective);
 }
};

Execution::Execution(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Execution::Execution(const Program& program) : Execution(std::make_unique<Impl>(program.data_)) {}
Execution::Execution(Execution&&) noexcept = default;
Execution& Execution::operator=(Execution&&) noexcept = default;
Execution::~Execution() = default;

Execution Execution::load(const std::filesystem::path& entry, std::string version) {
 return Execution(Program::load(entry,std::move(version)));
}

Execution Execution::restore(const Program& program, const Checkpoint& checkpoint) {
 Execution resumed(program);
 resumed.impl_->restore(checkpoint);
 return resumed;
}

const std::string& Execution::process() const { return impl_->model.id; }
const std::string& Execution::version() const { return impl_->model.version; }
Checkpoint Execution::checkpoint() const { return impl_->checkpoint(); }
ExecutionStep Execution::snapshot() const { return impl_->snapshot(impl_->state); }

ExecutionStep Execution::start_from_event_gateway(const std::string& gateway, const Values& input,
                                                           Instant effective) {
 if (impl_->state.started) throw std::logic_error("BPMN process has already started");
 const auto source = impl_->model.node_ids.find(gateway);
 if (source == impl_->model.node_ids.end())
  throw std::invalid_argument("unknown Event-Based Gateway start source " + gateway);
 const auto& node = impl_->model.nodes[source->second];
 if (node.kind != Kind::event_based || !node.event_gateway_instantiate ||
     node.container != process_scope || !node.incoming.empty())
  throw std::invalid_argument("selected element is not an instantiated process-level Event-Based Gateway");
 if (input.size() > max_nodes) throw std::invalid_argument("too many initial BPMN variables");
 auto next = impl_->state;
 auto& data = next.scopes.at(0).data;
 for (const auto& [key,value] : input) {
  if (!identifier(key)) throw std::invalid_argument("invalid BPMN variable name");
  check_value(value);
  const auto reference = impl_->model.data_refs.find(key);
  if (reference != impl_->model.data_refs.end() && !matches_type(value,reference->second.type))
   throw std::invalid_argument("initial BPMN value violates its declared ItemDefinition " + key);
  if (reference != impl_->model.data_refs.end() && reference->second.container != process_scope)
   throw std::invalid_argument("initial BPMN variables cannot address a nested data object or reference");
  const auto& canonical = reference == impl_->model.data_refs.end() ? key : reference->second.object;
  if (!data.emplace(canonical,value).second)
   throw std::invalid_argument("BPMN variable supplied twice: " + canonical);
 }
 std::vector<TraceEvent> trace;
 next.started = true;
 impl_->enter(next,trace,source->second,effective,0);
 return impl_->settle(std::move(next),std::move(trace),effective);
}

ExecutionStep Execution::start(const Values& input, Instant effective) {
 if (impl_->state.started) throw std::logic_error("BPMN process has already started");
 const auto& root_scope = impl_->model.scopes.at(process_scope);
 if (impl_->model.nodes.at(root_scope.initial).kind != Kind::start)
  throw std::invalid_argument("BPMN process has no ordinary None Start Event; select an instantiated Event-Based Gateway start source");
 if (input.size() > max_nodes) throw std::invalid_argument("too many initial BPMN variables");
 auto next = impl_->state;
 auto& data = next.scopes.at(0).data;
 for (const auto& [key,value] : input) {
  if (!identifier(key)) throw std::invalid_argument("invalid BPMN variable name");
  check_value(value);
  const auto reference = impl_->model.data_refs.find(key);
  if (reference != impl_->model.data_refs.end() && !matches_type(value,reference->second.type))
   throw std::invalid_argument("initial BPMN value violates its declared ItemDefinition " + key);
  if (reference != impl_->model.data_refs.end() && reference->second.container != process_scope)
   throw std::invalid_argument("initial BPMN variables cannot address a nested data object or reference");
  const auto& canonical = reference == impl_->model.data_refs.end() ? key : reference->second.object;
  if (!data.emplace(canonical,value).second)
   throw std::invalid_argument("BPMN variable supplied twice: " + canonical);
 }
 std::vector<TraceEvent> trace;
 next.started = true;
 impl_->enter(next,trace,impl_->model.scopes.at(process_scope).initial,effective,0);
 return impl_->settle(std::move(next),std::move(trace),effective);
}

ExecutionStep Execution::complete(std::uint64_t activation, const Values& output, Instant effective) {
 auto next = impl_->state;
 const auto work = next.work.find(activation);
 if (work == next.work.end()) throw std::invalid_argument("unknown or completed BPMN activation");
 const auto node_index = work->second.node;
 const auto& node = impl_->model.nodes[node_index];
 if (const auto compensation=next.compensation_work.find(activation); compensation!=next.compensation_work.end()) {
  if (!output.empty()) throw std::invalid_argument("compensation handlers in this profile have no output ports");
  const auto run=compensation->second;
  next.compensation_runs.at(run).active.reset();
  next.compensation_work.erase(compensation);
  next.work.erase(activation);
  std::vector<TraceEvent> trace{{"activity.end",node.id,activation},
                                {"compensation.handler.complete",node.id,activation}};
  impl_->start_compensation(next,trace,run);
  return impl_->settle(std::move(next),std::move(trace),effective);
 }
 if (!external(node.kind)) throw std::invalid_argument("BPMN subprocess completes through its internal flow");
 if (work->second.due) throw std::invalid_argument("timer activation requires fire");
 if (!node.trigger.empty()) throw std::invalid_argument("use the expected trigger for " + node.id);
 if (output.size() != node.output_map.size())
  throw std::invalid_argument("completion must supply all mapped outputs for " + node.id);
 const auto scope = work->second.scope;
 for (const auto& [port,key] : node.output_map) {
  const auto value = output.find(port);
  if (value == output.end()) throw std::invalid_argument("missing task output " + node.id + "/" + port);
  check_value(value->second);
  const auto port_type=node.output_types.find(port);
  if (port_type!=node.output_types.end() && !matches_type(value->second,port_type->second))
   throw std::invalid_argument("task output violates its declared ItemDefinition " + node.id + "/" + port);
  const auto& reference=impl_->model.data_refs.at(key);
  if (!matches_type(value->second,reference.type))
   throw std::invalid_argument("task output violates its data object's declared ItemDefinition " + node.id + "/" + port);
  const auto owner = enclosing_scope(next,scope,reference.container).value();
  next.scopes.at(owner).data[key] = value->second;
 }
 std::vector<TraceEvent> trace;
 const auto loop_counter = work->second.loop_counter;
 bool repeat_loop = false;
 std::uint64_t next_loop_counter = 0;
 const bool completion_met = node.multi_instance_cardinality &&
  impl_->multi_instance_complete(next,scope,node,loop_counter);
 if (node.multi_instance_cardinality && loop_counter < *node.multi_instance_cardinality &&
     !completion_met) {
  if (loop_counter == std::numeric_limits<std::uint64_t>::max())
   throw std::invalid_argument("BPMN sequential multi-instance counter overflowed");
  next_loop_counter = loop_counter+1;
  repeat_loop = true;
 } else if (loop_counter && !node.multi_instance_cardinality) {
  if (!node.loop_maximum || loop_counter < *node.loop_maximum) {
   if (loop_counter == std::numeric_limits<std::uint64_t>::max() || loop_counter >= max_loop_iterations)
    throw std::invalid_argument("BPMN standard loop exceeded the execution profile iteration limit");
   next_loop_counter = loop_counter+1;
   repeat_loop = impl_->loop_condition(next,scope,node,node.loop_test_before ? next_loop_counter : loop_counter);
  }
 }
 if (repeat_loop) {
  if (!node.boundaries.empty()) impl_->withdraw_boundaries(next,trace,activation);
  next.work.erase(work);
  trace.push_back({"activity.end",node.id,activation});
  const auto next_activation = impl_->begin(next,trace,node);
  impl_->arm(next,trace,node_index,next_activation,scope,effective,0,0,next_loop_counter);
  for (const auto boundary : node.boundaries)
   impl_->arm_boundary(next,trace,boundary,next_activation,effective);
  return impl_->settle(std::move(next),std::move(trace),effective);
 }
 if (!node.boundaries.empty()) impl_->withdraw_boundaries(next,trace,activation);
 next.work.erase(work);
 if (node.compensation_target && !node.compensation_handler) {
  if (next.completed_activities.size()>=max_live)
   throw std::invalid_argument("BPMN compensation completion stack exceeded its limit");
  if (next.next_completion_order == std::numeric_limits<std::uint64_t>::max())
   throw std::overflow_error("BPMN compensation completion order exhausted");
  next.completed_activities.push_back({node_index,*node.compensation_target,scope,next.next_completion_order++});
 }
 trace.push_back({"activity.end",node.id,activation});
 impl_->leave(next,trace,node,activation,scope);
 return impl_->settle(std::move(next),std::move(trace),effective);
}

ExecutionStep Execution::trigger(std::uint64_t activation, const std::string& reference, Instant effective) {
 const auto work = pending_trigger(impl_->state.work,activation,reference,[&](const Pending& active) {
  const auto& node = impl_->model.nodes[active.node];
  return PendingTrigger{node.id,expected_message(node.trigger,node.reply,active.awaiting_reply)};
 });
 const auto& node = impl_->model.nodes[work->second.node];
 if (node.trigger_type == Trigger::escalation || node.trigger_type == Trigger::error)
  throw std::invalid_argument("Escalation and Error Boundary Events are raised only by their BPMN events");
 if (impl_->model.message_keys.count(reference))
  throw std::invalid_argument("use a correlated message delivery for " + node.id);
 if (node.kind == Kind::choreography_task && !work->second.awaiting_reply) {
  auto next = impl_->state;
  next.work.at(activation).awaiting_reply = true;
  return impl_->settle(std::move(next),{{"choreography.request",reference,activation},
                                       {"activity.wait",node.id,activation}},effective);
 }
 return impl_->resolve_event(activation,effective);
}

ExecutionStep Execution::deliver(const std::string& message, const Values& payload, Instant effective) {
 const auto key = impl_->model.message_keys.find(message);
 if (key == impl_->model.message_keys.end() || payload.size() > max_nodes)
  throw std::invalid_argument("no correlation key for this BPMN message");
 for (const auto& binding : key->second) {
  const auto incoming = payload.find(binding.payload_variable);
  const auto* expected = data_value(impl_->model,impl_->state,0,binding.context_variable);
  if (incoming == payload.end() || !expected)
   throw std::invalid_argument("BPMN message correlation key is incomplete");
  check_value(incoming->second);
  if (!matches_type(incoming->second,binding.type) || incoming->second != *expected)
   throw std::invalid_argument("BPMN message correlation key does not match");
 }
 std::uint64_t activation = 0;
 for (const auto& [id,work] : impl_->state.work) {
  const auto& node=impl_->model.nodes[work.node];
  if (node.trigger_type!=Trigger::message || node.trigger!=message) continue;
  if (activation) throw std::invalid_argument("BPMN message delivery matches more than one activation");
  activation = id;
 }
 if (!activation) throw std::invalid_argument("no BPMN activation for this message");
 return impl_->resolve_event(activation,effective);
}

ExecutionStep Execution::fire_timer(std::uint64_t activation, Instant effective, Instant observed) {
 const auto work = impl_->state.work.find(activation);
 if (work == impl_->state.work.end() || !work->second.due)
  throw std::invalid_argument("unknown or withdrawn BPMN timer");
 if (effective < *work->second.due || observed < *work->second.due)
  throw std::invalid_argument("BPMN timer is not due");
 return impl_->resolve_event(activation,effective);
}

}
