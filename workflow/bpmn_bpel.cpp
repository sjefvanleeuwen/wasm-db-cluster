#include "bpmn_bpel.hpp"
#include "bpmn_bpel_contract.hpp"
#include <deque>
#include <limits>
#include <libxml/xmlschemastypes.h>
#include <regex>
#include <set>

namespace raftdb::workflow::bpel {
namespace {
using namespace detail;

using NodeIndex = std::map<std::string,xmlNode*>;

struct Edge {
 std::string target;
 xmlNode* xml;
 xmlNode* condition;
};

struct Node {
 xmlNode* xml;
 std::vector<std::string> incoming;
 std::vector<Edge> outgoing;
};

enum class PayloadPort { message_input, message_output, fault_input };

bool gateway(xmlNode* node) {
 return is(node,"parallelGateway")||is(node,"exclusiveGateway")||
        is(node,"inclusiveGateway")||is(node,"eventBasedGateway");
}

std::string checked_id(xmlNode* node) {
 const auto id=attr(node,"id");
 if(!name(id))unsupported(node,"Expected an XML NCName ID");
 return id;
}

void index(NodeIndex& nodes,xmlNode* node) {
 const auto id=checked_id(node);
 if(!nodes.emplace(id,node).second)unsupported(node,"Duplicate ID");
}

void validate_ids(xmlNode* node,NodeIndex& ids) {
 if(!in(node,model))return;
 if(xmlHasProp(node,BAD_CAST "id"))index(ids,node);
 for(auto* child=node->children;child;child=child->next)validate_ids(child,ids);
}

std::string get_id(xmlNode* node,const std::string& value,const std::string& target) {
 const auto id=qname(node,value,target);
 if(id.first!=target)unsupported(node,"Reference must resolve in this BPMN document");
 return id.second;
}

xmlNode* referenced(xmlNode* from,const NodeIndex& map,const std::string& id,const char* expected) {
 const auto it=map.find(id);
 if(it==map.end()||!is(it->second,expected))unsupported(from,"Unresolved "+std::string(expected)+" "+id);
 return it->second;
}

void prop(xmlNode* node,const char* key,const std::string& value) {
 if(!xmlNewProp(node,BAD_CAST key,BAD_CAST value.c_str()))throw std::bad_alloc();
}

xmlNode* add(xmlNode* parent,const char* type,const std::string& text={}) {
 auto* node=xmlNewTextChild(parent,parent->ns,BAD_CAST type,text.empty()?nullptr:BAD_CAST text.c_str());
 if(!node)throw std::bad_alloc();
 return node;
}

std::string serialize(xmlDoc* document) {
 xmlChar* raw=nullptr;
 int length=0;
 xmlDocDumpFormatMemoryEnc(document,&raw,&length,"UTF-8",1);
 if(!raw)throw std::bad_alloc();
 const std::string output(reinterpret_cast<const char*>(raw),length);
 xmlFree(raw);
 return output;
}

class Names {
 std::set<std::string> names_;
public:
 std::string add(std::string value,const std::string& fallback) {
  if(!name(value)){
   std::string filtered;
   for(std::size_t offset=0;offset<value.size();){
    const auto lead=static_cast<unsigned char>(value[offset]);
    const auto width=lead<0x80?1u:lead<0xe0?2u:lead<0xf0?3u:4u;
    const auto part=value.substr(offset,width);
    offset+=width;
    if(name(filtered+part))filtered+=part;
   }
   value=filtered.empty()?fallback:std::move(filtered);
  }
  if(names_.insert(value).second)return value;
  for(std::size_t i=2;;++i){
   const auto alternative=value+"_"+std::to_string(i);
   if(names_.insert(alternative).second)return alternative;
  }
 }
};

class Translator {
 xml::Doc source_;
 xml::Doc result_;
 xmlNode* definitions_;
 xmlNode* collaboration_=nullptr;
 xmlNode* process_;
 xmlNode* root_;
 xmlNode* partners_;
 xmlNode* variables_;
 std::string target_;
 Contracts contracts_;
 Names activity_names_,variable_names_,partner_names_;
 std::map<std::string,std::string> prefixes_;
 NodeIndex root_ids_,data_;
 std::map<std::string,Node> graph_;
 std::map<std::string,std::string> aliases_,data_variables_;
 NodeIndex participants_;
 std::vector<xmlNode*> messages_;
 std::string owned_participant_;
 std::map<std::pair<std::string,QName>,std::string> partner_links_;
 std::set<std::string> emitted_;
 std::set<std::string> ready_data_;
 std::string start_;
 bool terminal_parallel_=false;

 struct CorrelationProperty {
  std::string name;
  std::map<std::string,xmlNode*> paths;
 };
 std::set<std::string> continuation_receives_;
 std::string set_name_,binding_namespace_;
 std::vector<CorrelationProperty> properties_;
 std::set<std::string> correlation_messages_;
 std::set<QName> mapped_correlation_types_;
 xml::Doc bindings_;
 xmlNode* binding_root_=nullptr;
 xmlNs* property_namespace_=nullptr;
 std::map<std::string,std::string> binding_prefixes_;

 static std::string xml_prefix(xmlNode* root,std::map<std::string,std::string>& prefixes,const QName& component) {
  const auto& ns=component.first;
  if(ns.empty())return component.second;
  auto it=prefixes.find(ns);
  if(it==prefixes.end()){
   const auto prefix="ns"+std::to_string(prefixes.size()+1);
   if(!xmlNewNs(root,BAD_CAST ns.c_str(),BAD_CAST prefix.c_str()))throw std::bad_alloc();
   it=prefixes.emplace(ns,prefix).first;
  }
  return it->second+":"+component.second;
 }

 std::string prefix(const QName& component) {
  return xml_prefix(root_,prefixes_,component);
 }

 std::string binding_prefix(const QName& component) {
  return xml_prefix(binding_root_,binding_prefixes_,component);
 }

 std::string activity_name(xmlNode* node) {
  return activity_names_.add(attr(node,"name"),checked_id(node));
 }

 std::string variable_name(std::string preferred,std::string fallback) {
  std::replace(preferred.begin(),preferred.end(),'.','_');
  std::replace(fallback.begin(),fallback.end(),'.','_');
  return variable_names_.add(std::move(preferred),fallback);
 }

 std::string element_ref(xmlNode* node,const std::string& value) const {
  return get_id(node,value,target_);
 }

 QName item_element(xmlNode* item,const char* property) const {
  auto* type=referenced(item,root_ids_,element_ref(item,attr(item,property)),"itemDefinition");
  const auto collection=attr(type,"isCollection");
  if(!collection.empty()&&collection!="false"&&collection!="0")unsupported(type,"Collection items are outside this profile");
  const auto element=qname(type,attr(type,"structureRef"));
  if(!contracts_.element_declared(element))unsupported(type,"Item structure must be a locally declared XML Schema element");
  return element;
 }

 void read_root() {
  if(!in(definitions_,model)||!is(definitions_,"definitions")||target_.empty())
   unsupported(definitions_,"Expected BPMN definitions with a target namespace");
  NodeIndex ids;
  validate_ids(definitions_,ids);
  if(children(definitions_,model,"process").size()!=1)unsupported(definitions_,"Expected exactly one BPMN process");
  process_=one(definitions_,model,"process");
  checked_id(process_);
  if(attr(process_,"isExecutable")!="true"&&attr(process_,"isExecutable")!="1")unsupported(process_,"Process must be executable");
  collaboration_=one(definitions_,model,"collaboration");
  element_kinds(collaboration_,model,{"documentation","participant","messageFlow","conversation","conversationLink"});
  for(auto* participant:children(collaboration_,model,"participant")){
   element_kinds(participant,model,{"documentation","interfaceRef"});
   index(participants_,participant);
   const auto ref=attr(participant,"processRef");
   if(ref.empty())continue;
   if(!owned_participant_.empty()||element_ref(participant,ref)!=attr(process_,"id"))
    unsupported(participant,"Expected one pool for the mapped process");
   owned_participant_=attr(participant,"id");
  }
  if(owned_participant_.empty())unsupported(collaboration_,"The process needs a participant");
  messages_=children(collaboration_,model,"messageFlow");
  for(auto* node=definitions_->children;node;node=node->next){
   if(node->type!=XML_ELEMENT_NODE)continue;
   if(!in(node,model)){
    if(in(node,"http://www.omg.org/spec/BPMN/20100524/DI")&&is(node,"BPMNDiagram"))continue;
    unsupported(node,"Unsupported BPMN definitions child");
   }
   const std::string_view kind=tag(node);
   if(kind=="message"||kind=="itemDefinition"||kind=="interface"||kind=="correlationProperty"||kind=="error")index(root_ids_,node);
   else if(kind!="documentation"&&kind!="process"&&kind!="collaboration"&&kind!="import")
    unsupported(node,"Unsupported BPMN definitions child");
   if(kind=="interface")for(auto* op:children(node,model,"operation"))index(root_ids_,op);
  }
 }

 void read_graph() {
  NodeIndex flow_ids;
  std::size_t ends=0,terminate_ends=0,none_ends=0;
  for(auto* element=process_->children;element;element=element->next){
   if(element->type!=XML_ELEMENT_NODE)continue;
   if(!in(element,model))unsupported(element,"Unsupported process extension");
   if(is(element,"documentation")||is(element,"laneSet")||is(element,"textAnnotation")||is(element,"association"))continue;
   if(is(element,"sequenceFlow")){
    index(flow_ids,element);
    continue;
   }
   const auto id=checked_id(element);
   if(is(element,"dataObject")||is(element,"dataObjectReference")){
    element_kinds(element,model,{"documentation"});
    index(data_,element);
    continue;
   }
   if(is(element,"startEvent")){
    if(!start_.empty())unsupported(element,"Only one Message Start Event is supported");
    start_=id;
   }else if(is(element,"endEvent")){
    ++ends;
    if(one(element,model,"terminateEventDefinition",false))++terminate_ends;
    bool none=true;
    for(auto* child=element->children;child;child=child->next){
     if(child->type==XML_ELEMENT_NODE&&(!in(child,model)||(!is(child,"documentation")&&!is(child,"incoming"))))none=false;
    }
    if(none)++none_ends;
   }
   else if(!is(element,"task")&&!is(element,"sendTask")&&!is(element,"receiveTask")&&!is(element,"serviceTask")&&
           !is(element,"intermediateCatchEvent")&&!is(element,"intermediateThrowEvent")&&!gateway(element))
    unsupported(element,"Flow node is outside this BPEL profile");
   if(!graph_.emplace(id,Node{element,{},{}}).second)unsupported(element,"Duplicate flow node");
  }
  terminal_parallel_=ends==2&&terminate_ends==1&&none_ends==1;
  if(start_.empty()||(ends!=1&&!terminal_parallel_)||graph_.size()>256||flow_ids.size()>512)
   unsupported(process_,"Expected one start and one end or a terminal parallel fork within the mapping limits");

  // Source document order controls deterministic branch emission.
  for(auto* flow:children(process_,model,"sequenceFlow")){
   element_kinds(flow,model,{"documentation","conditionExpression"});
   if(attr(flow,"isImmediate")=="false"||attr(flow,"isImmediate")=="0")unsupported(flow,"Deferred flow is unsupported");
   const auto from=attr(flow,"sourceRef"),to=attr(flow,"targetRef");
   if(!graph_.count(from)||!graph_.count(to))unsupported(flow,"Unknown sequence flow endpoint");
   auto& source=graph_.at(from);
   auto* condition=one(flow,model,"conditionExpression",false);
   if(condition&&!is(source.xml,"exclusiveGateway")&&!is(source.xml,"inclusiveGateway"))unsupported(flow,"Conditions require an exclusive or inclusive split");
   source.outgoing.push_back({to,flow,condition});
   graph_.at(to).incoming.push_back(from);
  }
  for(const auto& entry:graph_){
   const auto& node=entry.second;
   if(is(node.xml,"startEvent")){
    if(!node.incoming.empty()||node.outgoing.size()!=1)unsupported(node.xml,"Invalid start degree");
   }else if(is(node.xml,"endEvent")){
    if(node.incoming.size()!=1||!node.outgoing.empty())unsupported(node.xml,"Invalid end degree");
   }else if(is(node.xml,"eventBasedGateway")){
    const auto direction=attr(node.xml,"gatewayDirection"),type=attr(node.xml,"eventGatewayType");
    const auto instantiate=attr(node.xml,"instantiate");
    if(node.incoming.size()!=1||node.outgoing.size()<2||
       (!direction.empty()&&direction!="Unspecified"&&direction!="Diverging")||
       (!type.empty()&&type!="Exclusive")||(!instantiate.empty()&&instantiate!="false"&&instantiate!="0")||
       !attr(node.xml,"default").empty())
     unsupported(node.xml,"Expected a non-instantiating exclusive event split with at least two branches");
   }else if(gateway(node.xml)){
    const auto& direction=attr(node.xml,"gatewayDirection");
    const bool fork=node.incoming.size()==1&&node.outgoing.size()>1;
    const bool join=node.incoming.size()>1&&node.outgoing.size()==1;
    if((!fork&&!join)||(!direction.empty()&&direction!="Unspecified"&&direction!=(fork?"Diverging":"Converging")))
     unsupported(node.xml,is(node.xml,"parallelGateway")?"Expected a parallel split or merge":"Expected an exclusive split or merge");
    if(join&&(!attr(node.xml,"default").empty()||node.outgoing.front().condition))
     unsupported(node.xml,"A join cannot select a default or conditional branch");
   }else if(node.incoming.size()!=1||node.outgoing.size()!=1)unsupported(node.xml,"Expected a single input and output");
  }
 }

 void read_correlation() {
  auto* conversation=one(collaboration_,model,"conversation",false);
  const auto links=children(collaboration_,model,"conversationLink");
  if(!conversation){
   if(!links.empty())unsupported(collaboration_,"Conversation links require a local conversation");
   return;
  }
  element_kinds(conversation,model,{"documentation","participantRef","messageFlowRef","correlationKey"});
  std::set<std::string> members;
  for(auto* ref:children(conversation,model,"participantRef")){
   const auto id=element_ref(ref,content(ref));
   if(!participants_.count(id)||!members.insert(id).second)unsupported(ref,"Expected a unique local conversation participant");
  }
  if(members.size()!=2||!members.count(owned_participant_))unsupported(conversation,"Expected two participants including the mapped process");
  std::set<std::string> linked;
  for(auto* link:links){
   element_kinds(link,model,{"documentation"});
   const auto source=element_ref(link,attr(link,"sourceRef"));
   if(element_ref(link,attr(link,"targetRef"))!=checked_id(conversation)||!members.count(source)||!linked.insert(source).second)
    unsupported(link,"Invalid correlation conversation link");
  }
  const auto message_refs=children(conversation,model,"messageFlowRef");
  if(message_refs.size()<2)unsupported(conversation,"Expected the start and one subsequent receive in the conversation");
  if(message_refs.size()>9)unsupported(conversation,"Expected no more than eight subsequent receives in the conversation");
  NodeIndex flow_ids;
  for(auto* flow:messages_)index(flow_ids,flow);
  std::set<std::string> targets;
  for(auto* ref:message_refs){
   const auto id=element_ref(ref,content(ref));
   auto* flow=referenced(ref,flow_ids,id,"messageFlow");
   const auto sender=element_ref(flow,attr(flow,"sourceRef"));
   const auto target=element_ref(flow,attr(flow,"targetRef"));
   const auto message=element_ref(flow,attr(flow,"messageRef"));
   if(!members.count(sender)||sender==owned_participant_||!graph_.count(target)||!targets.insert(target).second)
    unsupported(flow,"Expected two addressed incoming messages from the conversation participant");
   if(!correlation_messages_.insert(message).second)unsupported(flow,"The two conversation messages need distinct declarations");
   if(target!=start_){
    auto* receiver=graph_.at(target).xml;
    const bool message_catch=is(receiver,"intermediateCatchEvent")&&one(receiver,model,"messageEventDefinition",false);
    if((!message_catch&&!is(receiver,"receiveTask"))||!continuation_receives_.insert(target).second)
     unsupported(flow,"Expected unique Message Catch or Receive Task targets after the Message Start");
   }
  }
  auto* key=one(conversation,model,"correlationKey");
  element_kinds(key,model,{"documentation","correlationPropertyRef"});
  set_name_=checked_id(key);
  const auto property_refs=children(key,model,"correlationPropertyRef");
  if(property_refs.empty()||property_refs.size()>8)unsupported(key,"Expected one to eight string correlation properties");
  std::set<std::string> ids;
  for(auto* ref:property_refs){
   const auto id=element_ref(ref,content(ref));
   if(!ids.insert(id).second)unsupported(ref,"Duplicate correlation property");
   auto* property=referenced(ref,root_ids_,id,"correlationProperty");
   if(qname(property,attr(property,"type"))!=QName{schema,"string"})unsupported(property,"Expected an XML Schema string correlation property");
   element_kinds(property,model,{"documentation","correlationPropertyRetrievalExpression"});
   CorrelationProperty output{id,{}};
   for(auto* retrieval:children(property,model,"correlationPropertyRetrievalExpression")){
    element_kinds(retrieval,model,{"documentation","messagePath"});
    const auto message=element_ref(retrieval,attr(retrieval,"messageRef"));
    if(!correlation_messages_.count(message)||!output.paths.emplace(message,one(retrieval,model,"messagePath")).second)
     unsupported(retrieval,"Expected exactly one path for each conversation message");
   }
   if(output.paths.size()!=correlation_messages_.size())unsupported(property,"Missing correlation path for a conversation message");
   properties_.push_back(std::move(output));
  }
 }

 void declare_correlation(const std::string& location) {
  if(set_name_.empty())return;
  const auto file=fs::u8path(location);
  if(file.extension()!=".wsdl"||!name(file.stem().u8string())||file.has_parent_path()||file.has_root_path())
   unsupported(collaboration_,"Correlated process requires a local WSDL output filename via --bindings");
  binding_namespace_=target_+"/correlation/"+set_name_;
  bindings_.reset(xmlNewDoc(BAD_CAST "1.0"));
  if(!bindings_)throw std::bad_alloc();
  binding_root_=xmlNewDocNode(bindings_.get(),nullptr,BAD_CAST "definitions",nullptr);
  if(!binding_root_)throw std::bad_alloc();
  xmlDocSetRootElement(bindings_.get(),binding_root_);
  auto* wsdl_ns=xmlNewNs(binding_root_,BAD_CAST wsdl,BAD_CAST "wsdl");
  property_namespace_=xmlNewNs(binding_root_,BAD_CAST varprop,BAD_CAST "vprop");
  if(!wsdl_ns||!property_namespace_)throw std::bad_alloc();
  xmlSetNs(binding_root_,wsdl_ns);
  prop(binding_root_,"targetNamespace",binding_namespace_);
  contracts_.imports([&](const std::string& ns,const std::string& imported_location){
   if(ns==binding_namespace_||imported_location==location)unsupported(collaboration_,"Correlation WSDL would conflict with an imported contract");
   auto* imported=add(binding_root_,"import");
   prop(imported,"namespace",ns);
   prop(imported,"location",imported_location);
  });
  for(const auto& property:properties_){
   auto* definition=add(binding_root_,"property");
   xmlSetNs(definition,property_namespace_);
   prop(definition,"name",property.name);
   prop(definition,"type",binding_prefix({schema,"string"}));
  }
  auto* imported=add(root_,"import");
  prop(imported,"namespace",binding_namespace_);
  prop(imported,"location",location);
  prop(imported,"importType",wsdl);
 }

 void declare_correlation_set() {
  if(set_name_.empty())return;
  std::string names;
  for(const auto& property:properties_){
   if(!names.empty())names+=' ';
   names+=prefix({binding_namespace_,property.name});
  }
  auto* set=add(add(root_,"correlationSets"),"correlationSet");
  prop(set,"name",set_name_);
  prop(set,"properties",names);
 }

 void declare_data() {
  for(const auto& [id,node]:data_){
   if(is(node,"dataObjectReference")){
    aliases_.emplace(id,element_ref(node,attr(node,"dataObjectRef")));
    continue;
   }
   const auto variable=variable_name(attr(node,"name"),id);
   auto* declaration=add(variables_,"variable");
   prop(declaration,"name",variable);
   prop(declaration,"element",prefix(item_element(node,"itemSubjectRef")));
   data_variables_[id]=variable;
  }
  for(const auto& [id,target]:aliases_){
   if(!data_variables_.count(target))unsupported(data_.at(id),"Unresolved data object reference");
  }
 }

 bool implements(xmlNode* participant,xmlNode* interface) const {
  for(auto* link:children(participant,model,"interfaceRef")){
   if(element_ref(link,content(link))==attr(interface,"id"))return true;
  }
  return false;
 }

 std::string message_participant(xmlNode* node,const std::string& message,bool receiving) const {
  std::string external;
  for(auto* flow:messages_){
   const auto source=element_ref(flow,attr(flow,"sourceRef"));
   const auto destination=element_ref(flow,attr(flow,"targetRef"));
   if((receiving?destination:source)!=attr(node,"id"))continue;
   if(!external.empty())unsupported(node,"Expected one addressed message flow");
   const auto ref=attr(flow,"messageRef");
   if(!ref.empty()&&element_ref(flow,ref)!=message)unsupported(flow,"Message flow does not match the operation");
   external=receiving?source:destination;
  }
  if(external.empty()||external==owned_participant_||!participants_.count(external))
   unsupported(node,"Expected a message flow to an external participant");
  return external;
 }

 std::string partner(xmlNode* node,xmlNode* interface,const QName& port,const std::string& message,bool receiving,
                     const std::string& response={}) {
  const auto external=message_participant(node,message,receiving);
  if(!response.empty()&&message_participant(node,response,true)!=external)
   unsupported(node,"The service response must come from the request participant");
  const auto& participant=receiving?owned_participant_:external;
  const auto found=participants_.find(participant);
  if(found==participants_.end()||!implements(found->second,interface))
   unsupported(node,"The participant must declare the operation interface");
  const auto key=std::make_pair(participant,port);
  const auto known=partner_links_.find(key);
  if(known!=partner_links_.end())return known->second;
  const auto role=contracts_.role(port);
  const auto id=partner_names_.add(participant+"_"+port.second,"partner");
  auto* link=add(partners_,"partnerLink");
  prop(link,"name",id);
  prop(link,"partnerLinkType",prefix(role.type));
  prop(link,receiving?"myRole":"partnerRole",role.name);
  partner_links_.emplace(key,id);
  return id;
 }

 std::string data_binding(xmlNode* owner,xmlNode* direction,xmlNode* port,const QName& element,PayloadPort use) {
  const bool receiving=use==PayloadPort::message_output, fault=use==PayloadPort::fault_input;
  const auto sources=children(direction,model,"sourceRef");
  if(sources.size()!=1)unsupported(direction,fault?"Expected one whole-element fault data source":"Expected one whole-message data source");
  const auto source=element_ref(sources.front(),content(sources.front()));
  auto* target=one(direction,model,"targetRef");
  const auto destination=element_ref(target,content(target));
  element_kinds(direction,model,{"documentation","sourceRef","targetRef"});
  if((receiving?source:destination)!=checked_id(port))
   unsupported(direction,fault?"Data association must name the fault input":"Data association must name the message port");
  auto data=receiving?destination:source;
  const auto alias=aliases_.find(data);
  if(alias!=aliases_.end())data=alias->second;
  if(!data_variables_.count(data))
   unsupported(owner,fault?"Unresolved fault data object":"Unresolved whole-message data object");
  auto* object=data_.at(data);
  if(fault){
   element_kinds(port,model,{"documentation"});
   for(auto* item:{port,object}){
    const auto collection=attr(item,"isCollection");
    if(!collection.empty()&&collection!="false"&&collection!="0")
     unsupported(item,"Collection fault data is outside this BPEL profile");
   }
  }
  if(item_element(port,"itemSubjectRef")!=element||item_element(object,"itemSubjectRef")!=element)
   unsupported(direction,fault?"Data object and input types must match the Error's XML element":
                               "Data object and port types must match the WSDL message part");
  if(receiving)ready_data_.insert(data);
  else if(!ready_data_.count(data))
   unsupported(direction,fault?"A prior activity must initialize the fault input":"A prior activity must initialize the message input");
  return data_variables_.at(data);
 }

 static void copy(xmlNode* sequence,const std::string& source,const std::string& target,
                  const std::string& part,bool receiving) {
  auto* assign=add(sequence,"assign");
  auto* copy=add(assign,"copy");
  auto* from=add(copy,"from");
  prop(from,"variable",source);
  auto* to=add(copy,"to");
  prop(to,"variable",target);
  prop(receiving?from:to,"part",part);
 }

 std::string message_id(xmlNode* operation,const char* direction,const Message& wmessage) const {
  auto* reference=one(operation,model,direction);
  const auto id=element_ref(reference,content(reference));
  auto* declaration=referenced(reference,root_ids_,id,"message");
  if(item_element(declaration,"itemRef")!=wmessage.element)unsupported(declaration,"Message type does not match the WSDL message");
  return id;
 }

 std::string payload_port_binding(xmlNode* owner,xmlNode* io,const QName& element,PayloadPort use) {
  const bool receiving=use==PayloadPort::message_output;
  auto* port=one(io,model,receiving?"dataOutput":"dataInput");
  auto* set=one(io,model,receiving?"outputSet":"inputSet");
  const auto* ref_kind=receiving?"dataOutputRefs":"dataInputRefs";
  element_kinds(set,model,{"documentation",ref_kind});
  auto* ref=one(set,model,ref_kind);
  if(element_ref(ref,content(ref))!=checked_id(port))
   unsupported(set,use==PayloadPort::fault_input?"Expected the single fault input":"Expected the single whole-message data port");
  auto* link=one(owner,model,receiving?"dataOutputAssociation":"dataInputAssociation");
  return data_binding(owner,link,port,element,use);
 }

 std::string message_variable(xmlNode* owner,const Message& message,const char* suffix) {
  const auto variable=variable_name(attr(owner,"id")+suffix,"message");
  auto* declaration=add(variables_,"variable");
  prop(declaration,"name",variable);
  prop(declaration,"messageType",prefix(message.message));
  return variable;
 }

 xmlNode* emit_message(xmlNode* owner,xmlNode* parent,xmlNode* event,bool receiving,bool picked=false) {
  const bool service=is(owner,"serviceTask");
  auto* binding=event?event:owner;
  if(event)element_kinds(event,model,{"documentation","operationRef"});
  const auto operation_ref=event?content(one(event,model,"operationRef")):attr(owner,"operationRef");
  auto* operation=referenced(binding,root_ids_,element_ref(binding,operation_ref),"operation");
  auto* interface=operation->parent;
  if(!in(interface,model)||!is(interface,"interface"))unsupported(operation,"Operation must belong to a BPMN interface");
  if(service)element_kinds(operation,model,{"documentation","inMessageRef","outMessageRef"});
  else element_kinds(operation,model,{"documentation","inMessageRef"});
  const auto port=qname(interface,attr(interface,"implementationRef"));
  auto method=attr(operation,"name");
  const auto implementation=attr(operation,"implementationRef");
  if(!implementation.empty()){
   const auto impl=qname(operation,implementation);
   if(impl.first!=port.first)unsupported(operation,"Operation implementation must belong to the imported WSDL port");
   method=impl.second;
  }
  if(!name(method))unsupported(operation,"Expected a WSDL operation name");
  const auto ws=contracts_.operation(port,method);
  if(service&&!ws.output)unsupported(operation,"A Service Task requires a request-response operation");
  if(!service&&ws.output)unsupported(operation,"This message requires a one-way operation");
  const auto inbound=message_id(operation,"inMessageRef",ws.input);
  const auto response=service?message_id(operation,"outMessageRef",*ws.output):std::string{};
  const auto message_attr=attr(binding,"messageRef");
  if((receiving||event||!message_attr.empty())&&element_ref(binding,message_attr)!=inbound)
   unsupported(binding,"Message does not match the BPMN operation input");
  const auto partner_id=partner(owner,interface,ws.port,inbound,receiving,response);

  auto* io=event?owner:one(owner,model,"ioSpecification");
  if(service)element_kinds(io,model,{"documentation","dataInput","dataOutput","inputSet","outputSet"});
  else if(!event&&receiving){
   element_kinds(io,model,{"documentation","dataOutput","inputSet","outputSet"});
   element_kinds(one(io,model,"inputSet"),model,{"documentation"});
  }else if(!event)element_kinds(io,model,{"documentation","dataInput","inputSet","outputSet"});
  const auto data=payload_port_binding(owner,io,ws.input.element,
                                       receiving?PayloadPort::message_output:PayloadPort::message_input);
  const auto variable=message_variable(owner,ws.input,"_message");
  if(!receiving)copy(parent,data,variable,ws.input.part,false);
  auto* activity=add(parent,picked?"onMessage":receiving?"receive":"invoke");
  if(!picked)prop(activity,"name",activity_name(owner));
  prop(activity,"partnerLink",partner_id);
  prop(activity,"portType",prefix(ws.port));
  prop(activity,"operation",method);
  prop(activity,receiving?"variable":"inputVariable",variable);
  auto* continuation=parent;
  if(receiving){
   const auto instantiating=is(owner,"startEvent");
   if(!picked)prop(activity,"createInstance",instantiating?"yes":"no");
   correlate(activity,owner,ws.input,inbound,instantiating);
   if(picked)continuation=add(activity,"sequence");
   copy(continuation,variable,data,ws.input.part,true);
  }else if(service){
   const auto output=payload_port_binding(owner,io,ws.output->element,PayloadPort::message_output);
   const auto result=message_variable(owner,*ws.output,"_response");
   prop(activity,"outputVariable",result);
   copy(parent,result,output,ws.output->part,true);
  }
  return continuation;
 }

 std::string xpath(xmlNode* expression) const {
  element_kinds(expression,model,{});
  auto language=attr(expression,"language");
  if(language.empty())language=attr(definitions_,"expressionLanguage");
  if(!language.empty()&&language!="http://www.w3.org/1999/XPath")unsupported(expression,"Expected XPath 1.0");
  return content(expression);
 }

 void correlate(xmlNode* activity,xmlNode* owner,const Message& message,const std::string& id,bool start) {
  if(start&&set_name_.empty())return;
  if(set_name_.empty()||(!start&&!continuation_receives_.count(checked_id(owner))))
   unsupported(owner,"A non-instantiating receive requires the mapped BPMN correlation conversation");
  if(!mapped_correlation_types_.insert(message.message).second)
   unsupported(owner,"The conversation requires separate WSDL message types");
  for(const auto& property:properties_){
   const auto path=property.paths.find(id);
   if(path==property.paths.end())unsupported(owner,"Message is missing from the correlation key");
   const auto query=trim(xpath(path->second));
   if(query.size()>256||xmlValidateQName(BAD_CAST query.c_str(),0)!=0)
    unsupported(path->second,"Correlation XPath must select one named child element");
   const auto member=query.find(':')==std::string::npos?QName{"",query}:qname(path->second,query);
   if(!contracts_.string_member(message.element,member))
    unsupported(path->second,"Correlation XPath must select an exactly-one, non-null XML Schema string child");
   auto* alias=add(binding_root_,"propertyAlias");
   xmlSetNs(alias,property_namespace_);
   prop(alias,"propertyName",binding_prefix({binding_namespace_,property.name}));
   prop(alias,"messageType",binding_prefix(message.message));
   prop(alias,"part",message.part);
   add(alias,"query",binding_prefix(member));
  }
  auto* correlation=add(add(activity,"correlations"),"correlation");
  prop(correlation,"set",set_name_);
  prop(correlation,"initiate",start?"yes":"no");
 }

 void emit_timer(xmlNode* node,xmlNode* parent,bool alarm=false) {
  element_kinds(node,model,{"documentation","incoming","outgoing","timerEventDefinition"});
  auto* timer=one(node,model,"timerEventDefinition");
  element_kinds(timer,model,{"documentation","timeDuration","timeDate","timeCycle"});
  auto* duration=one(timer,model,"timeDuration",false);
  auto* date=one(timer,model,"timeDate",false);
  auto* cycle=one(timer,model,"timeCycle",false);
  const int timer_forms=(duration?1:0)+(date?1:0)+(cycle?1:0);
  if(timer_forms!=1)unsupported(timer,"Expected exactly one duration, absolute date, or single cycle timer");
  auto* expression=duration?duration:cycle?cycle:date;
  auto value=trim(xpath(expression));
  if(value.size()>1&&(value.front()=='\''||value.front()=='"')&&value.back()==value.front())
   value=value.substr(1,value.size()-2);
  static const std::regex day_time(R"(P(?:[0-9]+D)?(?:T(?:[0-9]+H)?(?:[0-9]+M)?(?:[0-9]+(?:\.[0-9]+)?S)?)?)");
  static const std::regex zoned_date(R"([0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]+)?(?:Z|[+-][0-9]{2}:[0-9]{2}))");
  static const std::regex single_cycle(R"(R1/(P(?:[0-9]+D)?(?:T(?:[0-9]+H)?(?:[0-9]+M)?(?:[0-9]+(?:\.[0-9]+)?S)?)?))");
  if(cycle){
   std::smatch match;
   if(!std::regex_match(value,match,single_cycle))
    unsupported(expression,"Expected one literal ISO 8601 cycle in the form R1/duration");
   value=match[1].str();
  }
  const bool duration_wait=duration||cycle;
  auto* type=xmlSchemaGetBuiltInType(duration_wait?XML_SCHEMAS_DURATION:XML_SCHEMAS_DATETIME);
  if(value.size()>64||!std::regex_match(value,duration_wait?day_time:zoned_date)||
     !type||xmlSchemaValidatePredefinedType(type,BAD_CAST value.c_str(),nullptr)!=0)
   unsupported(expression,duration_wait?"Expected a literal ISO 8601 day/time duration":"Expected a literal timezone-qualified ISO 8601 timestamp");
  auto* wait=alarm?parent:add(parent,"wait");
  if(!alarm)prop(wait,"name",activity_name(node));
  add(wait,duration_wait?"for":"until","'"+value+"'");
 }

 void forbid_end_message(xmlNode* node,const std::string& diagnostic) const {
  const auto id=checked_id(node);
  for(auto* flow:messages_){
   if(element_ref(flow,attr(flow,"sourceRef"))==id||element_ref(flow,attr(flow,"targetRef"))==id)
    unsupported(flow,diagnostic);
  }
 }

 void emit_error_throw(xmlNode* node,xmlNode* definition,xmlNode* parent,bool end_event) {
  element_kinds(definition,model,{"documentation"});
  const auto reference=attr(definition,"errorRef");
  if(reference.empty())unsupported(definition,end_event?"Error End requires an explicit Error reference":"Error Intermediate Throw requires an explicit Error reference");
  auto* error=referenced(definition,root_ids_,element_ref(definition,reference),"error");
  element_kinds(error,model,{"documentation"});
  std::string payload;
  if(attr(error,"structureRef").empty()){
   if(end_event)element_kinds(node,model,{"documentation","incoming","errorEventDefinition"});
   else element_kinds(node,model,{"documentation","incoming","outgoing","errorEventDefinition"});
  }else{
   if(end_event)element_kinds(node,model,{"documentation","incoming","dataInput","dataInputAssociation","inputSet","errorEventDefinition"});
   else element_kinds(node,model,{"documentation","incoming","outgoing","dataInput","dataInputAssociation","inputSet","errorEventDefinition"});
   const auto type=item_element(error,"structureRef");
   payload=payload_port_binding(node,node,type,PayloadPort::fault_input);
  }
  const auto code=attr(error,"errorCode");
  if(!name(code))unsupported(definition,end_event?"Error End requires an Error code that is an XML NCName":"Error Intermediate Throw requires an Error code that is an XML NCName");
  forbid_end_message(node,end_event?"An Error End cannot send or receive a message":"An Error Intermediate Throw cannot send or receive a message");
  auto* activity=add(parent,"throw");
  prop(activity,"name",activity_name(node));
  prop(activity,"faultName",prefix({target_,code}));
  if(!payload.empty())prop(activity,"faultVariable",payload);
 }

 void emit_error_end(xmlNode* node,xmlNode* definition,xmlNode* parent) {
  emit_error_throw(node,definition,parent,true);
 }
 xmlNode* receive_event(xmlNode* node) {
  const auto parallel=attr(node,"parallelMultiple");
  if(!parallel.empty()&&parallel!="false"&&parallel!="0")unsupported(node,"Parallel multiple events are outside this profile");
  element_kinds(node,model,{"documentation","incoming","outgoing","messageEventDefinition",
                             "dataOutput","dataOutputAssociation","outputSet"});
  return one(node,model,"messageEventDefinition");
 }

 void leaf(xmlNode* node,xmlNode* parent) {
  const auto compensation=attr(node,"isForCompensation");
  if(compensation=="true"||compensation=="1")unsupported(node,"Compensation activities are outside this profile");
  if(is(node,"startEvent")||(is(node,"intermediateCatchEvent")&&one(node,model,"messageEventDefinition",false))){
   emit_message(node,parent,receive_event(node),true);
  }else if(is(node,"endEvent")&&one(node,model,"messageEventDefinition",false)){
   element_kinds(node,model,{"documentation","incoming","messageEventDefinition",
                              "dataInput","dataInputAssociation","inputSet"});
   emit_message(node,parent,one(node,model,"messageEventDefinition"),false);
  }else if(is(node,"intermediateThrowEvent")&&one(node,model,"messageEventDefinition",false)){
   element_kinds(node,model,{"documentation","incoming","outgoing","messageEventDefinition",
                              "dataInput","dataInputAssociation","inputSet"});
   emit_message(node,parent,one(node,model,"messageEventDefinition"),false);
  }else if(is(node,"intermediateThrowEvent")&&one(node,model,"errorEventDefinition",false)){
   emit_error_throw(node,one(node,model,"errorEventDefinition"),parent,false);
  }else if(auto* error=is(node,"endEvent")?one(node,model,"errorEventDefinition",false):nullptr){
   emit_error_end(node,error,parent);
  }else if(auto* terminate=is(node,"endEvent")?one(node,model,"terminateEventDefinition",false):nullptr){
   element_kinds(node,model,{"documentation","incoming","terminateEventDefinition"});
   element_kinds(terminate,model,{"documentation"});
   forbid_end_message(node,"A Terminate End cannot send or receive a message");
   prop(add(parent,"exit"),"name",activity_name(node));
  }else if(is(node,"receiveTask")){
   const auto technology=attr(node,"implementation");
   if(!technology.empty()&&technology!="##WebService")unsupported(node,"Message tasks require the WSDL implementation");
   const auto instantiate=attr(node,"instantiate");
   if(!instantiate.empty()&&instantiate!="false"&&instantiate!="0")unsupported(node,"Only non-instantiating Receive Tasks are supported");
   element_kinds(node,model,{"documentation","incoming","outgoing","ioSpecification","dataOutputAssociation","standardLoopCharacteristics","multiInstanceLoopCharacteristics"});
   emit_message(node,parent,nullptr,true);
  }else if(is(node,"sendTask")||is(node,"serviceTask")){
   const auto technology=attr(node,"implementation");
   if(!technology.empty()&&technology!="##WebService")unsupported(node,"Message tasks require the WSDL implementation");
   if(is(node,"serviceTask"))
    element_kinds(node,model,{"documentation","incoming","outgoing","ioSpecification","dataInputAssociation","dataOutputAssociation","standardLoopCharacteristics","multiInstanceLoopCharacteristics"});
   else element_kinds(node,model,{"documentation","incoming","outgoing","ioSpecification","dataInputAssociation","standardLoopCharacteristics","multiInstanceLoopCharacteristics"});
   emit_message(node,parent,nullptr,false);
  }else if(is(node,"intermediateCatchEvent")){
   emit_timer(node,parent);
  }else{
   element_kinds(node,model,{"documentation","incoming","outgoing","standardLoopCharacteristics","multiInstanceLoopCharacteristics"});
   prop(add(parent,"empty"),"name",activity_name(node));
  }
 }

 std::map<std::string,std::size_t> distances(const std::string& start) const {
  std::deque<std::string> pending{start};
  std::map<std::string,std::size_t> found{{start,0}};
  while(!pending.empty()){
   const auto current=std::move(pending.front());
   pending.pop_front();
   for(const auto& edge:graph_.at(current).outgoing){
    if(found.emplace(edge.target,found.at(current)+1).second)pending.push_back(edge.target);
   }
  }
  return found;
 }

 std::string paired_merge(const Node& split) const {
  std::vector<std::map<std::string,std::size_t>> branches;
  for(const auto& edge:split.outgoing)branches.push_back(distances(edge.target));
  std::string best;
  const auto merge_kind=is(split.xml,"eventBasedGateway")?"exclusiveGateway":tag(split.xml);
  std::size_t score=std::numeric_limits<std::size_t>::max();
  for(const auto& [id,node]:graph_){
   if(!is(node.xml,merge_kind)||node.incoming.size()!=branches.size()||node.outgoing.size()!=1)continue;
   std::size_t total=0;
   bool shared=true;
   for(const auto& branch:branches){
    const auto distance=branch.find(id);
    if(distance==branch.end()){shared=false;break;}
    total+=distance->second;
   }
   if(shared&&total<score){score=total;best=id;}
  }
  return best;
 }

 std::string condition(xmlNode* expression) const {
  const auto text=xpath(expression);
  static const std::regex comparison(R"xpath(\s*getDataObject\s*\(\s*(?:'([^']*)'|"([^"]*)")\s*\)\s*(!?=)\s*('[^']*'|"[^"]*")\s*)xpath");
  std::smatch parsed;
  if(text.size()>1024||!std::regex_match(text,parsed,comparison))
   unsupported(expression,"Expected getDataObject with one literal name compared to one string literal");
  const auto named=parsed[1].matched?parsed[1].str():parsed[2].str();
  std::string id;
  for(const auto& [key,node]:data_){
   if(!is(node,"dataObject")||named.empty()||named!=attr(node,"name"))continue;
   if(!id.empty())unsupported(expression,"Ambiguous XPath data object "+named);
   id=key;
  }
  if(!ready_data_.count(id))unsupported(expression,"A prior activity must initialize the XPath data object");
  return "$"+data_variables_.at(id)+" "+parsed[3].str()+" "+parsed[4].str();
 }

 void emit_exclusive(const Node& node,const std::string& join,xmlNode* parent) {
  auto* decision=add(parent,"if");
  prop(decision,"name",activity_name(node.xml));
  const auto default_id=attr(node.xml,"default");
  const Edge* otherwise=nullptr;
  bool first=true;
  for(const auto& edge:node.outgoing){
   if(attr(edge.xml,"id")==default_id){
    if(edge.condition)unsupported(edge.xml,"The default flow cannot have a condition");
    otherwise=&edge;
    continue;
   }
   if(!edge.condition)unsupported(edge.xml,"Expected an exclusive branch condition");
   auto* branch=first?decision:add(decision,"elseif");
   add(branch,"condition",condition(edge.condition));
   region(edge.target,join,branch);
   first=false;
  }
  if(!otherwise)unsupported(node.xml,"The exclusive split requires an explicit default flow");
  region(otherwise->target,join,add(decision,"else"));
 }

 void validate_inclusive_path(std::string current,const std::string& join) {
  std::set<std::string> visited;
  while(current!=join){
   if(!visited.insert(current).second)
    unsupported(graph_.at(current).xml,"Loops inside an inclusive branch are outside this profile");
   const auto& path_node=graph_.at(current);
   if(!is(path_node.xml,"task")&&!is(path_node.xml,"sendTask"))
    unsupported(path_node.xml,"Inclusive branches support only abstract Tasks and one-way Send Tasks");
   if(one(path_node.xml,model,"standardLoopCharacteristics",false)||
      one(path_node.xml,model,"multiInstanceLoopCharacteristics",false))
    unsupported(path_node.xml,"Loops inside an inclusive branch are outside this profile");
   if(path_node.outgoing.size()!=1)
    unsupported(path_node.xml,"Inclusive branches must follow a single path to their matching merge");
   current=path_node.outgoing.front().target;
  }
 }

 void emit_inclusive(const Node& node,const std::string& join,xmlNode* parent) {
  const auto default_id=attr(node.xml,"default");
  if(default_id.empty())unsupported(node.xml,"The inclusive split requires an explicit default flow");
  const Edge* otherwise=nullptr;
  for(const auto& edge:node.outgoing)
   if(attr(edge.xml,"id")==default_id){otherwise=&edge;break;}
  if(!otherwise)unsupported(node.xml,"The inclusive default must reference an outgoing sequence flow");
  if(otherwise->condition)unsupported(otherwise->xml,"The default flow cannot have a condition");
  std::vector<std::pair<const Edge*,std::string>> branches;
  for(const auto& edge:node.outgoing){
   if(&edge==otherwise)continue;
   if(!edge.condition)unsupported(edge.xml,"Expected an inclusive branch condition");
   branches.emplace_back(&edge,condition(edge.condition));
  }
  if(branches.empty())unsupported(node.xml,"The inclusive split requires at least one conditional branch");
  const auto before=ready_data_;
  for(const auto& edge:node.outgoing)validate_inclusive_path(edge.target,join);
  std::string fallback="not (";
  for(std::size_t i=0;i<branches.size();++i){
   if(i)fallback+=" or ";
   fallback+=branches[i].second;
  }
  fallback+=")";
  auto* flow=add(parent,"flow");
  prop(flow,"name",activity_name(node.xml));
  for(const auto& [edge,predicate]:branches){
   auto* branch=add(flow,"if");
   prop(branch,"name",variable_name("inclusive_"+checked_id(node.xml)+"_"+attr(edge->xml,"id"),"inclusiveBranch"));
   add(branch,"condition",predicate);
   region(edge->target,join,branch);
   ready_data_=before;
  }
  auto* default_branch=add(flow,"if");
  prop(default_branch,"name",variable_name("inclusive_"+checked_id(node.xml)+"_"+attr(otherwise->xml,"id"),"inclusiveDefault"));
  add(default_branch,"condition",fallback);
  region(otherwise->target,join,default_branch);
  ready_data_=before;
 }

 void emit_standard_loop(xmlNode* node,xmlNode* parent) {
  if(!is(node,"task")&&!is(node,"sendTask"))
   unsupported(node,"Standard loops currently support an abstract Task or one-way Send Task");
  auto* loop=one(node,model,"standardLoopCharacteristics");
  element_kinds(loop,model,{"documentation","loopCondition"});
  const bool has_test_before=xmlHasProp(loop,BAD_CAST "testBefore")!=nullptr;
  const auto test_before=attr(loop,"testBefore");
  const bool pre_test=test_before=="true"||test_before=="1";
  if((has_test_before&&test_before!="true"&&test_before!="1"&&test_before!="false"&&test_before!="0")||
     (!has_test_before&&!test_before.empty()))
   unsupported(loop,"Expected testBefore to be true or false");
  const auto maximum=attr(loop,"loopMaximum");
  const bool has_maximum=xmlHasProp(loop,BAD_CAST "loopMaximum")!=nullptr;
  auto* expression=one(loop,model,"loopCondition");
  const auto predicate=condition(expression);
  static const std::regex integer(R"([0-9]+)");
  auto parse_maximum = [&]() {
   if(!std::regex_match(maximum,integer))
    unsupported(loop,"Expected a non-negative literal loopMaximum no greater than 1000");
   unsigned long parsed=0;
   try {
    parsed=std::stoul(maximum);
   }catch(const std::exception&){
    unsupported(loop,"Expected a non-negative literal loopMaximum no greater than 1000");
   }
   if(parsed>1000)
    unsupported(loop,"Expected a non-negative literal loopMaximum no greater than 1000");
   return parsed;
  };
  if(!pre_test){
   if(!has_maximum){
    auto* repeat=add(parent,"repeatUntil");
    auto* body=add(repeat,"sequence");
    leaf(node,body);
    add(repeat,"condition","not ("+predicate+")");
    return;
   }
   const auto limit=parse_maximum();
   if(limit==0)
    unsupported(loop,"A post-test standard loop maximum must be from 1 through 1000");
   const auto counter=variable_name(attr(node,"id")+"LoopCounter","loopCounter");
   auto* declaration=add(variables_,"variable");
   prop(declaration,"name",counter);
   prop(declaration,"type",prefix({schema,"integer"}));
   auto* sequence=add(parent,"sequence");
   auto* initialize=add(sequence,"assign");
   auto* initial_copy=add(initialize,"copy");
   add(add(initial_copy,"from"),"literal","0");
   prop(add(initial_copy,"to"),"variable",counter);
   auto* repeat=add(sequence,"repeatUntil");
   auto* body=add(repeat,"sequence");
   leaf(node,body);
   auto* increment=add(body,"assign");
   auto* increment_copy=add(increment,"copy");
   add(increment_copy,"from","$"+counter+" + 1");
   prop(add(increment_copy,"to"),"variable",counter);
   add(repeat,"condition","not ("+predicate+") or $"+counter+" >= "+std::to_string(limit));
   return;
  }
  const auto limit=parse_maximum();
  const auto counter=variable_name(attr(node,"id")+"LoopCounter","loopCounter");
  auto* declaration=add(variables_,"variable");
  prop(declaration,"name",counter);
  prop(declaration,"type",prefix({schema,"integer"}));

  auto* sequence=add(parent,"sequence");
  auto* initialize=add(sequence,"assign");
  auto* initial_copy=add(initialize,"copy");
  add(add(initial_copy,"from"),"literal","0");
  prop(add(initial_copy,"to"),"variable",counter);

  auto* loop_activity=add(sequence,"while");
  auto* test=add(loop_activity,"condition",predicate+" and $"+counter+" < "+std::to_string(limit));
  (void)test;
  auto* body=add(loop_activity,"sequence");
  leaf(node,body);
  auto* increment=add(body,"assign");
  auto* increment_copy=add(increment,"copy");
  add(increment_copy,"from","$"+counter+" + 1");
  prop(add(increment_copy,"to"),"variable",counter);
 }

 void emit_multi_instance(xmlNode* node,xmlNode* parent) {
  if(!is(node,"task")&&!is(node,"sendTask"))
   unsupported(node,"Sequential multi-instance currently supports an abstract Task or one-way Send Task");
  auto* loop=one(node,model,"multiInstanceLoopCharacteristics");
  element_kinds(loop,model,{"documentation","loopCardinality","completionCondition"});
  const auto sequential=attr(loop,"isSequential");
  const bool sequential_mode=sequential=="true"||sequential=="1";
  const bool parallel_mode=sequential=="false"||sequential=="0";
  if(!sequential_mode&&!parallel_mode)
   unsupported(loop,"Expected an explicit isSequential true or false");
  auto* completion_element=one(loop,model,"completionCondition",false);
  if(completion_element&&!sequential_mode)
   unsupported(completion_element,"Parallel multi-instance completionCondition is unsupported");
  auto* cardinality_element=one(loop,model,"loopCardinality");
  const auto literal=trim(xpath(cardinality_element));
  static const std::regex integer(R"([0-9]+)");
  if(!std::regex_match(literal,integer))
   unsupported(cardinality_element,"Expected a non-negative literal loopCardinality no greater than 1000");
  unsigned long cardinality=0;
  try {
   cardinality=std::stoul(literal);
  }catch(const std::exception&){
   unsupported(cardinality_element,"Expected a non-negative literal loopCardinality no greater than 1000");
  }
  if(cardinality>1000)
   unsupported(cardinality_element,"Expected a non-negative literal loopCardinality no greater than 1000");

  std::string completion_branches;
  if(auto* completion=completion_element){
   const auto condition=trim(xpath(completion));
   static const std::regex threshold(R"(\$numberOfCompletedInstances\s*>=\s*([0-9]+))");
   std::smatch match;
   if(!std::regex_match(condition,match,threshold))
    unsupported(completion,"Expected a sequential completion threshold on $numberOfCompletedInstances");
   unsigned long completed=0;
   try {
    completed=std::stoul(match[1].str());
   }catch(const std::exception&){
    unsupported(completion,"Expected a completion threshold from 1 through loopCardinality");
   }
   if(completed==0||completed>cardinality)
    unsupported(completion,"Expected a completion threshold from 1 through loopCardinality");
   completion_branches=std::to_string(completed);
  }
  if(cardinality==0){
   prop(add(parent,"empty"),"name",activity_name(node));
   return;
  }
  auto* loop_activity=add(parent,"forEach");
  prop(loop_activity,"counterName",variable_name(checked_id(node)+"InstanceCounter","instanceCounter"));
  prop(loop_activity,"parallel",sequential_mode?"no":"yes");
  add(loop_activity,"startCounterValue","1");
  add(loop_activity,"finalCounterValue",std::to_string(cardinality));
  if(!completion_branches.empty()){
   auto* completion=add(loop_activity,"completionCondition");
   auto* branches=add(completion,"branches",completion_branches);
   prop(branches,"successfulBranchesOnly","no");
  }
  auto* scope=add(loop_activity,"scope");
  auto* body=add(scope,"sequence");
  leaf(node,body);
 }

 void emit_event_race(const Node& node,const std::string& join,xmlNode* parent) {
  std::vector<const Node*> messages,timers;
  for(const auto& edge:node.outgoing){
   const auto& target=graph_.at(edge.target);
   if(!is(target.xml,"intermediateCatchEvent")||target.incoming.size()!=1||target.outgoing.size()!=1)
    unsupported(target.xml,"An event split target must be an exclusive intermediate catch with one successor");
   const bool has_message=one(target.xml,model,"messageEventDefinition",false)!=nullptr;
   const bool has_timer=one(target.xml,model,"timerEventDefinition",false)!=nullptr;
   if(has_message==has_timer)
    unsupported(target.xml,"An event split target must have exactly one Message Catch or Timer Catch definition");
   if(has_message){
    if(!continuation_receives_.count(checked_id(target.xml)))
     unsupported(target.xml,"An event split Message Catch requires the mapped BPMN correlation conversation");
    messages.push_back(&target);
   }else{
    timers.push_back(&target);
   }
  }
  if(messages.size()+timers.size()<2)
   unsupported(node.xml,"Expected at least two branches with correlated Message Catch or Timer Catch alternatives");
  for(const auto* timer:timers){
   const auto parallel=attr(timer->xml,"parallelMultiple");
   if(!parallel.empty()&&parallel!="false"&&parallel!="0")
    unsupported(timer->xml,"Parallel multiple events are outside this profile");
  }
  for(const auto* message:messages)
   if(!emitted_.insert(checked_id(message->xml)).second)
    unsupported(message->xml,"Event split catch is shared across regions");
  for(const auto* timer:timers)
   if(!emitted_.insert(checked_id(timer->xml)).second)
    unsupported(timer->xml,"Event split catch is shared across regions");

  auto* pick=add(parent,"pick");
  prop(pick,"name",activity_name(node.xml));
  const auto before=ready_data_;
  for(const auto* message:messages){
   auto* on_message=emit_message(message->xml,pick,receive_event(message->xml),true,true);
   region(message->outgoing.front().target,join,on_message);
   ready_data_=before;
  }
  for(const auto* timer:timers){
   auto* on_alarm=add(pick,"onAlarm");
   emit_timer(timer->xml,on_alarm,true);
   region(timer->outgoing.front().target,join,on_alarm);
   ready_data_=before;
  }
 }

 void region(std::string current,const std::string& stop,xmlNode* parent,bool terminal_branch=false) {
  auto* sequence=add(parent,"sequence");
  if(current==stop){
   add(sequence,"empty");
   return;
  }
  while(current!=stop){
   const auto& node=graph_.at(current);
   if(!emitted_.insert(current).second)unsupported(node.xml,"Flow revisits a node or crosses a block boundary");
   if(gateway(node.xml)){
    element_kinds(node.xml,model,{"documentation","incoming","outgoing"});
    if(node.outgoing.size()==1)unsupported(node.xml,"Gateway merge has no matching split in this region");
    const auto join=paired_merge(node);
    if(is(node.xml,"eventBasedGateway")&&(join.empty()||!stop.empty()||terminal_branch))
     unsupported(node.xml,"An event split requires a sequential region and a matching exclusive merge");
    if(join.empty()){
     if(!terminal_parallel_||!stop.empty()||terminal_branch||!is(node.xml,"parallelGateway")||node.outgoing.size()!=2)
      unsupported(node.xml,"Gateway branches need a matching merge or the supported terminal parallel fork");
     auto* flow=add(sequence,"flow");
     prop(flow,"name",activity_name(node.xml));
     for(const auto& edge:node.outgoing)region(edge.target,"",flow,true);
     return;
    }
    if(join==stop)unsupported(node.xml,"Nested split crosses the enclosing merge");
    if(is(node.xml,"exclusiveGateway"))emit_exclusive(node,join,sequence);
    else if(is(node.xml,"inclusiveGateway"))emit_inclusive(node,join,sequence);
    else if(is(node.xml,"eventBasedGateway"))emit_event_race(node,join,sequence);
    else {
     auto* flow=add(sequence,"flow");
     prop(flow,"name",activity_name(node.xml));
     for(const auto& edge:node.outgoing)region(edge.target,join,flow,terminal_branch);
    }
    const auto& close=graph_.at(join);
    element_kinds(close.xml,model,{"documentation","incoming","outgoing"});
    if(!emitted_.insert(join).second)unsupported(close.xml,"Gateway merge is shared across regions");
    current=close.outgoing.front().target;
   }else{
    if(is(node.xml,"serviceTask")&&(!stop.empty()||terminal_branch))unsupported(node.xml,"Service Task response writes require a sequential path");
    if(continuation_receives_.count(current)&&(!stop.empty()||terminal_branch))unsupported(node.xml,"Correlated receives require a sequential path");
    auto* standard_loop=one(node.xml,model,"standardLoopCharacteristics",false);
    auto* multi_loop=one(node.xml,model,"multiInstanceLoopCharacteristics",false);
    if(standard_loop&&multi_loop)
     unsupported(node.xml,"Standard Loop and Multi-Instance characteristics cannot be combined");
    if(standard_loop) emit_standard_loop(node.xml,sequence);
    else if(multi_loop) emit_multi_instance(node.xml,sequence);
    else leaf(node.xml,sequence);
    if(node.outgoing.empty()){
     if(!stop.empty())unsupported(node.xml,"Gateway branch ended before its matching merge");
     break;
    }
    current=node.outgoing.front().target;
   }
  }
 }

public:
 Translator(const fs::path& input,const std::string& bindings_name) : source_(xml::parse(xml_file(input))),result_(xmlNewDoc(BAD_CAST "1.0")),
  definitions_(xmlDocGetRootElement(source_.get())),process_(nullptr),root_(nullptr),partners_(nullptr),
  variables_(nullptr),target_(attr(definitions_,"targetNamespace")) {
  if(!result_)throw std::bad_alloc();
  read_root();
  contracts_.load(definitions_,input.parent_path());
  read_graph();
  read_correlation();
  root_=xmlNewDocNode(result_.get(),nullptr,BAD_CAST "process",nullptr);
  if(!root_)throw std::bad_alloc();
  xmlDocSetRootElement(result_.get(),root_);
  auto* bpel=xmlNewNs(root_,BAD_CAST executable,nullptr);
  if(!bpel)throw std::bad_alloc();
  xmlSetNs(root_,bpel);
  Names process_names;
  prop(root_,"name",process_names.add(attr(process_,"name"),checked_id(process_)));
  prop(root_,"targetNamespace",target_);
  prop(root_,"suppressJoinFailure","yes");
  contracts_.imports([&](const std::string& ns,const std::string& location){
   auto* imported=add(root_,"import");
   prop(imported,"namespace",ns);
   prop(imported,"location",location);
   prop(imported,"importType",wsdl);
  });
  declare_correlation(bindings_name);
  partners_=add(root_,"partnerLinks");
  variables_=add(root_,"variables");
  declare_data();
  declare_correlation_set();
 }

 Mapping map() {
  region(start_,"",root_);
  if(emitted_.size()!=graph_.size())unsupported(process_,"Unreachable or unstructured flow nodes");
  return {serialize(result_.get()),bindings_?serialize(bindings_.get()):std::string{}};
 }
};
}

Mapping map_process(const fs::path& entry,const std::string& bindings_name) {
 return Translator(fs::canonical(entry),bindings_name).map();
}

}
