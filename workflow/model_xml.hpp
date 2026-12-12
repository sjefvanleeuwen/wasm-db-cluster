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
inline void feel_identifier(const std::string& s){
 if(s.empty()||s.size()>48)throw std::invalid_argument("FEEL input name");
 const auto first=static_cast<unsigned char>(s.front());
 if(!((first>='a'&&first<='z')||(first>='A'&&first<='Z')||first=='_'))
  throw std::invalid_argument("FEEL input name must start with an ASCII letter or underscore");
 for(unsigned char c:s)
  if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'))
   throw std::invalid_argument("FEEL input name contains unsupported characters");
 static const std::set<std::string> reserved={
  "and","or","not","true","false","null","if","then","else","for","return",
  "some","every","satisfies","in","instance","of","function","external","context",
  "list","range","number","string","boolean","date","time","duration"};
 if(reserved.count(s))throw std::invalid_argument("FEEL input name is a reserved word or literal");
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

// Import one isolated DMN 1.5 decision table into the registered decimal
// operation profile. This is intentionally a converter, not a DMN runtime:
// dependencies, multiple decisions, non-FEEL expressions, and non-decimal
// inputs are rejected rather than dropped.
constexpr const char* dmn_model_namespace="https://www.omg.org/spec/DMN/20230324/MODEL/";
constexpr const char* dmn_feel_uri="https://www.omg.org/spec/DMN/20230324/FEEL/";
struct DecimalTable {
 std::vector<std::string> inputs;
 std::string output;
 std::vector<Rule> rules;
 bool first=false;
};
inline bool is_dmn(xmlNode* node,const char* local){
 return is(node,local)&&node->ns&&node->ns->href&&
        xmlStrEqual(node->ns->href,BAD_CAST dmn_model_namespace);
}
inline std::vector<xmlNode*> children(xmlNode* node,const char* local){
 std::vector<xmlNode*> result;
 for(auto* item=node?node->children:nullptr;item;item=item->next)
  if(item->type==XML_ELEMENT_NODE&&is_dmn(item,local))result.push_back(item);
 return result;
}
inline std::string feel_local_type(xmlNode* node,const std::string& type){
 const auto colon=type.find(':');
 if(colon==std::string::npos)return type;
 if(colon==0||colon+1==type.size())throw std::invalid_argument("invalid DMN type QName");
 const auto prefix=type.substr(0,colon);
 auto* ns=xmlSearchNs(node->doc,node,BAD_CAST prefix.c_str());
 if(!ns||!ns->href||!xmlStrEqual(ns->href,BAD_CAST dmn_feel_uri))
  throw std::invalid_argument("DMN type must use the FEEL type namespace");
 return type.substr(colon+1);
}
inline void require_feel_language(xmlNode* node){
 const auto language=attr(node,"expressionLanguage");
 if(!language.empty()&&language!=dmn_feel_uri)
  throw std::invalid_argument("only FEEL expressions are supported in this DMN profile");
}
inline std::string text_only(xmlNode* parent){
 auto* text=child(parent,"text");
 if(!text||!is_dmn(text,"text"))throw std::invalid_argument("DMN text is missing");
 std::size_t count=0;
 for(auto* item=text->children;item;item=item->next)
  if(item->type==XML_ELEMENT_NODE)throw std::invalid_argument("nested DMN text is unsupported");
 for(auto* item=parent?parent->children:nullptr;item;item=item->next)
  if(item->type==XML_ELEMENT_NODE)++count;
 if(count!=1)throw std::invalid_argument("DMN text must occur once");
 return feel_decimal::trim(content(text));
}
inline DecimalTable dmn_decimal(const std::string& input){
 auto doc=parse(input);auto* root=xmlDocGetRootElement(doc.get());
 if(!is_dmn(root,"definitions"))throw std::invalid_argument("expected DMN 1.5 definitions");
 const auto type_language=attr(root,"typeLanguage");
 if(!type_language.empty()&&type_language!=dmn_feel_uri)
  throw std::invalid_argument("only FEEL types are supported in this DMN profile");
 require_feel_language(root);
 std::vector<xmlNode*> decisions;
 for(auto* item=root->children;item;item=item->next){
  if(item->type!=XML_ELEMENT_NODE)continue;
  if(is_dmn(item,"decision"))decisions.push_back(item);
  else if(item->ns&&item->ns->href&&
          xmlStrEqual(item->ns->href,BAD_CAST "https://www.omg.org/spec/DMN/20230324/DMNDI/"))
   continue; // Diagram interchange is presentation-only and not emitted.
  else throw std::invalid_argument("unsupported DMN definitions content");
 }
 if(decisions.size()!=1)throw std::invalid_argument("exactly one DMN decision is required");
 auto* decision=decisions.front();require_feel_language(decision);
 std::vector<xmlNode*> tables=children(decision,"decisionTable");
 if(tables.size()!=1)throw std::invalid_argument("exactly one DMN decision table is required");
 for(auto* item=decision->children;item;item=item->next){
  if(item->type!=XML_ELEMENT_NODE)continue;
  if(is_dmn(item,"decisionTable")||is_dmn(item,"description"))continue;
  throw std::invalid_argument("DMN decision dependencies and other logic are unsupported");
 }
 auto* table=tables.front();require_feel_language(table);
 const auto hit=attr(table,"hitPolicy");
 if(!hit.empty()&&hit!="UNIQUE"&&hit!="FIRST")throw std::invalid_argument("unsupported DMN hit policy");
 if(!attr(table,"aggregation").empty())throw std::invalid_argument("DMN aggregation is unsupported");
 DecimalTable result;result.first=hit=="FIRST";
 std::set<std::string> seen;
 std::vector<xmlNode*> inputs,outputs,rules;
 for(auto* item=table->children;item;item=item->next){
  if(item->type!=XML_ELEMENT_NODE)continue;
  if(is_dmn(item,"input"))inputs.push_back(item);
  else if(is_dmn(item,"output"))outputs.push_back(item);
  else if(is_dmn(item,"rule"))rules.push_back(item);
  else throw std::invalid_argument("unsupported DMN decision-table content");
 }
 if(inputs.empty()||inputs.size()>32||outputs.size()!=1||rules.empty()||rules.size()>64)
  throw std::invalid_argument("DMN decimal table arity or size limit");
 for(auto* item:inputs){
  xmlNode* expression=nullptr;
  for(auto* sub=item->children;sub;sub=sub->next){
   if(sub->type!=XML_ELEMENT_NODE)continue;
   if(is_dmn(sub,"inputExpression")&&!expression)expression=sub;
   else throw std::invalid_argument("DMN input values and extensions are unsupported");
  }
  if(!expression)throw std::invalid_argument("DMN input expression is missing");
  require_feel_language(expression);
  const auto type=feel_local_type(expression,attr(expression,"typeRef"));
  if(type!="number")throw std::invalid_argument("DMN input type must be FEEL number");
  for(auto* sub=expression->children;sub;sub=sub->next)
   if(sub->type==XML_ELEMENT_NODE&&!is_dmn(sub,"text"))
    throw std::invalid_argument("DMN input expressions must be simple text");
  const auto name=text_only(expression);feel_identifier(name);
  if(!seen.insert(name).second)throw std::invalid_argument("duplicate DMN input name");
  result.inputs.push_back(name);
 }
 auto* output=outputs.front();
 const auto output_type=feel_local_type(output,attr(output,"typeRef"));
 if(output_type!="string")throw std::invalid_argument("DMN output type must be FEEL string");
 result.output=attr(output,"name");identifier(result.output);
 if(output->children)
  for(auto* sub=output->children;sub;sub=sub->next)
   if(sub->type==XML_ELEMENT_NODE)throw std::invalid_argument("DMN output values are unsupported");
 for(auto* item:rules){
  Rule rule;std::size_t column=0;std::size_t output_count=0;
  for(auto* entry=item->children;entry;entry=entry->next){
   if(entry->type!=XML_ELEMENT_NODE)continue;
   if(is_dmn(entry,"inputEntry")){
    if(column>=result.inputs.size())throw std::invalid_argument("DMN rule has extra input entries");
    require_feel_language(entry);
    for(auto* sub=entry->children;sub;sub=sub->next)
     if(sub->type==XML_ELEMENT_NODE&&!is_dmn(sub,"text"))
      throw std::invalid_argument("DMN unary tests must be simple text");
    const auto test=text_only(entry);
    (void)feel_decimal::parse_tests(test);
    rule.when.emplace(result.inputs[column++],test);
   }else if(is_dmn(entry,"outputEntry")){
    if(++output_count>1)throw std::invalid_argument("DMN rule has multiple outputs");
    require_feel_language(entry);
    const auto value=literal(text_only(entry));identifier(value);rule.result=value;
   }else throw std::invalid_argument("DMN rule annotations are unsupported");
  }
  if(column!=result.inputs.size()||output_count!=1)
   throw std::invalid_argument("DMN rule arity does not match the table");
  result.rules.push_back(std::move(rule));
 }
 return result;
}
inline std::string json_string(const std::string& value){
 static constexpr char hex[]="0123456789abcdef";
 std::string out="\"";
 for(unsigned char c:value){
  switch(c){
   case '"':out+="\\\"";break;
   case '\\':out+="\\\\";break;
   case '\b':out+="\\b";break;
   case '\f':out+="\\f";break;
   case '\n':out+="\\n";break;
   case '\r':out+="\\r";break;
   case '\t':out+="\\t";break;
   default:if(c<0x20){out+="\\u00";out+=hex[c>>4];out+=hex[c&0x0f];}else out+=static_cast<char>(c);
  }
 }
 return out+'"';
}
inline std::string decimal_operation_json(const DecimalTable& table){
 std::string out="{\"id\":\"decision-table-feel-decimal-v1\",\"hitPolicy\":"+
                 json_string(table.first?"first":"unique")+",\"result\":"+json_string(table.output)+
                 ",\"inputTypes\":{";
 for(std::size_t i=0;i<table.inputs.size();++i){if(i)out+=',';out+=json_string(table.inputs[i])+":\"decimal\"";}
 out+="},\"rules\":[";
 for(std::size_t i=0;i<table.rules.size();++i){
  if(i)out+=',';
  out+="{\"when\":{";bool first=true;
  for(const auto& [name,test]:table.rules[i].when){if(!first)out+=',';first=false;
   out+=json_string(name)+":"+json_string(test);}
  out+="},\"result\":"+json_string(table.rules[i].result)+"}";
 }
 return out+"]}";
}
}
