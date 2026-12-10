#pragma once

#include "model_xml.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <libxml/uri.h>
#include <string_view>

namespace raftdb::workflow::bpel::detail {
namespace fs = std::filesystem;
using xml::attr;
using xml::content;
using xml::is;

constexpr const char* model = "http://www.omg.org/spec/BPMN/20100524/MODEL";
constexpr const char* wsdl = "http://schemas.xmlsoap.org/wsdl/";
constexpr const char* schema = "http://www.w3.org/2001/XMLSchema";
constexpr const char* links = "http://docs.oasis-open.org/wsbpel/2.0/plnktype";
constexpr const char* varprop = "http://docs.oasis-open.org/wsbpel/2.0/varprop";
constexpr const char* executable = "http://docs.oasis-open.org/wsbpel/2.0/process/executable";

inline bool in(xmlNode* node,const char* uri) {
 return node && node->type==XML_ELEMENT_NODE && node->ns && xmlStrEqual(node->ns->href,BAD_CAST uri);
}
inline const char* tag(xmlNode* node) {
 return node?reinterpret_cast<const char*>(node->name):"document";
}
[[noreturn]] inline void unsupported(xmlNode* node,const std::string& reason) {
 const auto id=node?attr(node,"id"):std::string{};
 throw std::invalid_argument(std::string(tag(node))+(id.empty()?"":" #"+id)+": "+reason);
}

inline bool name(const std::string& value) {
 return !value.empty() && xmlValidateNCName(BAD_CAST value.c_str(),0)==0;
}

inline std::string trim(std::string value) {
 const auto first=value.find_first_not_of(" \t\r\n");
 return first==std::string::npos?"":value.substr(first,value.find_last_not_of(" \t\r\n")-first+1);
}

using QName = std::pair<std::string,std::string>;

inline QName qname(xmlNode* node,std::string raw,const std::string& local_namespace={}) {
 raw=trim(std::move(raw));
 if(raw.empty() || xmlValidateQName(BAD_CAST raw.c_str(),0)!=0)unsupported(node,"Expected an XML qualified name");
 const auto colon=raw.find(':');
 if(colon==std::string::npos){
  if(!local_namespace.empty())return {local_namespace,raw};
  const auto* binding=xmlSearchNs(node->doc,node,nullptr);
  return {binding?reinterpret_cast<const char*>(binding->href):"",raw};
 }
 const auto prefix=raw.substr(0,colon);
 const auto* binding=xmlSearchNs(node->doc,node,BAD_CAST prefix.c_str());
 if(!binding || !binding->href)unsupported(node,"Unbound namespace prefix "+prefix);
 return {reinterpret_cast<const char*>(binding->href),raw.substr(colon+1)};
}

inline std::vector<xmlNode*> children(xmlNode* node,const char* ns,const char* local) {
 std::vector<xmlNode*> found;
 for(auto* child=node?node->children:nullptr;child;child=child->next){
  if(in(child,ns) && is(child,local))found.push_back(child);
 }
 return found;
}

inline xmlNode* one(xmlNode* node,const char* ns,const char* local,bool required=true) {
 const auto items=children(node,ns,local);
 if(items.size()>1 || (required&&items.empty()))unsupported(node,"Expected one "+std::string(local));
 return items.empty()?nullptr:items.front();
}

inline void element_kinds(xmlNode* parent,const char* ns,std::initializer_list<std::string_view> allowed) {
 for(auto* node=parent->children;node;node=node->next){
  if(node->type!=XML_ELEMENT_NODE)continue;
  if(!in(node,ns) || std::find(allowed.begin(),allowed.end(),tag(node))==allowed.end())
   unsupported(node,"Unsupported content in "+std::string(tag(parent)));
 }
}

inline std::string xml_file(const fs::path& path) {
 std::ifstream input(path,std::ios::binary);
 if(!input)throw std::invalid_argument("Cannot open XML file "+path.filename().string());
 constexpr std::size_t limit=1024*1024;
 std::string contents(limit+1,'\0');
 input.read(contents.data(),static_cast<std::streamsize>(contents.size()));
 contents.resize(static_cast<std::size_t>(input.gcount()));
 if(input.bad()||contents.size()>limit)throw std::invalid_argument("Invalid XML file length");
 return contents;
}

inline fs::path local_import(const fs::path& folder,const std::string& location) {
 using Uri=std::unique_ptr<xmlURI,decltype(&xmlFreeURI)>;
 const Uri uri(xmlParseURI(location.c_str()),xmlFreeURI);
 // Canonicalize through the filesystem, including symlinks, before opening.
 if(!uri||uri->scheme||uri->server||uri->authority||uri->query||uri->fragment||!uri->path||
    location.find_first_of("\\%:")!=std::string::npos){
  throw std::invalid_argument("Expected a relative local WSDL import");
 }
 const auto path=fs::u8path(location);
 if(path.empty()||path.has_root_path())throw std::invalid_argument("Expected a relative local WSDL import");
 for(const auto& part:path)if(part==".."||part==".")throw std::invalid_argument("Invalid WSDL import path");
 const auto absolute=fs::canonical(folder/path);
 const auto relative=absolute.lexically_relative(folder);
 if(relative.empty()||relative.has_root_path()||*relative.begin()=="..")
  throw std::invalid_argument("WSDL import escapes the process directory");
 return absolute;
}

struct Message {
 QName message;
 QName element;
 std::string part;
};

struct Operation {
 QName port;
 std::string operation;
 Message input;
 std::optional<Message> output;
};

struct Role {
 QName type;
 std::string name;
};

class Contracts {
 struct File {
  std::string location;
  xml::Doc doc;
 };
 std::map<std::string,File> files_;

 xmlNode* definitions(const QName& component) const {
  const auto found=files_.find(component.first);
  if(found==files_.end())throw std::invalid_argument("Missing local WSDL import for "+component.first);
  return xmlDocGetRootElement(found->second.doc.get());
 }

 xmlNode* component(xmlNode* root,const char* ns,const char* local,const std::string& key) const {
  xmlNode* match=nullptr;
  for(auto* node:children(root,ns,local))if(attr(node,"name")==key){
   if(match)unsupported(node,"Duplicate WSDL component "+key);
   match=node;
  }
  if(!match)unsupported(root,"Missing "+std::string(local)+" "+key);
  return match;
 }

 Message message(xmlNode* direction) const {
  const auto ref=qname(direction,attr(direction,"message"));
  const auto message=component(definitions(ref),wsdl,"message",ref.second);
  const auto part=one(message,wsdl,"part");
  element_kinds(message,wsdl,{"documentation","part"});
  if(!name(attr(part,"name"))||!attr(part,"type").empty())unsupported(part,"Expected a named document-style message part");
  const auto element=qname(part,attr(part,"element"));
  if(!element_declared(element))unsupported(part,"Message part requires a locally declared XML Schema element");
  return {ref,element,attr(part,"name")};
 }

public:
 void load(xmlNode* root,const fs::path& folder) {
  for(auto* node:children(root,model,"import")){
   if(attr(node,"importType")!=wsdl)unsupported(node,"This mapping accepts local WSDL 1.1 imports");
   const auto location=attr(node,"location");
   auto doc=xml::parse(xml_file(local_import(folder,location)));
   auto* external=xmlDocGetRootElement(doc.get());
   const auto ns=attr(external,"targetNamespace");
   if(!in(external,wsdl)||!is(external,"definitions")||ns.empty()||ns!=attr(node,"namespace"))
    unsupported(node,"WSDL definitions must match the declared import namespace");
   if(!children(external,wsdl,"import").empty())unsupported(external,"Transitive WSDL imports are outside this profile");
   for(auto* types:children(external,wsdl,"types")){
    for(auto* xsd:children(types,schema,"schema")){
     for(const auto* dependency:{"import","include","redefine"}){
      if(!children(xsd,schema,dependency).empty())unsupported(xsd,"Transitive schema imports are outside this profile");
     }
    }
   }
   if(files_.size()>=16||!files_.emplace(ns,File{location,std::move(doc)}).second)
    unsupported(node,"Too many or duplicate WSDL namespaces");
  }
 }

 template<class F> void imports(const F& append) const {
  for(const auto& [ns,file]:files_)append(ns,file.location);
 }

 xmlNode* schema_element(const QName& element) const {
  xmlNode* result=nullptr;
  for(const auto& entry:files_){
   const auto& file=entry.second;
   for(auto* types:children(xmlDocGetRootElement(file.doc.get()),wsdl,"types")){
    for(auto* xsd:children(types,schema,"schema")){
     if(attr(xsd,"targetNamespace")!=element.first)continue;
     for(auto* item:children(xsd,schema,"element"))if(attr(item,"name")==element.second){
      if(result)return nullptr;
      result=item;
     }
    }
   }
  }
  return result;
 }

 bool element_declared(const QName& element) const {
  return schema_element(element)!=nullptr;
 }

 bool string_member(const QName& element,const QName& member) const {
  auto* root=schema_element(element);
  if(!root)return false;
  auto* complex=one(root,schema,"complexType",false);
  if(!complex)return false;
  auto* sequence=one(complex,schema,"sequence",false);
  if(!sequence)return false;
  const auto once=[](xmlNode* node,const char* key){
   const auto bound=attr(node,key);
   return bound.empty()||bound=="1";
  };
  if(!once(sequence,"minOccurs")||!once(sequence,"maxOccurs"))return false;
  xmlNode* found=nullptr;
  for(auto* declaration:children(sequence,schema,"element")){
   if(attr(declaration,"name")!=member.second)continue;
   auto form=attr(declaration,"form");
   if(form.empty())form=attr(root->parent,"elementFormDefault");
   if(member.first!=(form=="qualified"?element.first:std::string{}))continue;
   if(found)return false;
   found=declaration;
  }
  if(!found||!once(found,"minOccurs")||!once(found,"maxOccurs"))return false;
  const auto type=attr(found,"type"),nillable=attr(found,"nillable");
  return (nillable.empty()||nillable=="false"||nillable=="0")&&!type.empty()&&
         qname(found,type)==QName{schema,"string"};
 }

 Operation operation(const QName& port,const std::string& method) const {
  auto* type=component(definitions(port),wsdl,"portType",port.second);
  std::set<std::string> methods;
  for(auto* candidate:children(type,wsdl,"operation")){
   const auto operation_name=attr(candidate,"name");
   if(!name(operation_name)||!methods.insert(operation_name).second)unsupported(candidate,"Invalid or overloaded WSDL operation name");
   for(auto* part=candidate->children;part;part=part->next){
    if(in(part,wsdl)&&is(part,"output"))unsupported(candidate,"WSDL notification and solicit/response are unsupported");
    if(in(part,wsdl)&&is(part,"input"))break;
   }
  }
  auto* operation=component(type,wsdl,"operation",method);
  auto* input=one(operation,wsdl,"input");
  auto* output=one(operation,wsdl,"output",false);
  element_kinds(operation,wsdl,{"documentation","input","output"});
  return {port,method,message(input),output?std::optional<Message>(message(output)):std::nullopt};
 }

 Role role(const QName& port) const {
  std::optional<Role> result;
  for(const auto& [ns,file]:files_){
   auto* root=xmlDocGetRootElement(file.doc.get());
   for(auto* type:children(root,links,"partnerLinkType")){
    const auto type_name=attr(type,"name");
    for(auto* role:children(type,links,"role")){
     if(qname(role,attr(role,"portType"))!=port)continue;
     if(!name(type_name)||!name(attr(role,"name"))||result)
      unsupported(role,"Ambiguous or invalid WSDL partner link role");
     result=Role{{ns,type_name},attr(role,"name")};
    }
   }
  }
  if(!result)throw std::invalid_argument("Missing partner link role for WSDL port type "+port.second);
  return *result;
 }
};

}
