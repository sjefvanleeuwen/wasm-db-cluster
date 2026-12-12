#include "bpmn_document.hpp"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <tuple>
#include <libxml/uri.h>

namespace raftdb::workflow::xml {
namespace {
namespace fs = std::filesystem;
constexpr const char* model_namespace = "http://www.omg.org/spec/BPMN/20100524/MODEL";
constexpr const char* diagram_namespace = "http://www.omg.org/spec/BPMN/20100524/DI";
constexpr const char* drawing_namespace = "http://www.omg.org/spec/DD/20100524/DI";
constexpr const char* geometry_namespace = "http://www.omg.org/spec/DD/20100524/DC";

bool in_namespace(xmlNode* node, const char* uri) {
 return node && node->type == XML_ELEMENT_NODE && node->ns && xmlStrEqual(node->ns->href, BAD_CAST uri);
}

bool semantic(xmlNode* node, const char* name) {
 return in_namespace(node, model_namespace) && is(node, name);
}

bool process_activity(xmlNode* node) {
 static const std::set<std::string> types={"task","userTask","serviceTask","sendTask","receiveTask","manualTask",
                                         "scriptTask","businessRuleTask","callActivity","subProcess","adHocSubProcess","transaction"};
 return in_namespace(node,model_namespace) && types.count(reinterpret_cast<const char*>(node->name));
}

bool model_element(xmlNode* node) {
 return in_namespace(node, model_namespace) || in_namespace(node, diagram_namespace) ||
        in_namespace(node, drawing_namespace) || in_namespace(node, geometry_namespace);
}

struct FreeXmlString { void operator()(xmlChar* value) const { xmlFree(value); } };
using XmlString = std::unique_ptr<xmlChar,FreeXmlString>;

std::string property(xmlNode* node, const char* name) {
 XmlString value(xmlGetNoNsProp(node, BAD_CAST name));
 return value ? reinterpret_cast<const char*>(value.get()) : "";
}

BpmnElement address(const std::string& file, xmlNode* node) {
 return {file, property(node,"id"), reinterpret_cast<const char*>(node->name)};
}

std::string trim_space(const std::string& value) {
 const auto first=value.find_first_not_of(" \t\r\n");
 return first==std::string::npos ? "" : value.substr(first,value.find_last_not_of(" \t\r\n")-first+1);
}

bool is_for_compensation(xmlNode* node) {
 if (!process_activity(node)) return false;
 const auto value=trim_space(property(node,"isForCompensation"));
 return value=="true" || value=="1";
}

std::optional<int> nonnegative_integer(const std::string& source) {
 auto value=trim_space(source);
 const char* first=value.data();
 const char* last=first+value.size();
 if (first!=last && *first=='+') {
  ++first;
  if (first==last || *first<'0' || *first>'9') return {};
 }
 int parsed=0;
 const auto result=std::from_chars(first,last,parsed);
 if (result.ec!=std::errc{} || result.ptr!=last || parsed<0) return {};
 return parsed;
}

template<class Fn>
void visit_model(xmlNode* node, const Fn& fn) {
 if (!model_element(node)) return;
 fn(node);
 // Extension trees are opaque, including any embedded model-like elements.
 if (semantic(node,"extensionElements")) return;
 for (auto* child=node->children; child; child=child->next) visit_model(child,fn);
}

enum class ReferenceKind { none, local_id, qualified };

ReferenceKind attribute_reference(xmlNode* node, const std::string& field) {
 if (in_namespace(node,diagram_namespace) &&
     (field=="bpmnElement" || field=="choreographyActivityShape" || field=="sourceElement" || field=="targetElement"))
  return ReferenceKind::qualified;
 if (!in_namespace(node,model_namespace)) return ReferenceKind::none;
 if (field=="sourceRef" || field=="targetRef") {
  if (is(node,"sequenceFlow")) return ReferenceKind::local_id;
  if (is(node,"messageFlow") || is(node,"conversationLink") || is(node,"association"))
   return ReferenceKind::qualified;
 }
 if (field=="default" || field=="inputDataRef" || field=="outputDataRef")
  return ReferenceKind::local_id;
 static const std::set<std::string> bpmn_qnames={
  "attachedToRef","calledChoreographyRef","calledElement","conversationRef","correlationKeyRef","correlationPropertyRef","errorRef",
  "escalationRef","innerMessageFlowRef","innerParticipantRef","itemRef","itemSubjectRef",
  "initiatingParticipantRef","messageRef","operationRef","outerMessageFlowRef","outerParticipantRef",
  "participantRef","partitionElementRef","processRef","signalRef"
 };
 return bpmn_qnames.count(field) ? ReferenceKind::qualified : ReferenceKind::none;
}

ReferenceKind text_reference(xmlNode* node) {
 if (!in_namespace(node,model_namespace)) return ReferenceKind::none;
 if ((is(node,"source") || is(node,"target")) && semantic(node->parent,"linkEventDefinition")) return ReferenceKind::qualified;
 if (is(node,"flowNodeRef") || is(node,"sourceRef") || is(node,"targetRef"))
  return ReferenceKind::local_id;
 if (is(node,"incoming") || is(node,"outgoing") || is(node,"choreographyRef") || is(node,"eventDefinitionRef") ||
     is(node,"correlationPropertyRef") || is(node,"interfaceRef") || is(node,"messageFlowRef") || is(node,"operationRef") ||
     is(node,"participantRef") || is(node,"innerParticipantRef") || is(node,"outerParticipantRef"))
  return ReferenceKind::qualified;
 return ReferenceKind::none;
}

std::string read_xml(const fs::path& path) {
 std::ifstream input(path,std::ios::binary);
 if (!input) throw std::invalid_argument("Cannot open BPMN document");
 std::string source;
 char byte;
 while (input.get(byte)) {
  if (source.size()>=1024*1024) throw std::invalid_argument("XML size");
  source+=byte;
 }
 if (!input.eof()) throw std::runtime_error("Cannot read BPMN document");
 return source;
}

bool inside(const fs::path& relative) {
 return !relative.empty() && !relative.has_root_path() &&
        *relative.begin()!=".." && relative.filename()!=".";
}

std::string import_path(const std::string& file, const std::string& location) {
 const std::unique_ptr<xmlURI, decltype(&xmlFreeURI)> uri(xmlParseURI(location.c_str()),xmlFreeURI);
 if (!uri || uri->scheme || uri->authority || uri->server || uri->query ||
     uri->fragment || !uri->path || !*uri->path)
  throw std::invalid_argument("Use a relative local BPMN import location");
 const fs::path imported=fs::u8path(uri->path);
 if (imported.has_root_path()) throw std::invalid_argument("Use a relative local BPMN import location");
 const auto path=(fs::u8path(file).parent_path()/imported).lexically_normal();
 if (!inside(path)) throw std::invalid_argument("BPMN import is outside the entry directory");
 return path.generic_u8string();
}

void set_property(xmlNode* node, const std::string& key, const std::string& value) {
 if (value.find('\0')!=std::string::npos || !xmlCheckUTF8(BAD_CAST value.c_str()) ||
     std::any_of(value.begin(),value.end(),[](unsigned char c){ return c<32 && c!=9 && c!=10 && c!=13; }))
  throw std::invalid_argument("Invalid XML attribute value");
 if (!xmlSetProp(node,BAD_CAST key.c_str(),BAD_CAST value.c_str())) throw std::bad_alloc();
}

bool required_extension(xmlNode* node) {
 const auto required=trim_space(property(node,"mustUnderstand"));
 return semantic(node,"extension") && !required.empty() && required!="false" && required!="0";
}

bool supported_node(xmlNode* node) {
 return semantic(node,"startEvent") || semantic(node,"endEvent") || semantic(node,"task") ||
        semantic(node,"userTask") || semantic(node,"serviceTask") || semantic(node,"exclusiveGateway");
}

bool global_task(xmlNode* node) {
 static const std::set<std::string> types={
  "globalTask","globalUserTask","globalManualTask","globalBusinessRuleTask","globalScriptTask"
 };
 return node && in_namespace(node,model_namespace) &&
        types.count(reinterpret_cast<const char*>(node->name))!=0;
}

bool metadata(xmlNode* node) {
 return semantic(node,"documentation") || semantic(node,"extensionElements");
}
}

BpmnBundle::BpmnBundle(std::string entry, std::string version)
 : entry_(std::move(entry)),version_(std::move(version)) {
 identifier(version_);
}

BpmnBundle BpmnBundle::read(const fs::path& entry, std::string version) {
 const auto path=fs::absolute(entry).lexically_normal();
 BpmnBundle result(path.filename().generic_u8string(),std::move(version));
 result.load_file(fs::canonical(path.parent_path()),result.entry_);
 return result;
}

BpmnBundle BpmnBundle::from_source(const std::string& source, std::string version) {
 BpmnBundle result("program.bpmn",std::move(version));
 result.add_document(result.entry_,source);
 return result;
}

BpmnBundle BpmnBundle::from_documents(const std::string& entry, std::string version,
                                      const std::map<std::string,std::string>& documents) {
 if (documents.empty() || documents.size()>64 || !documents.count(entry))
  throw std::invalid_argument("Invalid BPMN source bundle");
 BpmnBundle result(entry,std::move(version));
 for (const auto& source:documents) {
  const auto path=fs::u8path(source.first).lexically_normal();
  if (!inside(path) || path.generic_u8string()!=source.first)
   throw std::invalid_argument("Invalid BPMN source path");
  result.add_document(source.first,source.second);
 }
 for (auto& entry_file:result.files_) {
  const auto& file=entry_file.first;
  auto& current=entry_file.second;
  auto* root=xmlDocGetRootElement(current.document.get());
  for (auto* node=root->children; node; node=node->next) {
   if (!semantic(node,"import")) continue;
   const auto location=property(node,"location"), ns=property(node,"namespace");
   if (property(node,"importType")!=model_namespace) {
    result.import_diagnostics_.push_back({address(file,node),"unsupported-import-type",
                                          "Only local BPMN model imports can be resolved"});
    continue;
   }
   try {
    const auto imported=import_path(file,location);
    const auto found=result.files_.find(imported);
    if (found==result.files_.end()) throw std::invalid_argument("Imported document is not in the source bundle");
    if (ns.empty() || found->second.target_namespace!=ns)
     throw std::invalid_argument("Declared import namespace does not match definitions targetNamespace");
    if (std::find(current.imports.begin(),current.imports.end(),imported)==current.imports.end())
     current.imports.push_back(imported);
   } catch (const std::exception& e) {
    result.import_diagnostics_.push_back({address(file,node),"unresolved-import",location+": "+e.what()});
   }
  }
 }
 return result;
}

BpmnBundle::File& BpmnBundle::add_document(const std::string& file, std::string xml) {
 if (files_.size()>=64) throw std::invalid_argument("BPMN bundle exceeds 64 documents");
 auto document=parse(xml);
 auto* root=xmlDocGetRootElement(document.get());
 if (!semantic(root,"definitions")) throw std::invalid_argument("Expected BPMN definitions in "+file);
 File source{std::move(document),property(root,"targetNamespace"),{},{},{},std::move(xml)};
 visit_model(root,[&](xmlNode* node) {
  const auto id=property(node,"id");
  if (!id.empty() && !source.ids.emplace(id,node).second) source.duplicate_ids.insert(id);
 });
 return files_.emplace(file,std::move(source)).first->second;
}

void BpmnBundle::load_file(const fs::path& directory, const std::string& file) {
 if (files_.count(file)) return;
 const auto path=fs::canonical(directory/fs::u8path(file));
 if (!inside(path.lexically_relative(directory))) throw std::invalid_argument("BPMN import is outside the entry directory");
 auto& current=add_document(file,read_xml(path));
 auto* root=xmlDocGetRootElement(current.document.get());
 for (auto* node=root->children; node; node=node->next) {
  if (!semantic(node,"import")) continue;
  const auto location=property(node,"location"), ns=property(node,"namespace");
  if (property(node,"importType")!=model_namespace) {
   import_diagnostics_.push_back({address(file,node),"unsupported-import-type","Only local BPMN model imports can be resolved"});
   continue;
  }
  try {
   const auto imported=import_path(file,location);
   load_file(directory,imported);
   if (ns.empty() || files_.at(imported).target_namespace!=ns)
    throw std::invalid_argument("Declared import namespace does not match definitions targetNamespace");
   if (std::find(current.imports.begin(),current.imports.end(),imported)==current.imports.end())
    current.imports.push_back(imported);
  } catch (const std::exception& e) {
   import_diagnostics_.push_back({address(file,node),"unresolved-import",location+": "+e.what()});
  }
 }
}

xmlNode* BpmnBundle::element(const std::string& file, const std::string& id) const {
 const auto& source=files_.at(file);
 const auto at=source.ids.find(id);
 if (at==source.ids.end() || source.duplicate_ids.count(id))
  throw std::invalid_argument("BPMN element is missing or ambiguous: "+file+"#"+id);
 return at->second;
}

std::optional<BpmnElement> BpmnBundle::resolve(const std::string& file, xmlNode* scope,
                                               const std::string& value, bool qualified) const {
 auto id=trim_space(value);
 const auto& source=files_.at(file);
 auto ns=source.target_namespace;
 if (qualified) {
  if (xmlValidateQName(BAD_CAST id.c_str(),0)!=0) return {};
  const auto colon=id.find(':');
  if (colon!=std::string::npos) {
   const auto prefix=id.substr(0,colon);
   const auto* binding=xmlSearchNs(scope->doc,scope,BAD_CAST prefix.c_str());
   if (!binding || !binding->href) return {};
   ns=reinterpret_cast<const char*>(binding->href);
   id.erase(0,colon+1);
  }
 }
 std::optional<BpmnElement> target;
 for (const auto& candidate:files_) {
  const bool local=candidate.first==file;
  if ((!local && (!qualified || std::find(source.imports.begin(),source.imports.end(),candidate.first)==source.imports.end())) ||
      (qualified && candidate.second.target_namespace!=ns)) continue;
  const auto found=candidate.second.ids.find(id);
  if (found==candidate.second.ids.end()) continue;
  if (target || candidate.second.duplicate_ids.count(id)) return {};
  target=address(candidate.first,found->second);
 }
 return target;
}

void BpmnBundle::set_name(const std::string& file, const std::string& id, const std::string& name) {
 auto* node=element(file,id);
 if (!in_namespace(node,model_namespace)) throw std::invalid_argument("Select a BPMN semantic element to name");
 set_property(node,"name",name);
}

void BpmnBundle::set_reference(const std::string& file, const std::string& id,
                               const std::string& field, const std::string& value) {
 auto* node=element(file,id);
 if (attribute_reference(node,field)==ReferenceKind::none)
  throw std::invalid_argument("Unsupported editable BPMN reference: "+field);
 if (semantic(node,"participantAssociation") && (field=="innerParticipantRef" || field=="outerParticipantRef")) {
  for (auto* ref=node->children; ref; ref=ref->next) {
   if (!semantic(ref,field.c_str())) continue;
   xmlNodeSetContent(ref,BAD_CAST value.c_str());
   return;
  }
 }
 set_property(node,field,value);
}

BpmnInspection BpmnBundle::inspect() const {
 BpmnInspection result{{},import_diagnostics_};
 for (const auto& entry:files_) {
  const auto& file=entry.first;
  const auto& source=entry.second;
  for (const auto& id:source.duplicate_ids)
   result.diagnostics.push_back({address(file,source.ids.at(id)),"duplicate-id","ID occurs multiple times in this document"});
  std::map<xmlNode*,std::map<xmlNode*,std::vector<xmlNode*>>> sequence_predecessors_by_scope;
  struct ChoreographyVisibility {
   std::set<xmlNode*> participants;
   bool unresolved_call=false;
  };
  std::map<xmlNode*,ChoreographyVisibility> choreography_inherited_visibility;
  visit_model(xmlDocGetRootElement(source.document.get()),[&](xmlNode* scope) {
   if (!semantic(scope,"choreography") && !semantic(scope,"subChoreography")) return;
   auto& predecessors=sequence_predecessors_by_scope[scope];
   for (auto* flow=scope->children; flow; flow=flow->next) {
    if (!semantic(flow,"sequenceFlow")) continue;
    const auto source_ref=resolve(file,flow,property(flow,"sourceRef"),true);
    const auto target_ref=resolve(file,flow,property(flow,"targetRef"),true);
    if (!source_ref || !target_ref || source_ref->file!=file || target_ref->file!=file) continue;
    auto* source_node=element(source_ref->file,source_ref->id);
    auto* target_node=element(target_ref->file,target_ref->id);
    if (source_node && target_node) predecessors[target_node].push_back(source_node);
   }
  });
  visit_model(xmlDocGetRootElement(source.document.get()),[&](xmlNode* node) {
   const auto id=property(node,"id");
   if (!id.empty() && xmlValidateNCName(BAD_CAST id.c_str(),0)!=0)
    result.diagnostics.push_back({address(file,node),"invalid-xml-id","The ID is not a valid XML name"});
   auto record=[&](xmlNode* owner, const std::string& field, const std::string& value, ReferenceKind kind) {
    auto location=address(file,owner);
    auto target=resolve(file,node,value,kind==ReferenceKind::qualified);
    if (!target) {
     result.diagnostics.push_back({location,"unresolved-reference",field+" does not resolve uniquely: "+value});
    } else if (field=="incoming" || field=="outgoing") {
     auto* flow=element(target->file,target->id);
     if (target->file!=file || !semantic(flow,"sequenceFlow") ||
         trim_space(property(flow,field=="incoming"?"targetRef":"sourceRef"))!=location.id)
      result.diagnostics.push_back({location,"inconsistent-flow-reference",field+" does not match the endpoint of "+value});
    } else if (field=="default" && semantic(owner,"complexGateway") &&
               (semantic(owner->parent,"choreography") || semantic(owner->parent,"subChoreography"))) {
     auto* flow=element(target->file,target->id);
     if (!semantic(flow,"sequenceFlow") || flow->parent!=owner->parent ||
         trim_space(property(flow,"sourceRef"))!=location.id)
      result.diagnostics.push_back({location,"invalid-choreography-complex-default",
                                    "The default sequence flow must leave the complex choreography gateway"});
    }
    result.references.push_back({std::move(location),field,value,std::move(target)});
   };
   for (auto* attr=node->properties; attr; attr=attr->next) {
    if (attr->ns) continue;
    const std::string key=reinterpret_cast<const char*>(attr->name);
    const auto kind=attribute_reference(node,key);
    if (kind!=ReferenceKind::none) record(node,key,property(node,key.c_str()),kind);
   }
   const auto kind=text_reference(node);
   if (kind!=ReferenceKind::none && node->parent && node->parent->type==XML_ELEMENT_NODE)
    record(node->parent,reinterpret_cast<const char*>(node->name),trim_space(content(node)),kind);
   auto target_of=[&](xmlNode* scope,const std::string& value)->xmlNode* {
    const auto target=resolve(file,scope,value,true);
    return target ? element(target->file,target->id) : nullptr;
   };
   auto issue=[&](const char* code,const char* reason) {
    result.diagnostics.push_back({address(file,node),code,reason});
   };
   auto mapped_target=[&](xmlNode* association,const char* key) {
    for (auto* child=association->children; child; child=child->next)
     if (semantic(child,key)) return target_of(child,trim_space(content(child)));
    return target_of(association,property(association,key));
   };
   const auto choreography_activity=[](xmlNode* candidate) {
    return semantic(candidate,"choreographyTask") || semantic(candidate,"subChoreography") || semantic(candidate,"callChoreography");
   };
   auto event_definition=[&](xmlNode* event,const char* type)->xmlNode* {
    for (auto* definition=event->children; definition; definition=definition->next) {
     auto* candidate=semantic(definition,"eventDefinitionRef") ? target_of(definition,trim_space(content(definition))) : definition;
     if (semantic(candidate,type)) return candidate;
    }
    return nullptr;
   };
   auto process_cancel=[&](xmlNode* event) {
    return (semantic(event,"boundaryEvent") || semantic(event,"endEvent") || semantic(event,"startEvent") ||
            semantic(event,"intermediateCatchEvent") || semantic(event,"intermediateThrowEvent")) &&
           !semantic(event->parent,"choreography") && !semantic(event->parent,"subChoreography") &&
           event_definition(event,"cancelEventDefinition");
   };
   auto process_compensation_boundary=[&](xmlNode* event) {
    return semantic(event,"boundaryEvent") && !semantic(event->parent,"choreography") &&
           !semantic(event->parent,"subChoreography") && event_definition(event,"compensateEventDefinition");
   };
   if (process_compensation_boundary(node)) {
    auto* host=target_of(node,property(node,"attachedToRef"));
    if (!process_activity(host) || host->parent!=node->parent)
     issue("invalid-process-compensation-attachment","Attach the Compensation Boundary event to an activity in its own flow scope");
   }
   if (semantic(node,"association")) {
    auto* from=target_of(node,property(node,"sourceRef"));
    auto* to=target_of(node,property(node,"targetRef"));
    if (process_compensation_boundary(to) && process_activity(from))
     issue("invalid-process-compensation-association","The compensation association starts at the boundary event");
    else if (process_compensation_boundary(from) && process_activity(to)) {
     const auto triggered=trim_space(property(to,"triggeredByEvent"));
     if (!is_for_compensation(to) || from->parent!=node->parent || to->parent!=node->parent ||
         triggered=="true" || triggered=="1")
      issue("invalid-process-compensation-association","Choose a marked compensation activity in the same process or subprocess");
    }
   }
   if (process_cancel(node)) {
    if (semantic(node,"boundaryEvent")) {
     auto* host=target_of(node,property(node,"attachedToRef"));
     if (!semantic(host,"transaction") || host->parent!=node->parent)
      issue("invalid-transaction-cancel-attachment","Attach the Cancel Boundary event to a transaction in its containing flow scope");
     const auto interrupts=trim_space(property(node,"cancelActivity"));
     if (!interrupts.empty() && interrupts!="true" && interrupts!="1")
      issue("invalid-transaction-cancel-mode","A Cancel Boundary event always interrupts the transaction");
    } else if (!semantic(node,"endEvent") || !semantic(node->parent,"transaction")) {
     issue("invalid-transaction-cancel-placement","Place a Cancel End event directly inside a transaction");
    }
   }
   if (semantic(node,"sequenceFlow")) {
    auto* from=target_of(node,property(node,"sourceRef"));
    auto* to=target_of(node,property(node,"targetRef"));
    if (is_for_compensation(from) || is_for_compensation(to) ||
        process_compensation_boundary(from) || process_compensation_boundary(to))
     issue("invalid-process-compensation-flow","Compensation activities and their boundary catches stay outside normal sequence flow");
    if ((process_cancel(from) && (semantic(from,"endEvent") || from->parent!=node->parent ||
                                  (to && to->parent!=node->parent))) ||
        (process_cancel(to) && (semantic(to,"boundaryEvent") || to->parent!=node->parent ||
                                (from && from->parent!=node->parent))))
     issue("invalid-transaction-cancel-flow","Cancel End events receive flow inside the transaction and Cancel Boundary events lead out in the enclosing scope");
   }
   auto activity_participants=[&](xmlNode* activity) {
    std::set<xmlNode*> participants;
    for (auto* ref=activity->children; ref; ref=ref->next)
     if (semantic(ref,"participantRef")) participants.insert(target_of(ref,trim_space(content(ref))));
    participants.erase(nullptr);
    return participants;
   };
   auto activity_message_participants=[&](xmlNode* activity) {
    std::set<xmlNode*> participants;
    std::function<void(xmlNode*)> collect=[&](xmlNode* parent) {
     for (auto* child=parent ? parent->children : nullptr; child; child=child->next) {
      if (semantic(child,"messageFlowRef")) {
       auto* flow=target_of(child,trim_space(content(child)));
       if (!semantic(flow,"messageFlow")) continue;
       auto* sender=target_of(flow,property(flow,"sourceRef"));
       auto* receiver=target_of(flow,property(flow,"targetRef"));
       if (semantic(sender,"participant")) participants.insert(sender);
       if (semantic(receiver,"participant")) participants.insert(receiver);
      } else if (child->type==XML_ELEMENT_NODE) collect(child);
     }
    };
    collect(activity);
    return participants;
   };
   struct ChoreographyMessageRoles {
    std::set<xmlNode*> senders;
    std::set<xmlNode*> receivers;
    bool resolvable=true;
   };
   using ParticipantMapping=std::map<xmlNode*,xmlNode*>;
   auto element_for=[&](const std::string& context,xmlNode* scope,const std::string& value) {
    const auto target=resolve(context,scope,value,true);
    return target ? element(target->file,target->id) : nullptr;
   };
   auto reference_value=[&](xmlNode* owner,const char* key) {
    for (auto* ref=owner ? owner->children : nullptr; ref; ref=ref->next)
     if (semantic(ref,key)) return trim_space(content(ref));
    return property(owner,key);
   };
   std::function<void(xmlNode*,const std::string&,const ParticipantMapping&,bool,
                      ChoreographyMessageRoles&,std::set<xmlNode*>&)> collect_activity_roles;
   std::function<void(xmlNode*,const std::string&,const ParticipantMapping&,bool,
                      ChoreographyMessageRoles&,std::set<xmlNode*>&)> collect_called_roles;
   auto map_endpoint=[&](xmlNode* participant,const ParticipantMapping& mapping,bool mapped,
                         ChoreographyMessageRoles& roles) {
    if (!semantic(participant,"participant")) {
     roles.resolvable=false;
     return static_cast<xmlNode*>(nullptr);
    }
    if (!mapped) return participant;
    const auto target=mapping.find(participant);
    if (target==mapping.end()) {
     roles.resolvable=false;
     return static_cast<xmlNode*>(nullptr);
    }
    return target->second;
   };
   auto collect_flow_roles=[&](xmlNode* flow,const std::string& context,const ParticipantMapping& mapping,
                               bool mapped,ChoreographyMessageRoles& roles) {
    if (!semantic(flow,"messageFlow")) {
     roles.resolvable=false;
     return;
    }
    auto* sender=map_endpoint(element_for(context,flow,property(flow,"sourceRef")),mapping,mapped,roles);
    auto* receiver=map_endpoint(element_for(context,flow,property(flow,"targetRef")),mapping,mapped,roles);
    if (sender) roles.senders.insert(sender);
    if (receiver) roles.receivers.insert(receiver);
   };
   collect_called_roles=[&](xmlNode* call,const std::string& context,const ParticipantMapping& outer_mapping,
                            bool outer_mapped,ChoreographyMessageRoles& roles,std::set<xmlNode*>& active_calls) {
    if (!active_calls.insert(call).second) {
     roles.resolvable=false;
     return;
    }
    const auto called_address=resolve(context,call,property(call,"calledChoreographyRef"),true);
    auto* called=called_address ? element(called_address->file,called_address->id) : nullptr;
    if (!called || (!semantic(called,"globalChoreographyTask") && !semantic(called,"choreography"))) {
     roles.resolvable=false;
     active_calls.erase(call);
     return;
    }
    ParticipantMapping called_mapping;
    for (auto* association=call->children; association; association=association->next) {
     if (!semantic(association,"participantAssociation")) continue;
     auto* inner=element_for(context,association,reference_value(association,"innerParticipantRef"));
     auto* outer=element_for(context,association,reference_value(association,"outerParticipantRef"));
     if (!semantic(inner,"participant") || !semantic(outer,"participant")) continue;
     auto* mapped_outer=map_endpoint(outer,outer_mapping,outer_mapped,roles);
     if (mapped_outer) called_mapping[inner]=mapped_outer;
    }
    const auto called_file=called_address->file;
    if (semantic(called,"globalChoreographyTask")) {
     for (auto* flow=called->children; flow; flow=flow->next)
      if (semantic(flow,"messageFlow")) collect_flow_roles(flow,called_file,called_mapping,true,roles);
    } else {
     std::function<void(xmlNode*)> walk=[&](xmlNode* parent) {
      for (auto* child=parent ? parent->children : nullptr; child; child=child->next) {
       if (semantic(child,"callChoreography"))
        collect_called_roles(child,called_file,called_mapping,true,roles,active_calls);
       else if (semantic(child,"messageFlowRef")) {
        auto* flow=element_for(called_file,child,trim_space(content(child)));
        collect_flow_roles(flow,called_file,called_mapping,true,roles);
       } else if (child->type==XML_ELEMENT_NODE) walk(child);
      }
     };
     walk(called);
    }
    active_calls.erase(call);
   };
   collect_activity_roles=[&](xmlNode* activity,const std::string& context,const ParticipantMapping& mapping,
                              bool mapped,ChoreographyMessageRoles& roles,std::set<xmlNode*>& active_calls) {
    if (semantic(activity,"callChoreography")) {
     collect_called_roles(activity,context,mapping,mapped,roles,active_calls);
     return;
    }
    std::function<void(xmlNode*)> walk=[&](xmlNode* parent) {
     for (auto* child=parent ? parent->children : nullptr; child; child=child->next) {
      if (semantic(child,"callChoreography"))
       collect_called_roles(child,context,mapping,mapped,roles,active_calls);
      else if (semantic(child,"messageFlowRef")) {
       auto* flow=element_for(context,child,trim_space(content(child)));
       collect_flow_roles(flow,context,mapping,mapped,roles);
      } else if (child->type==XML_ELEMENT_NODE) walk(child);
     }
    };
    walk(activity);
   };
   auto activity_message_roles=[&](xmlNode* activity) {
    ChoreographyMessageRoles roles;
    std::set<xmlNode*> active_calls;
    collect_activity_roles(activity,file,ParticipantMapping{},false,roles,active_calls);
    return roles;
   };
   auto activity_contains_call=[&](xmlNode* activity) {
    bool found=false;
    std::function<void(xmlNode*)> collect=[&](xmlNode* parent) {
     for (auto* child=parent ? parent->children : nullptr; child && !found; child=child->next) {
      if (semantic(child,"callChoreography")) found=true;
      else if (child->type==XML_ELEMENT_NODE) collect(child);
     }
    };
    if (semantic(activity,"callChoreography")) return true;
    collect(activity);
    return found;
   };
   if (semantic(node,"participantMultiplicity")) {
    const auto minimum=xmlHasProp(node,BAD_CAST "minimum") ? nonnegative_integer(property(node,"minimum")) : std::optional<int>{0};
    const auto maximum=nonnegative_integer(property(node,"maximum"));
    if (!minimum || (xmlHasProp(node,BAD_CAST "maximum") && (!maximum || *maximum<std::max(1,*minimum))))
     issue("invalid-participant-multiplicity","Use a nonnegative minimum and a maximum at least as large as the minimum and at least one");
   }
   if (choreography_activity(node)) {
    auto* scope=node->parent;
    while (semantic(scope,"subChoreography")) scope=scope->parent;
    std::set<xmlNode*> enclosing_participants;
    if (semantic(node->parent,"subChoreography")) {
     for (auto* ref=node->parent->children; ref; ref=ref->next)
      if (semantic(ref,"participantRef")) enclosing_participants.insert(target_of(ref,trim_space(content(ref))));
    }
    std::set<xmlNode*> participants;
    std::vector<xmlNode*> messages;
    bool valid_members=true;
    for (auto* member=node->children; member; member=member->next) {
     if (semantic(member,"participantRef")) {
      auto* participant=target_of(member,trim_space(content(member)));
      if (!semantic(participant,"participant") || participant->parent!=scope ||
          (semantic(node->parent,"subChoreography") && !enclosing_participants.count(participant)) ||
          !participants.insert(participant).second) valid_members=false;
     } else if (semantic(member,"messageFlowRef")) {
      messages.push_back(target_of(member,trim_space(content(member))));
     }
    }
    auto* initiator=target_of(node,property(node,"initiatingParticipantRef"));
    const bool atomic=semantic(node,"choreographyTask");
    if (!valid_members || participants.size()<2 || (atomic && participants.size()!=2) || !participants.count(initiator))
     issue("invalid-choreography-participants",atomic ? "A choreography task needs two distinct participants and one initiator" :
                                                     "A choreography activity needs at least two distinct participants and one initiator");
    else if (atomic) {
     std::set<xmlNode*> senders;
     for (auto* message:messages) {
      if (!semantic(message,"messageFlow") || message->parent!=scope) continue;
      auto* sender=target_of(message,property(message,"sourceRef"));
      auto* receiver=target_of(message,property(message,"targetRef"));
      if (sender!=receiver && participants.count(sender) && participants.count(receiver)) senders.insert(sender);
     }
     if (messages.size()!=senders.size() || messages.size()>2 || !senders.count(initiator))
      issue("invalid-choreography-exchange","The initiating message must leave the initiator and the optional return message must reverse that exchange");
    }
    if (semantic(node,"callChoreography")) {
     const auto called_ref=property(node,"calledChoreographyRef");
     const auto called_address=resolve(file,node,called_ref,true);
     auto* called=called_address ? element(called_address->file,called_address->id) : nullptr;
     const bool called_global=semantic(called,"globalChoreographyTask");
     if ((!called_ref.empty() && !called_global && !semantic(called,"choreography")) || called==scope)
      issue("invalid-called-choreography","Choose a reusable choreography task or a different choreography");
     if (called_global && participants.size()!=2)
      issue("invalid-choreography-participants","A call to a reusable choreography task needs two distinct participants");
     xmlNode* called_initiator=nullptr;
     if (called_global) {
      const auto address=resolve(called_address->file,called,property(called,"initiatingParticipantRef"),true);
      if (address) called_initiator=element(address->file,address->id);
     }
     std::set<xmlNode*> inner_roles, outer_roles;
     for (auto* association=node->children; association; association=association->next) {
      if (!semantic(association,"participantAssociation")) continue;
      auto* inner=mapped_target(association,"innerParticipantRef");
      auto* outer=mapped_target(association,"outerParticipantRef");
      if (!semantic(inner,"participant") || inner->parent!=called || !participants.count(outer) ||
          !inner_roles.insert(inner).second || !outer_roles.insert(outer).second ||
          (called_initiator && (inner==called_initiator)!=(outer==initiator))) {
       issue("invalid-choreography-participant-mapping","Map each called participant to a distinct caller participant and align any reusable task initiator with the call initiator");
       break;
      }
     }
    }
   }
   if (semantic(node,"globalChoreographyTask")) {
    auto* initiator=target_of(node,property(node,"initiatingParticipantRef"));
    if (!semantic(initiator,"participant") || initiator->parent!=node)
     issue("invalid-choreography-participants","A reusable choreography task needs an initiator among its own participants");
    static const std::set<std::string> collaboration_children={
     "documentation","extensionElements","participant","messageFlow","artifact","association","group","textAnnotation",
     "conversationNode","conversation","subConversation","callConversation","conversationAssociation","participantAssociation",
     "messageFlowAssociation","correlationKey","choreographyRef","conversationLink"
    };
    for (auto* child=node->children; child; child=child->next) {
     if (in_namespace(child,model_namespace) && child->type==XML_ELEMENT_NODE &&
         !collaboration_children.count(reinterpret_cast<const char*>(child->name))) {
      issue("invalid-global-choreography-content","A reusable choreography task cannot contain flow elements");
      break;
     }
    }
   }
   if (semantic(node,"startEvent") && (semantic(node->parent,"choreography") || semantic(node->parent,"subChoreography"))) {
    std::size_t count=0;
    bool alternatives=true;
    for (auto* definition=node->children; definition; definition=definition->next) {
     if (!in_namespace(definition,model_namespace)) continue;
     const std::string kind=reinterpret_cast<const char*>(definition->name);
     const bool reference=semantic(definition,"eventDefinitionRef");
     if (!reference && (kind.size()<15 || kind.compare(kind.size()-15,15,"EventDefinition")!=0)) continue;
     ++count;
     auto* target=reference ? target_of(definition,trim_space(content(definition))) : definition;
     if (!semantic(target,"signalEventDefinition") && !semantic(target,"timerEventDefinition")) alternatives=false;
    }
    const auto parallel=trim_space(property(node,"parallelMultiple"));
    if (count>1 && (!alternatives || parallel=="true" || parallel=="1"))
     issue("invalid-choreography-multiple-start","Use timer or signal alternatives that can each start the choreography");
   }
   if (semantic(node,"collaboration")) {
    std::set<xmlNode*> included;
    std::map<xmlNode*,xmlNode*> pool_mappings;
    for (auto* ref=node->children; ref; ref=ref->next) {
     if (!semantic(ref,"choreographyRef")) continue;
     auto* target=target_of(ref,trim_space(content(ref)));
     if (!semantic(target,"choreography") || !included.insert(target).second)
      issue("invalid-collaboration-choreography","Reference each included choreography once");
    }
    for (auto* link=node->children; link; link=link->next) {
     if (!semantic(link,"participantAssociation")) continue;
     auto* inner=mapped_target(link,"innerParticipantRef");
     if (!semantic(inner,"participant") || !semantic(inner->parent,"choreography")) continue;
     auto* outer=mapped_target(link,"outerParticipantRef");
     if (!included.count(inner->parent) || !semantic(outer,"participant") || outer->parent!=node ||
         !pool_mappings.emplace(inner,outer).second)
      issue("invalid-collaboration-participant-mapping","Map a participant of an included choreography once to a pool of the collaboration");
    }
    auto pool_of=[&](xmlNode* endpoint)->xmlNode* {
     if (semantic(endpoint,"participant") && endpoint->parent==node) return endpoint;
     while (endpoint && !semantic(endpoint,"process")) endpoint=endpoint->parent;
     if (endpoint) for (auto* pool=node->children; pool; pool=pool->next)
      if (semantic(pool,"participant") && target_of(pool,property(pool,"processRef"))==endpoint) return pool;
     return nullptr;
    };
    for (auto* link=node->children; link; link=link->next) {
     if (!semantic(link,"messageFlowAssociation")) continue;
     const auto inner_address=resolve(file,link,property(link,"innerMessageFlowRef"),true);
     auto* inner=inner_address ? element(inner_address->file,inner_address->id) : nullptr;
     auto* outer=mapped_target(link,"outerMessageFlowRef");
     if (!semantic(inner,"messageFlow") || !included.count(inner->parent) || !semantic(outer,"messageFlow") || outer->parent!=node) {
      issue("invalid-collaboration-message-mapping","Map a message flow in an included choreography to a message flow of the collaboration");
      continue;
     }
     for (const char* direction:{"sourceRef","targetRef"}) {
      const auto inner_endpoint=resolve(inner_address->file,inner,property(inner,direction),true);
      if (!inner_endpoint) continue;
      const auto found=pool_mappings.find(element(inner_endpoint->file,inner_endpoint->id));
      if (found!=pool_mappings.end() && found->second!=pool_of(target_of(outer,property(outer,direction)))) {
       issue("invalid-collaboration-message-mapping","The mapped message direction must match the mapped pools");
       break;
      }
     }
    }
   }
   if (semantic(node,"intermediateCatchEvent") && (semantic(node->parent,"choreography") || semantic(node->parent,"subChoreography"))) {
    auto* timer=event_definition(node,"timerEventDefinition");
    bool relative=false;
    for (auto* expression=timer ? timer->children : nullptr; expression; expression=expression->next)
     if (semantic(expression,"timeDuration") || semantic(expression,"timeCycle")) relative=true;
    if (relative) {
     std::vector<xmlNode*> predecessors, successors;
     for (auto* flow=node->parent->children; flow; flow=flow->next) {
      if (!semantic(flow,"sequenceFlow")) continue;
      auto* source=target_of(flow,property(flow,"sourceRef"));
      auto* target=target_of(flow,property(flow,"targetRef"));
      if (target==node && choreography_activity(source)) predecessors.push_back(source);
      if (source==node && choreography_activity(target)) successors.push_back(target);
     }
     bool valid=true;
     for (auto* before:predecessors) {
      const auto participants=activity_participants(before);
      for (auto* after:successors) {
       auto* initiator=target_of(after,property(after,"initiatingParticipantRef"));
       if (initiator && !participants.count(initiator)) valid=false;
      }
     }
     if (!valid) issue("invalid-relative-choreography-timer","The next initiator must participate in the choreography activity before a relative timer");
    }
   }
   if (semantic(node,"boundaryEvent") && (semantic(node->parent,"choreography") || semantic(node->parent,"subChoreography"))) {
    auto* host=target_of(node,property(node,"attachedToRef"));
    const bool message=event_definition(node,"messageEventDefinition"), timer=event_definition(node,"timerEventDefinition");
    const bool cancel=event_definition(node,"cancelEventDefinition"), compensate=event_definition(node,"compensateEventDefinition");
    const bool supported=message || timer || event_definition(node,"signalEventDefinition") ||
     event_definition(node,"conditionalEventDefinition") || cancel || compensate;
    if (!supported || !choreography_activity(host) || host->parent!=node->parent || (message && !semantic(host,"choreographyTask")))
     issue("invalid-choreography-boundary-attachment","Attach a compatible boundary event to an activity in its own choreography scope");
    else if (timer) {
     const auto required=activity_participants(host);
     std::vector<xmlNode*> pending{host};
     std::set<xmlNode*> visited;
     bool incompatible=false;
     const auto scope_predecessors=sequence_predecessors_by_scope.find(node->parent);
     while (!pending.empty() && !incompatible && scope_predecessors!=sequence_predecessors_by_scope.end()) {
      auto* current=pending.back();
      pending.pop_back();
      if (!visited.insert(current).second) continue;
      const auto incoming=scope_predecessors->second.find(current);
      if (incoming==scope_predecessors->second.end()) continue;
      for (auto* preceding:incoming->second) {
       if (choreography_activity(preceding)) {
        const auto participants=activity_participants(preceding);
        if (!std::includes(participants.begin(),participants.end(),required.begin(),required.end(),std::less<xmlNode*>{})) {
         incompatible=true;
         break;
        }
        continue;
       }
       const std::string kind=preceding && preceding->name
        ? reinterpret_cast<const char*>(preceding->name) : std::string{};
       if (kind.size()>=7 && kind.compare(kind.size()-7,7,"Gateway")==0)
        pending.push_back(preceding);
      }
     }
     if (incompatible)
      issue("invalid-choreography-boundary-timer","All participants of the timed activity must participate in the preceding choreography activity");
    }
    const auto cancel_activity=trim_space(property(node,"cancelActivity"));
    if (cancel && (cancel_activity=="false" || cancel_activity=="0"))
     issue("invalid-choreography-cancel-mode","A choreography cancellation must interrupt its attached activity");
    if (compensate) for (auto* flow=node->parent->children; flow; flow=flow->next) {
     if (semantic(flow,"sequenceFlow") && target_of(flow,property(flow,"sourceRef"))==node) {
      issue("invalid-choreography-compensation-flow","Use an association for a choreography compensation handler");
      break;
     }
    }
   }
   if (semantic(node,"eventBasedGateway") && (semantic(node->parent,"choreography") || semantic(node->parent,"subChoreography"))) {
    std::set<xmlNode*> senders, receivers, required;
    std::vector<xmlNode*> preceding;
    bool has_timer=false, compatible=true;
    for (auto* flow=node->parent->children; flow; flow=flow->next) {
     if (!semantic(flow,"sequenceFlow")) continue;
     auto* source=target_of(flow,property(flow,"sourceRef"));
     auto* target=target_of(flow,property(flow,"targetRef"));
     if (target==node && choreography_activity(source)) preceding.push_back(source);
     if (source!=node || !target) continue;
     if (choreography_activity(target)) {
      const auto participants=activity_participants(target);
      required.insert(participants.begin(),participants.end());
      if (semantic(target,"choreographyTask") && participants.size()==2) {
       auto* sender=target_of(target,property(target,"initiatingParticipantRef"));
       if (participants.count(sender)) {
        senders.insert(sender);
        for (auto* participant:participants) if (participant!=sender) receivers.insert(participant);
       }
      }
     } else if (semantic(target,"intermediateCatchEvent")) {
      if (event_definition(target,"timerEventDefinition")) has_timer=true;
      else if (!event_definition(target,"signalEventDefinition")) compatible=false;
     } else {
      const std::string kind=reinterpret_cast<const char*>(target->name);
      if (kind.size()<7 || kind.compare(kind.size()-7,7,"Gateway")!=0) compatible=false;
     }
    }
    if (!compatible) issue("invalid-choreography-event-gateway-target","Use an activity, another gateway, a timer catch or a signal catch");
    if (senders.size()>1 && receivers.size()>1)
     issue("invalid-choreography-event-gateway-roles","The task branches must share a sender or a receiver");
    if (has_timer) for (auto* before:preceding) {
     const auto visible=activity_participants(before);
     if (!std::includes(visible.begin(),visible.end(),required.begin(),required.end(),std::less<xmlNode*>{})) {
      issue("invalid-choreography-event-gateway-timer","When the gateway has a timer, its branch participants must take part in the preceding activity");
      break;
     }
    }
   }
   if (semantic(node,"choreography") || semantic(node,"subChoreography")) {
    using Connections=std::map<xmlNode*,std::vector<xmlNode*>>;
    Connections predecessors, successors;
    for (auto* flow=node->children; flow; flow=flow->next) {
     if (!semantic(flow,"sequenceFlow")) continue;
     auto* source=target_of(flow,property(flow,"sourceRef"));
     auto* target=target_of(flow,property(flow,"targetRef"));
     if (!source || !target || source->parent!=node || target->parent!=node) continue;
     predecessors[target].push_back(source);
     successors[source].push_back(target);
    }
    struct LinkEndpoints { std::vector<xmlNode*> catches, throws; };
    std::map<std::string,LinkEndpoints> links;
    for (auto* event=node->children; event; event=event->next) {
     if (!semantic(event,"intermediateCatchEvent") && !semantic(event,"intermediateThrowEvent")) continue;
     auto* definition=event_definition(event,"linkEventDefinition");
     const auto name=definition ? property(definition,"name") : std::string{};
     if (name.empty()) continue;
     auto& group=links[name];
     (semantic(event,"intermediateCatchEvent") ? group.catches : group.throws).push_back(event);
    }
    std::set<xmlNode*> linked_events;
    for (const auto& entry:links) {
     const auto& group=entry.second;
     if (group.catches.size()!=1) continue;
     auto* catcher=group.catches.front();
     linked_events.insert(catcher);
     for (auto* thrower:group.throws) {
      linked_events.insert(thrower);
      successors[thrower].push_back(catcher);
      predecessors[catcher].push_back(thrower);
     }
    }
    auto reachable=[&](xmlNode* start_node,const Connections& connections,xmlNode* blocked) {
     std::set<xmlNode*> visited;
     std::vector<xmlNode*> pending{start_node};
     while (!pending.empty()) {
      auto* current=pending.back();
      pending.pop_back();
      if (!current || current==blocked || !visited.insert(current).second) continue;
      const auto next=connections.find(current);
      if (next!=connections.end()) pending.insert(pending.end(),next->second.begin(),next->second.end());
     }
     return visited;
    };
    auto first_entry_reachable=[&](xmlNode* blocked) {
     std::set<xmlNode*> nodes;
     for (const auto& entry:predecessors) {
      nodes.insert(entry.first);
      nodes.insert(entry.second.begin(),entry.second.end());
     }
     for (const auto& entry:successors) {
      nodes.insert(entry.first);
      nodes.insert(entry.second.begin(),entry.second.end());
     }
     std::set<xmlNode*> before;
     for (auto* candidate:nodes) {
      const auto incoming=predecessors.find(candidate);
      if (candidate==blocked || (incoming!=predecessors.end() && !incoming->second.empty())) continue;
      const auto reachable_nodes=reachable(candidate,successors,blocked);
      before.insert(reachable_nodes.begin(),reachable_nodes.end());
     }
     return before;
    };
    auto upstream_message_visibility=[&](xmlNode* start_node,bool* unresolved_call=nullptr) {
     std::set<xmlNode*> visible;
     const auto before=first_entry_reachable(start_node);
     std::set<xmlNode*> visited;
     std::vector<xmlNode*> pending{start_node};
     while (!pending.empty()) {
      auto* current=pending.back();
      pending.pop_back();
      if (!current || !visited.insert(current).second) continue;
      const auto incoming=predecessors.find(current);
      if (incoming==predecessors.end()) continue;
      for (auto* source:incoming->second) {
       if (!source || source==start_node || !before.count(source)) continue;
       if (choreography_activity(source)) {
        const auto roles=activity_message_roles(source);
        if (!roles.resolvable && unresolved_call) *unresolved_call=true;
        visible.insert(roles.senders.begin(),roles.senders.end());
        visible.insert(roles.receivers.begin(),roles.receivers.end());
       }
       pending.push_back(source);
      }
     }
     return visible;
    };
    for (auto* child=node->children; child; child=child->next) {
     if (!semantic(child,"subChoreography")) continue;
     auto inherited=choreography_inherited_visibility[node];
     bool unresolved_call=false;
     const auto incoming=upstream_message_visibility(child,&unresolved_call);
     inherited.participants.insert(incoming.begin(),incoming.end());
     inherited.unresolved_call=inherited.unresolved_call || unresolved_call;
     choreography_inherited_visibility[child]=std::move(inherited);
    }
    std::vector<xmlNode*> synchronizing_gateways;
    for (auto* item=node->children; item; item=item->next)
     if (semantic(item,"parallelGateway") || semantic(item,"inclusiveGateway")) synchronizing_gateways.push_back(item);
    auto through_gateways=[&](xmlNode* start_node,const Connections& connections) {
     std::set<xmlNode*> visited, activities;
     std::vector<xmlNode*> remaining{start_node};
     while (!remaining.empty()) {
      auto* item=remaining.back();
      remaining.pop_back();
      if (!item || !visited.insert(item).second) continue;
      if (choreography_activity(item)) activities.insert(item);
      const std::string kind=reinterpret_cast<const char*>(item->name);
      const bool gateway=kind.size()>=7 && kind.compare(kind.size()-7,7,"Gateway")==0;
      if (!gateway && !linked_events.count(item)) continue;
      const auto neighbors=connections.find(item);
      if (neighbors!=connections.end()) remaining.insert(remaining.end(),neighbors->second.begin(),neighbors->second.end());
     }
     return activities;
    };
    auto branch_activities_to_reconvergence=[&](xmlNode* gateway) {
     std::vector<std::map<xmlNode*,std::size_t>> branches;
     const auto outgoing=successors.find(gateway);
     if (outgoing==successors.end()) return std::set<xmlNode*>{};
     std::set<xmlNode*> starts(outgoing->second.begin(),outgoing->second.end());
     for (auto* first:outgoing->second) {
      std::map<xmlNode*,std::size_t> distance{{first,0}};
      std::vector<xmlNode*> pending{first};
      while (!pending.empty()) {
       auto* current=pending.front();
       pending.erase(pending.begin());
       const auto neighbors=successors.find(current);
       if (neighbors==successors.end()) continue;
       for (auto* next:neighbors->second) {
        if (!next || next==gateway || (starts.count(next) && next!=first) || distance.count(next)) continue;
        distance.emplace(next,distance.at(current)+1);
        pending.push_back(next);
       }
      }
      branches.push_back(std::move(distance));
     }
     std::set<xmlNode*> merge_points;
     for (std::size_t left=0;left<branches.size();++left) for (std::size_t right=left+1;right<branches.size();++right) {
      std::size_t best_distance=std::numeric_limits<std::size_t>::max();
      bool best_is_gateway=false;
      std::set<xmlNode*> pair_merges;
      std::vector<std::tuple<xmlNode*,std::size_t,bool>> candidates;
      for (const auto& entry:branches[left]) {
       auto* item=entry.first;
       const auto other=branches[right].find(item);
       const auto incoming=predecessors.find(item);
       if (other==branches[right].end() || starts.count(item) || incoming==predecessors.end() || incoming->second.size()<2) continue;
       const auto score=std::max(entry.second,other->second);
       const std::string kind=reinterpret_cast<const char*>(item->name);
       const bool is_gateway=kind.size()>=7 && kind.compare(kind.size()-7,7,"Gateway")==0;
       candidates.emplace_back(item,score,is_gateway);
      }
      for (const auto& candidate:candidates) {
       auto* item=std::get<0>(candidate);
       const auto score=std::get<1>(candidate);
       const bool is_gateway=std::get<2>(candidate);
       const bool follows_merge=std::any_of(candidates.begin(),candidates.end(),[&](const auto& prior) {
        auto* prior_gateway=std::get<0>(prior);
        if (prior_gateway==item || !std::get<2>(prior)) return false;
        const auto prior_reachable=reachable(prior_gateway,successors,gateway);
        return prior_reachable.count(item)>0;
       });
       if (follows_merge) continue;
       if (score<best_distance || (score==best_distance && is_gateway && !best_is_gateway)) {
        best_distance=score;
        best_is_gateway=is_gateway;
        pair_merges.clear();
       }
       if (score==best_distance && is_gateway==best_is_gateway) pair_merges.insert(item);
      }
      merge_points.insert(pair_merges.begin(),pair_merges.end());
     }
     std::set<xmlNode*> activities;
     for (auto* first:outgoing->second) {
      std::set<xmlNode*> visited;
      std::vector<xmlNode*> pending{first};
      while (!pending.empty()) {
       auto* current=pending.back();
       pending.pop_back();
       if (!current || current==gateway || merge_points.count(current) || (starts.count(current) && current!=first) ||
           !visited.insert(current).second) continue;
       if (choreography_activity(current)) activities.insert(current);
       const auto neighbors=successors.find(current);
       if (neighbors!=successors.end()) pending.insert(pending.end(),neighbors->second.begin(),neighbors->second.end());
      }
     }
     return activities;
    };
    for (auto* gateway:synchronizing_gateways) {
     const bool inclusive=semantic(gateway,"inclusiveGateway");
     std::set<xmlNode*> initiators;
     for (auto* activity:through_gateways(gateway,successors)) {
      auto* initiator=target_of(activity,property(activity,"initiatingParticipantRef"));
      if (initiator) initiators.insert(initiator);
     }
     const auto branches=successors.find(gateway);
     const bool inclusive_split=inclusive && branches!=successors.end() && branches->second.size()>1;
     const auto incoming_activities=through_gateways(gateway,predecessors);
     if (inclusive_split && !incoming_activities.empty()) {
      std::set<xmlNode*> common_senders,common_receivers;
      bool first=true,roles_resolvable=true;
      for (auto* activity:incoming_activities) {
       const auto roles=activity_message_roles(activity);
       if (!roles.resolvable || roles.senders.empty() || roles.receivers.empty()) {
        roles_resolvable=false;
        break;
       }
       if (first) {
        common_senders=roles.senders;
        common_receivers=roles.receivers;
        first=false;
       } else {
        std::set<xmlNode*> shared_senders,shared_receivers;
        std::set_intersection(common_senders.begin(),common_senders.end(),roles.senders.begin(),roles.senders.end(),
                              std::inserter(shared_senders,shared_senders.end()),std::less<xmlNode*>{});
        std::set_intersection(common_receivers.begin(),common_receivers.end(),roles.receivers.begin(),roles.receivers.end(),
                              std::inserter(shared_receivers,shared_receivers.end()),std::less<xmlNode*>{});
        common_senders=std::move(shared_senders);
        common_receivers=std::move(shared_receivers);
       }
      }
      if (!roles_resolvable || first || (common_senders.empty() && common_receivers.empty())) {
       result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-split-role",
        "The activities preceding an inclusive split must have a resolvable common sender or receiver"});
      } else if (std::any_of(initiators.begin(),initiators.end(),[&](xmlNode* initiator) {
       return !common_senders.count(initiator) && !common_receivers.count(initiator);
      })) {
       result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-split-role",
        "Every initiator after an inclusive split must be the common sender or receiver of the preceding activities"});
      }
      const auto downstream_activities=branch_activities_to_reconvergence(gateway);
      bool sender_roles_valid=true;
      for (auto* downstream:downstream_activities) {
       const auto roles=activity_message_roles(downstream);
       if (!roles.resolvable || roles.senders.empty()) {
        sender_roles_valid=false;
        break;
       }
       for (auto* preceding:incoming_activities) {
        const auto participants=activity_participants(preceding);
        if (std::any_of(roles.senders.begin(),roles.senders.end(),[&](xmlNode* sender) {
         return !participants.count(sender);
        })) {
         result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-split-senders",
          "Every sender after an inclusive split must participate in each preceding choreography activity"});
         sender_roles_valid=false;
         break;
        }
       }
       if (!sender_roles_valid) break;
      }
      if (!sender_roles_valid && std::none_of(result.diagnostics.begin(),result.diagnostics.end(),[&](const BpmnDiagnostic& issue) {
       return issue.element.file==file && issue.element.id==property(gateway,"id") &&
              issue.code=="invalid-choreography-inclusive-split-senders";
      }))
       result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-split-senders",
        "The senders after an inclusive split must resolve to participants of every preceding choreography activity"});
     }
     if (initiators.empty()) continue;
     if (inclusive_split && initiators.size()>1)
      result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-split-initiators",
       "Branches of a choreography inclusive split must have the same initiating participant"});
     for (auto* activity:incoming_activities) {
      const auto participants=activity_participants(activity);
      if (!std::includes(participants.begin(),participants.end(),initiators.begin(),initiators.end(),std::less<xmlNode*>{})) {
       result.diagnostics.push_back({address(file,gateway),inclusive ? "invalid-choreography-inclusive-gateway-participation" :
        "invalid-choreography-parallel-gateway-participation",inclusive ?
        "Each initiator after an inclusive gateway must participate in every preceding choreography activity" :
        "Each initiator after a parallel gateway must participate in every preceding choreography activity"});
       break;
      }
     }
     if (inclusive) {
      bool has_condition=false;
      auto* default_flow=target_of(gateway,property(gateway,"default"));
      for (auto* flow=node->children; flow; flow=flow->next) {
       if (!semantic(flow,"sequenceFlow") || target_of(flow,property(flow,"sourceRef"))!=gateway || flow==default_flow) continue;
       for (auto* child=flow->children; child; child=child->next)
        if (semantic(child,"conditionExpression")) has_condition=true;
      }
      const auto outgoing_activities=branch_activities_to_reconvergence(gateway);
      bool unresolved_call=choreography_inherited_visibility[node].unresolved_call;
      for (auto* activity:outgoing_activities)
       if (activity_contains_call(activity) && !activity_message_roles(activity).resolvable) unresolved_call=true;
      if (has_condition) {
       std::set<xmlNode*> visible=choreography_inherited_visibility[node].participants, affected;
       const auto first_entry_nodes=first_entry_reachable(gateway);
       std::set<xmlNode*> visited;
       std::vector<xmlNode*> pending{gateway};
       while (!pending.empty()) {
        auto* current=pending.back();
        pending.pop_back();
        if (!visited.insert(current).second) continue;
        const auto incoming_edges=predecessors.find(current);
        if (incoming_edges==predecessors.end()) continue;
        for (auto* source:incoming_edges->second) {
         if (!source || source==gateway || !first_entry_nodes.count(source)) continue;
         if (choreography_activity(source)) {
          const auto roles=activity_message_roles(source);
          if (!roles.resolvable) unresolved_call=true;
          visible.insert(roles.senders.begin(),roles.senders.end());
          visible.insert(roles.receivers.begin(),roles.receivers.end());
         }
         pending.push_back(source);
        }
       }
       for (auto* activity:outgoing_activities) {
        const auto participants=activity_participants(activity);
        affected.insert(participants.begin(),participants.end());
       }
       if (unresolved_call)
        result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-gateway-data-visibility",
         "Cannot prove inclusive gateway data visibility because a called choreography target or participant mapping is unresolved"});
       else if (!affected.empty() &&
                !std::includes(visible.begin(),visible.end(),affected.begin(),affected.end(),std::less<xmlNode*>{}))
        result.diagnostics.push_back({address(file,gateway),"invalid-choreography-inclusive-gateway-data-visibility",
         "Every participant affected by a conditional inclusive gateway must send or receive an upstream choreography message"});
      }
     }
    }
    std::set<xmlNode*> scope_participants;
    if (semantic(node,"choreography")) {
     for (auto* participant=node->children; participant; participant=participant->next)
      if (semantic(participant,"participant")) scope_participants.insert(participant);
    } else {
     for (auto* ref=node->children; ref; ref=ref->next)
      if (semantic(ref,"participantRef")) {
       auto* participant=target_of(ref,trim_space(content(ref)));
       if (semantic(participant,"participant")) scope_participants.insert(participant);
      }
    }
    for (auto* event=node->children; event; event=event->next) {
     if (!semantic(event,"intermediateCatchEvent") || !event_definition(event,"conditionalEventDefinition")) continue;
     const auto incoming=predecessors.find(event);
     if (incoming==predecessors.end() || incoming->second.empty()) continue;
     bool event_gateway_alternative=false;
     std::set<xmlNode*> visited;
     std::vector<xmlNode*> pending=incoming->second;
     while (!pending.empty() && !event_gateway_alternative) {
      auto* previous=pending.back();
      pending.pop_back();
      if (!previous || !visited.insert(previous).second) continue;
      if (semantic(previous,"eventBasedGateway")) {
       event_gateway_alternative=true;
       break;
      }
      const std::string kind=reinterpret_cast<const char*>(previous->name);
      const bool gateway=kind.size()>=7 && kind.compare(kind.size()-7,7,"Gateway")==0;
      if (!gateway) continue;
      const auto prior=predecessors.find(previous);
      if (prior!=predecessors.end()) pending.insert(pending.end(),prior->second.begin(),prior->second.end());
     }
     if (event_gateway_alternative) continue;
     bool unresolved_call=choreography_inherited_visibility[node].unresolved_call;
     const auto prior=upstream_message_visibility(event,&unresolved_call);
     if (unresolved_call) continue;
     auto visible=choreography_inherited_visibility[node].participants;
     visible.insert(prior.begin(),prior.end());
     if (!scope_participants.empty() &&
         !std::includes(visible.begin(),visible.end(),scope_participants.begin(),scope_participants.end(),std::less<xmlNode*>{}))
      result.diagnostics.push_back({address(file,event),"invalid-choreography-conditional-event-data-visibility",
       "Every participant in a normal-flow conditional choreography event must receive an upstream choreography message"});
    }
    struct LinkGroup { std::vector<xmlNode*> catches, throws; };
    std::map<std::string,LinkGroup> groups;
    for (auto* event=node->children; event; event=event->next) {
     const bool catching=semantic(event,"intermediateCatchEvent");
     if (!catching && !semantic(event,"intermediateThrowEvent")) continue;
     auto* definition=event_definition(event,"linkEventDefinition");
     if (!definition) continue;
     const auto name=property(definition,"name");
     if (name.empty()) continue;
     auto& group=groups[name];
     (catching ? group.catches : group.throws).push_back(event);
    }
    for (const auto& named:groups) {
     const auto& group=named.second;
     if (group.catches.size()>1) {
      issue("invalid-choreography-link-name","Use a single catch link for each name at this choreography level");
      continue;
     }
     if (group.catches.empty()) continue;
     auto* catcher=group.catches.front();
     std::vector<xmlNode*> predecessors, successors;
     bool direction=true;
     for (auto* flow=node->children; flow; flow=flow->next) {
      if (!semantic(flow,"sequenceFlow")) continue;
      auto* source=target_of(flow,property(flow,"sourceRef"));
      auto* target=target_of(flow,property(flow,"targetRef"));
      if (target==catcher || std::find(group.throws.begin(),group.throws.end(),source)!=group.throws.end()) direction=false;
      if (source==catcher && choreography_activity(target)) successors.push_back(target);
      if (choreography_activity(source) && std::find(group.throws.begin(),group.throws.end(),target)!=group.throws.end())
       predecessors.push_back(source);
     }
     if (!direction) issue("invalid-choreography-link-direction","Sequence flows enter a throw link and leave its catch link");
     bool eligible=true;
     for (auto* before:predecessors) {
      const auto participants=activity_participants(before);
      for (auto* after:successors) {
       auto* initiating=target_of(after,property(after,"initiatingParticipantRef"));
       if (initiating && !participants.count(initiating)) eligible=false;
      }
     }
     if (!eligible) issue("invalid-choreography-link-sequence","The next initiator must participate in the choreography activity before the throw link");
    }
   }
   if (semantic(node,"sequenceFlow")) {
    auto* before=target_of(node,property(node,"sourceRef"));
    auto* after=target_of(node,property(node,"targetRef"));
    if (choreography_activity(before) && choreography_activity(after)) {
     auto* initiator=target_of(after,property(after,"initiatingParticipantRef"));
     bool involved=false;
     for (auto* member=before->children; member; member=member->next)
      if (semantic(member,"participantRef") && target_of(member,trim_space(content(member)))==initiator) involved=true;
     if (initiator && !involved)
      issue("invalid-choreography-sequence","The next initiator must participate in the preceding choreography activity");
    }
   }
   if (in_namespace(node,diagram_namespace) && is(node,"BPMNShape") &&
       !property(node,"choreographyActivityShape").empty()) {
    auto* owner=target_of(node,property(node,"choreographyActivityShape"));
    if (!in_namespace(owner,diagram_namespace) || !is(owner,"BPMNShape")) {
     issue("invalid-choreography-band","A participant band must reference the owning choreography activity shape");
     return;
    }
    auto* task=target_of(owner,property(owner,"bpmnElement"));
    if (!choreography_activity(task)) return;
    auto* participant=target_of(node,property(node,"bpmnElement"));
    auto* initiator=target_of(task,property(task,"initiatingParticipantRef"));
    const auto role=property(node,"participantBandKind");
    const bool middle=!semantic(task,"choreographyTask");
    const auto matches_role=participant==initiator ? role=="top_initiating" || role=="bottom_initiating" || (middle && role=="middle_initiating") :
                                                    role=="top_non_initiating" || role=="bottom_non_initiating" || (middle && role=="middle_non_initiating");
    bool belongs=false;
    for (auto* member=task->children; member; member=member->next)
     if (semantic(member,"participantRef") && target_of(member,trim_space(content(member)))==participant) belongs=true;
    if (!semantic(participant,"participant") || !belongs || !matches_role)
     issue("invalid-choreography-band","The band's participant and initiating role must match the choreography task");
   }
  });
 }
 return result;
}

BpmnDeployment BpmnBundle::deployment() const {
 BpmnDeployment result{{},inspect().diagnostics};
 for (const auto& [file,source]:files_) {
  auto* root=xmlDocGetRootElement(source.document.get());
  for (auto* node=root->children; node; node=node->next) {
   if (required_extension(node))
    result.diagnostics.push_back({address(file,node),"required-extension",
                                  "Runtime does not implement extension "+property(node,"definition")});
  }
 }
 auto* root=xmlDocGetRootElement(files_.at(entry_).document.get());
 auto reject=[&](xmlNode* node, const char* code, std::string reason) {
  result.diagnostics.push_back({address(entry_,node),code,std::move(reason)});
 };
 xmlNode* process=nullptr;
 for (auto* node=root->children; node; node=node->next) {
  if (semantic(node,"process")) {
   if (process) reject(node,"multiple-processes","The deployment profile supports one entry process");
   else process=node;
  } else if (node->type==XML_ELEMENT_NODE && !metadata(node) &&
             !semantic(node,"extension") && !semantic(node,"import") &&
             !in_namespace(node,diagram_namespace) &&
             !semantic(node,"message") && !semantic(node,"signal") && !semantic(node,"itemDefinition")) {
   reject(node,"unsupported-root-element","This element has no execution mapping");
  }
 }
 if (!process) {
  reject(root,"missing-process","An executable entry process is required");
  return result;
 }
 Definition definition{property(process,"id"),version_, "",{}};
 auto check_id=[&](xmlNode* node,const std::string& id) {
  try { identifier(id); return true; }
  catch (const std::invalid_argument&) {
   reject(node,"unsupported-deployment-id","The execution graph requires a 1–48 character ASCII identifier");
   return false;
  }
 };
 check_id(process,definition.id);
 const auto executable=trim_space(property(process,"isExecutable"));
 if (!executable.empty() && executable!="true" && executable!="1")
  reject(process,"non-executable-process","The process is not declared executable");
 std::map<std::string,xmlNode*> nodes;
 for (auto* node=process->children; node; node=node->next) {
  if (node->type!=XML_ELEMENT_NODE || metadata(node) || semantic(node,"sequenceFlow")) continue;
  if (!supported_node(node)) {
   if (semantic(node,"callActivity")) {
    const auto target=resolve(entry_,node,property(node,"calledElement"),true);
    if (target) {
     auto* called=element(target->file,target->id);
     if (semantic(called,"process") && target->file!=entry_)
      reject(node,"unsupported-imported-process-target",
             "The compact deployment graph cannot inline imported process "+target->file+"#"+target->id);
     else if (global_task(called))
      reject(node,"unsupported-global-task-target",
             "The compact deployment graph cannot execute global task target "+target->file+"#"+target->id);
     else
      reject(node,"unsupported-process-element","The execution graph cannot represent this BPMN element");
    } else {
     reject(node,"unsupported-process-element","The execution graph cannot represent this BPMN element");
    }
   } else {
    reject(node,"unsupported-process-element","The execution graph cannot represent this BPMN element");
   }
   continue;
  }
  auto id=property(node,"id");
  if (!check_id(node,id)) continue;
  if (!nodes.emplace(id,node).second) continue;
  definition.steps.emplace(id,Step{semantic(node,"endEvent"),{}});
  if (semantic(node,"startEvent")) {
   if (definition.initial.empty()) definition.initial=id;
   else reject(node,"multiple-start-events","The execution graph can have one start event");
  }
  for (auto* child=node->children; child; child=child->next) {
   if (child->type==XML_ELEMENT_NODE && !metadata(child) &&
       !semantic(child,"incoming") && !semantic(child,"outgoing"))
    reject(node,"unsupported-node-behavior","The execution graph cannot apply "+std::string(reinterpret_cast<const char*>(child->name)));
  }
  for (const auto* field:{"default","isForCompensation","operationRef","implementation"}) {
   auto value=property(node,field);
   if (!value.empty() && !(std::string(field)=="isForCompensation" && (value=="false" || value=="0")))
    reject(node,"unsupported-node-attribute","The execution graph cannot apply "+std::string(field));
  }
 }
 if (definition.initial.empty()) reject(process,"missing-start-event","An executable process requires a start event");
 if (nodes.size()>24) reject(process,"too-many-steps","The execution graph supports at most 24 steps");
 for (auto* flow=process->children; flow; flow=flow->next) {
  if (!semantic(flow,"sequenceFlow")) continue;
  const auto id=property(flow,"id"), from=trim_space(property(flow,"sourceRef")), to=trim_space(property(flow,"targetRef"));
  if (!check_id(flow,id)) continue;
  if (!nodes.count(from) || !nodes.count(to) || semantic(nodes.at(from),"endEvent") || semantic(nodes.at(to),"startEvent")) {
   reject(flow,"invalid-flow-endpoints","A sequence flow must connect executable steps within the entry process");
   continue;
  }
  for (auto* child=flow->children; child; child=child->next) {
   if (child->type==XML_ELEMENT_NODE && !metadata(child))
    reject(flow,"unsupported-flow-behavior","The execution graph cannot apply "+std::string(reinterpret_cast<const char*>(child->name)));
  }
  auto& steps=definition.steps.at(from).transitions;
  if (steps.size()>=24) reject(flow,"too-many-transitions","An execution step supports at most 24 transitions");
  else if (!steps.emplace(id,to).second) reject(flow,"duplicate-flow","A transition ID must be unique");
 }
 for (const auto& [id,step]:definition.steps)
  if (!step.terminal && step.transitions.empty()) reject(nodes.at(id),"missing-outgoing-flow","An executable non-terminal step needs an outgoing flow");
 if (result.diagnostics.empty()) {
  definition.validate();
  result.definition=std::move(definition);
 }
 return result;
}

std::map<std::string,std::string> BpmnBundle::source_documents() const {
 std::map<std::string,std::string> result;
 for(const auto& [name,source]:files_)result.emplace(name,source.source_bytes);
 return result;
}

std::map<std::string,std::string> BpmnBundle::xml_documents() const {
 std::map<std::string,std::string> result;
 for (const auto& [name,source]:files_) {
  xmlChar* raw=nullptr;
  int size=0;
  xmlDocDumpMemoryEnc(source.document.get(),&raw,&size,"UTF-8");
  const XmlString bytes(raw);
  if (!bytes || size<=0) throw std::runtime_error("Cannot serialize BPMN document "+name);
  result.emplace(name,std::string(reinterpret_cast<const char*>(bytes.get()),size));
 }
 return result;
}

void BpmnBundle::export_to(const fs::path& directory) const {
 const auto documents=xml_documents();
 if (!fs::create_directory(directory)) throw std::invalid_argument("BPMN export requires a new directory");
 std::vector<fs::path> created;
 try {
  for (const auto& [name,source]:documents) {
   const auto relative=fs::u8path(name);
   const auto parent=relative.parent_path();
   auto path=directory;
   for (const auto& part:parent) {
    path/=part;
    if (fs::create_directory(path)) created.push_back(path);
   }
   path/=relative.filename();
   if (fs::exists(path)) throw std::runtime_error("Conflicting BPMN export path: "+name);
   created.push_back(path);
   std::ofstream output(path,std::ios::binary);
   output.exceptions(std::ios::badbit | std::ios::failbit);
   output.write(source.data(),source.size());
   output.close();
  }
 } catch (...) {
  std::error_code ignored;
  for (auto path=created.rbegin(); path!=created.rend(); ++path) fs::remove(*path,ignored);
  fs::remove(directory,ignored);
  throw;
 }
}
}
