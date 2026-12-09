#pragma once
#include "governance.hpp"
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <memory>
namespace raftdb::workflow::xml {
struct Delete {void operator()(xmlDoc* d)const{xmlFreeDoc(d);}};
using Doc=std::unique_ptr<xmlDoc,Delete>;
inline Doc parse(const std::string& input){
 if(input.empty()||input.size()>1024*1024)throw std::invalid_argument("XML size");
 Doc d(xmlReadMemory(input.data(),static_cast<int>(input.size()),"model.xml",nullptr,XML_PARSE_NONET|XML_PARSE_NOERROR|XML_PARSE_NOWARNING));
 if(!d||d->intSubset||d->extSubset)throw std::invalid_argument("invalid XML or prohibited DTD");
 return d;
}
inline bool is(xmlNode* n,const char* name){return n&&n->type==XML_ELEMENT_NODE&&xmlStrEqual(n->name,BAD_CAST name);}
inline std::string attr(xmlNode* n,const char* key){
 auto* p=xmlGetProp(n,BAD_CAST key);if(!p)return {};
 std::string s(reinterpret_cast<char*>(p));xmlFree(p);return s;
}
inline std::string content(xmlNode* n){
 auto* p=xmlNodeGetContent(n);if(!p)return {};
 std::string s(reinterpret_cast<char*>(p));xmlFree(p);return s;
}
inline xmlNode* child(xmlNode* n,const char* key){for(auto* p=n?n->children:nullptr;p;p=p->next)if(is(p,key))return p;return nullptr;}
inline void identifier(const std::string& s){
 if(s.empty()||s.size()>48)throw std::invalid_argument("identifier");
 for(char c:s)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'))throw std::invalid_argument("identifier");
}
inline Definition bpmn(const std::string& input,const std::string& version){
 auto doc=parse(input);auto* root=xmlDocGetRootElement(doc.get());
 if(!is(root,"definitions")||!root->ns||!xmlStrEqual(root->ns->href,BAD_CAST "http://www.omg.org/spec/BPMN/20100524/MODEL"))throw std::invalid_argument("expected BPMN definitions");
 auto* process=child(root,"process");if(!process)throw std::invalid_argument("process missing");
 for(auto* n=process->next;n;n=n->next)if(is(n,"process"))throw std::invalid_argument("multiple processes unsupported");
 Definition d{attr(process,"id"),version,"",{}};identifier(d.id);identifier(version);
 std::map<std::string,std::string> types;
 for(auto* n=process->children;n;n=n->next){
  if(n->type!=XML_ELEMENT_NODE)continue;
  if(is(n,"sequenceFlow")||is(n,"documentation"))continue;
  if(!(is(n,"startEvent")||is(n,"endEvent")||is(n,"task")||is(n,"userTask")||is(n,"serviceTask")||is(n,"exclusiveGateway")))throw std::invalid_argument("unsupported BPMN node");
  auto id=attr(n,"id");identifier(id);
  if(!d.steps.emplace(id,Step{}).second||d.steps.size()>24)throw std::invalid_argument("duplicate/too many nodes");
  types[id]=reinterpret_cast<const char*>(n->name);
  if(is(n,"startEvent")){if(!d.initial.empty())throw std::invalid_argument("multiple start events");d.initial=id;}
  // Event definitions, scripts, nested subprocesses and expression semantics
  // are intentionally rejected, not silently discarded.
  for(auto* p=n->children;p;p=p->next)if(p->type==XML_ELEMENT_NODE&&!is(p,"incoming")&&!is(p,"outgoing")&&!is(p,"documentation"))throw std::invalid_argument("unsupported BPMN node metadata");
 }
 for(auto* n=process->children;n;n=n->next)if(is(n,"sequenceFlow")){
  auto source=attr(n,"sourceRef"),target=attr(n,"targetRef"),event=attr(n,"id");identifier(event);
  if(!d.steps.count(source)||!d.steps.count(target)||types[source]=="endEvent"||types[target]=="startEvent"||child(n,"conditionExpression"))throw std::invalid_argument("unsupported sequence flow");
  if(!d.steps.at(source).transitions.emplace(event,target).second)throw std::invalid_argument("duplicate flow");
 }
 for(auto& [id,s]:d.steps){s.terminal=types[id]=="endEvent";if(!s.terminal&&s.transitions.empty())throw std::invalid_argument("dead end");}
 d.validate();return d;
}
inline std::string json(const Definition& d){
 d.validate();identifier(d.id);identifier(d.version);identifier(d.initial);
 auto q=[](const std::string& s){identifier(s);return "\""+s+"\"";};
 std::string out="{\"id\":"+q(d.id)+",\"version\":"+q(d.version)+",\"initial\":"+q(d.initial)+",\"steps\":{";
 bool first=true;for(const auto& [id,step]:d.steps){if(!first)out+=",";first=false;out+=q(id)+":{";bool edge=true;for(const auto& [event,target]:step.transitions){if(!edge)out+=",";edge=false;out+=q(event)+":"+q(target);}out+="}";}return out+"}}";
}
// DMN subset: one decision table, exact quoted string cells or '-' wildcard.
inline std::string literal(std::string s){
 if(s.size()<2||s.front()!='"'||s.back()!='"'||s.substr(1,s.size()-2).find_first_of("\\\"")!=std::string::npos)throw std::invalid_argument("only simple string literals supported");
 return s.substr(1,s.size()-2);
}
struct Table {std::vector<Rule> rules;bool first=false;};
inline Table dmn(const std::string& input){
 auto doc=parse(input);auto* root=xmlDocGetRootElement(doc.get());
 if(!is(root,"definitions")||!root->ns||std::string(reinterpret_cast<const char*>(root->ns->href)).find("https://www.omg.org/spec/DMN/")!=0)throw std::invalid_argument("expected DMN definitions");
 auto* decision=child(root,"decision");auto* table=child(decision,"decisionTable");if(!table)throw std::invalid_argument("decision table missing");
 auto hit=attr(table,"hitPolicy");if(hit!=""&&hit!="UNIQUE"&&hit!="FIRST")throw std::invalid_argument("unsupported hit policy");
 Table out;out.first=hit=="FIRST";std::vector<std::string> keys;std::set<std::string> seen;int outputs=0;
 for(auto* n=table->children;n;n=n->next){
  if(is(n,"input")){auto k=content(child(child(n,"inputExpression"),"text"));identifier(k);if(!seen.insert(k).second)throw std::invalid_argument("duplicate input");keys.push_back(k);}
  else if(is(n,"output"))++outputs;
 }
 if(keys.empty()||outputs!=1)throw std::invalid_argument("DMN arity");
 for(auto* n=table->children;n;n=n->next)if(is(n,"rule")){
  Rule r;std::size_t col=0;int outputs=0;
  for(auto* e=n->children;e;e=e->next){
   if(is(e,"inputEntry")){if(col>=keys.size())throw std::invalid_argument("DMN rule arity");auto v=content(child(e,"text"));if(v!="-")r.when.emplace(keys[col],literal(v));++col;}
   if(is(e,"outputEntry")){r.result=literal(content(child(e,"text")));++outputs;}
  }
  if(col!=keys.size()||outputs!=1)throw std::invalid_argument("DMN rule arity");out.rules.push_back(std::move(r));
 }
 return out;
}
}
