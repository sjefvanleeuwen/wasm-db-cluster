#pragma once
#include <string_view>

// Offline RDF dataset profile shared by native, WASI and Chromium builds.
namespace native_ontology_interchange {
using native_query::J;
using native_query::require;

constexpr const char* jsonld_format="jsonld-expanded-v1";
constexpr const char* nquads_format="nquads-v1";
constexpr const char* rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#";
constexpr const char* rdfs="http://www.w3.org/2000/01/rdf-schema#";
constexpr const char* owl="http://www.w3.org/2002/07/owl#";
constexpr const char* shacl="http://www.w3.org/ns/shacl#";
constexpr const char* xsd="http://www.w3.org/2001/XMLSchema#";
constexpr const char* stable_id_predicate="urn:raftdb:vocab:stableId";
constexpr const char* assertion_export_profile="raftdb-assertion-rows-v1";
constexpr std::size_t quad_limit=4096;

static std::string iri(const char* vocabulary,const char* term){return std::string(vocabulary)+term;}
static void require_node_kind_alignment(const J& shape,bool datatype_property){
 if(!shape.contains("nodeKind"))return;
 const auto expected=iri(shacl,datatype_property?"Literal":"IRI");
 require(shape.at("nodeKind")==expected,
         "Stored SHACL sh:nodeKind must match the adopted property kind");
}
static bool node_kind_only_shape(const J& shape){
 if(!shape.contains("nodeKind"))return false;
 for(const char* key:{"valueClass","orClasses","xoneClasses","andClasses","notClass","minCount","maxCount",
      "qualifiedClass","hasValue","disjoint","equals","allowedValues","equalsProperty","lessThanProperty",
      "lessThanOrEqualsProperty","minInclusive","maxInclusive","minLength","maxLength","datatype","pattern"})
  if(shape.contains(key))return false;
 return true;
}
static int hex_digit(char c){
 return raft_pipe::nibble(c>='A'&&c<='F'?static_cast<char>(c-'A'+'a'):c);
}

struct Quad {
 std::string graph,subject,predicate,object,datatype,language;
 bool literal=false;
 auto key()const{return std::tie(graph,subject,predicate,literal,object,datatype,language);}
 bool operator<(const Quad& other)const{return key()<other.key();}
};
using Dataset=std::set<Quad>;

static std::string term_id(const J& value,bool allow_blank){
 require(value.is_string(),"Expected an RDF term identifier");
 const auto result=value.get<std::string>();
 require(!result.empty()&&result.size()<=256,"RDF identifier length exceeds profile");
 if(result.compare(0,2,"_:")==0){
  require(allow_blank,"Blank RDF identifiers are unavailable here");
  native_domain::sec_name(result.substr(2));
  return result;
 }
 auto colon=result.find(':');
 require(colon!=std::string::npos&&colon>0&&letter(result.front()),"RDF profile requires absolute IRIs");
 for(std::size_t i=1;i<colon;++i)
  require(letter(result[i])||(result[i]>='0'&&result[i]<='9')||result[i]=='+'||result[i]=='-'||result[i]=='.',
          "Invalid absolute RDF IRI scheme");
 for(std::size_t i=0;i<result.size();++i){
  const unsigned char c=result[i];
  require(c>32&&c!=127&&std::string_view("<>\"{}|^\\`").find(char(c))==std::string_view::npos,"Invalid RDF IRI");
  if(c=='%')require(i+2<result.size()&&hex_digit(result[i+1])>=0&&hex_digit(result[i+2])>=0,
                    "Invalid RDF IRI percent encoding");
 }
 return result;
}
static std::string language_tag(const J& value){
 require(value.is_string(),"Expected a language tag");
 auto result=value.get<std::string>();
 require(!result.empty()&&result.size()<=35&&letter(result.front())&&result.back()!='-',"Invalid language tag");
 bool extension=false;
 for(char& c:result){
  require(letter(c)||c=='-'||(extension&&c>='0'&&c<='9'),"Invalid language tag");
  if(c=='-')extension=true;
  if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
 }
 require(result.find("--")==std::string::npos,"Invalid language tag");
 return result;
}
static void add(Dataset& data,Quad value){
 data.emplace(std::move(value));
 require(data.size()<=quad_limit,"RDF dataset exceeds profile quad limit");
}
static Quad object_value(Quad value,const J& object){
 require(object.is_object(),"Expanded RDF property values must be node or value objects");
 if(object.contains("@id")){
  require(object.size()==1,"Embedded expanded RDF nodes require an explicit separate declaration");
  value.object=term_id(object.at("@id"),true);
  return value;
 }
 const bool typed=object.contains("@type"),tagged=object.contains("@language");
 require(object.size()==1+typed+tagged&&!(typed&&tagged),"Unsupported expanded RDF value");
 const auto& lexical=object.at("@value");
 value.literal=true;
 if(lexical.is_string()){
  value.object=lexical.get<std::string>();
  value.datatype=typed?term_id(object.at("@type"),false):iri(xsd,"string");
  if(tagged){
   value.language=language_tag(object.at("@language"));
   value.datatype=iri(rdf,"langString");
  }
 }else if(!typed&&!tagged&&lexical.is_boolean()){
  value.object=lexical.get<bool>()?"true":"false";
  value.datatype=iri(xsd,"boolean");
 }else if(!typed&&!tagged&&lexical.is_number_integer()&&std::abs(lexical.get<double>())<=SAFE){
  value.object=lexical.dump();
  value.datatype=iri(xsd,"integer");
 }else{
  require(false,"Use explicit datatype and string lexical form for exact RDF values");
 }
 require(value.object.size()<=4096,"RDF literal length exceeds profile");
 require(value.datatype!=iri(rdf,"langString")||tagged,"RDF language string requires a language tag");
 return value;
}
static void expanded_nodes(Dataset& data,const J& entries,const std::string& graph){
 require(entries.is_array(),"Expected an expanded JSON-LD array");
 for(const auto& node:entries){
  require(node.is_object(),"Expected an expanded RDF node");
  if(node.contains("@graph")){
   require(graph.empty()&&node.size()==2&&node.at("@graph").is_array()&&!node.at("@graph").empty(),
           "Expected a non-empty top-level named graph");
   expanded_nodes(data,node.at("@graph"),term_id(node.at("@id"),false));
   continue;
  }
  const auto subject=term_id(node.at("@id"),true);
  for(auto field=node.begin();field!=node.end();++field){
   if(field.key()=="@id")continue;
   require(field.value().is_array(),"Expanded RDF predicates require value arrays");
   if(field.key()=="@type"){
    for(const auto& value:field.value())
     add(data,{graph,subject,iri(rdf,"type"),term_id(value,false),{},{}});
   }else{
    const auto predicate=term_id(field.key(),false);
    for(const auto& value:field.value())add(data,object_value({graph,subject,predicate,{},{},{}},value));
   }
  }
 }
}
static Dataset expanded_jsonld(const std::string& text){
 Dataset data;
 expanded_nodes(data,J::parse(text),"");
 require(!data.empty(),"Empty RDF dataset");
 return data;
}
static J expanded_jsonld(const Dataset& data){
 std::map<std::string,std::map<std::string,J>> graphs;
 for(const auto& quad:data){
  auto& node=graphs[quad.graph][quad.subject];
  if(node.is_null())node={{"@id",quad.subject}};
  if(quad.predicate==iri(rdf,"type")&&!quad.literal){
   node["@type"].push_back(quad.object);
  }else if(!quad.literal){
   node[quad.predicate].push_back({{"@id",quad.object}});
  }else{
   J value={{"@value",quad.object}};
   if(!quad.language.empty())value["@language"]=quad.language;
   else if(quad.datatype!=iri(xsd,"string"))value["@type"]=quad.datatype;
   node[quad.predicate].push_back(std::move(value));
  }
 }
 J result=J::array();
 for(auto& [graph,nodes]:graphs){
  J list=J::array();
  for(auto& [id,node]:nodes)list.push_back(std::move(node));
  if(graph.empty())result=std::move(list);
  else result.push_back({{"@id",graph},{"@graph",std::move(list)}});
 }
 return result;
}

static void utf8(std::string& value,std::uint32_t point){
 require(point<=0x10ffff&&(point<0xd800||point>0xdfff),"Invalid RDF Unicode escape");
 if(point<0x80){value.push_back(static_cast<char>(point));return;}
 if(point<0x800){
  value.push_back(static_cast<char>(0xc0|(point>>6)));
 }else{
  if(point<0x10000)value.push_back(static_cast<char>(0xe0|(point>>12)));
  else{
   value.push_back(static_cast<char>(0xf0|(point>>18)));
   value.push_back(static_cast<char>(0x80|((point>>12)&0x3f)));
  }
  value.push_back(static_cast<char>(0x80|((point>>6)&0x3f)));
 }
 value.push_back(static_cast<char>(0x80|(point&0x3f)));
}

class QuadLine {
 std::string_view text;
 std::size_t next=0;
 char peek()const{return next<text.size()?text[next]:'\0';}
 char take(){
  require(next<text.size(),"Unexpected end of N-Quads line");
  return text[next++];
 }
 bool whitespace(){
  const auto start=next;
  while(peek()==' '||peek()=='\t')++next;
  return start!=next;
 }
 void separator(){require(whitespace(),"Expected N-Quads term separator");}
 void escaped(std::string& value,bool literal){
  const auto kind=take();
  if(kind=='u'||kind=='U'){
   std::uint32_t point=0;
   for(int i=0;i<(kind=='u'?4:8);++i){
    const int nibble=hex_digit(take());
    require(nibble>=0,"Invalid N-Quads Unicode escape");
    point=(point<<4)|static_cast<unsigned>(nibble);
   }
   utf8(value,point);
   return;
  }
  require(literal,"IRI escapes require a Unicode scalar");
  switch(kind){
   case 't':value+='\t';break;
   case 'b':value+='\b';break;
   case 'n':value+='\n';break;
   case 'r':value+='\r';break;
   case 'f':value+='\f';break;
   case '"':case '\'':case '\\':value+=kind;break;
   default:require(false,"Invalid N-Quads literal escape");
  }
 }
 std::string quoted(char ending,bool literal){
  std::string result;
  for(char c=take();c!=ending;c=take()){
   if(c=='\\')escaped(result,literal);
   else result+=c;
  }
  return result;
 }
 std::string resource(bool blank){
  if(peek()=='<'){
   take();
   return term_id(quoted('>',false),false);
  }
  require(blank&&take()=='_'&&take()==':',"Expected an RDF resource");
  std::string label="_:";
  while(peek()&&peek()!='.'&&peek()!=' '&&peek()!='\t')label+=take();
  return term_id(label,true);
 }
public:
 explicit QuadLine(std::string_view source):text(source){}
 void append(Dataset& data){
  whitespace();
  if(next==text.size()||peek()=='#')return;
  Quad value;
  value.subject=resource(true);separator();
  value.predicate=resource(false);separator();
  if(peek()=='"'){
   take();
   value.literal=true;
   value.object=quoted('"',true);
   require(value.object.size()<=4096,"RDF literal length exceeds profile");
   value.datatype=iri(xsd,"string");
   if(peek()=='@'){
    take();
    std::string language;
    while(peek()&&peek()!='.'&&peek()!=' '&&peek()!='\t')language+=take();
    value.language=language_tag(language);
    value.datatype=iri(rdf,"langString");
   }else if(peek()=='^'){
    require(take()=='^'&&take()=='^',"Invalid N-Quads literal datatype");
    value.datatype=resource(false);
    require(value.datatype!=iri(rdf,"langString"),"RDF language string requires a language tag");
   }
  }else{
   value.object=resource(true);
  }
  const bool split=whitespace();
  if(peek()!='.'){
   require(split,"Expected RDF graph separator");
   value.graph=resource(false);
   whitespace();
  }
  require(take()=='.',"Expected N-Quads statement terminator");
  whitespace();
  require(next==text.size()||peek()=='#',"Unexpected trailing N-Quads input");
  add(data,std::move(value));
 }
};

static Dataset parse_nquads(const std::string& text){
 (void)J(text).dump();
 Dataset result;
 const std::string_view input(text);
 std::size_t start=0;
 while(start<input.size()){
  auto end=input.find_first_of("\r\n",start);
  if(end==std::string_view::npos)end=input.size();
  QuadLine(input.substr(start,end-start)).append(result);
  start=end;
  while(start<input.size()&&(input[start]=='\r'||input[start]=='\n'))++start;
 }
 require(!result.empty(),"Empty RDF dataset");
 return result;
}
static std::string print_nquads(const Dataset& data){
 const auto resource=[](const std::string& id){return id.compare(0,2,"_:")==0?id:"<"+id+">";};
 std::string result;
 for(const auto& quad:data){
  result+=resource(quad.subject)+" "+resource(quad.predicate)+" ";
  if(quad.literal){
   result+=J(quad.object).dump();
   if(!quad.language.empty())result+="@"+quad.language;
   else if(quad.datatype!=iri(xsd,"string"))result+="^^"+resource(quad.datatype);
  }else result+=resource(quad.object);
  if(!quad.graph.empty())result+=" "+resource(quad.graph);
  result+=" .\n";
 }
 return result;
}

// Serialize already projected and authorized slices. Export nodes are local
// to this document. The recorded assertion ID remains a stable literal.
static J assertion_export(const J& scope,I revision,double from,double to,const J& rows){
 constexpr const char* vocab="urn:raftdb:vocab:";
 const auto graph="urn:raftdb:assertions:"+scope.at("tenant").get<std::string>()+":"+
  scope.at("catalog").get<std::string>()+":"+scope.at("version").get<std::string>();
 const std::string export_node="_:export";
 Dataset data;
 const auto resource=[&](const std::string& node,const std::string& predicate,const std::string& object){
  add(data,{graph,node,predicate,object,{},{}});
 };
 const auto emit=[&](const std::string& node,const char* name,const J& value){
  const auto type=value.is_string()?"string":value.is_boolean()?"boolean":"integer";
  add(data,{graph,node,iri(vocab,name),value.is_string()?value.get<std::string>():value.dump(),iri(xsd,type),{},true});
 };
 resource(export_node,iri(rdf,"type"),iri(vocab,"AssertionExport"));
 for(const char* field:{"tenant","catalog","version","predicate","entity","direction"})emit(export_node,field,scope.at(field));
 emit(export_node,"revision",revision);
 emit(export_node,"validFromMillis",static_cast<I>(from));
 if(to!=INF)emit(export_node,"validToMillis",static_cast<I>(to));
 emit(export_node,"includeRetracted",scope.value("includeRetracted",false));
 std::size_t next=0;
 std::set<std::string> emitted_rows;
 for(const auto& row:rows){
  // Query plans can surface the same temporal assertion through duplicate joins.
  // RDF assertion exports are sets, so serialize each identical row only once.
  if(!emitted_rows.emplace(row.dump()).second)continue;
  const auto node="_:slice"+std::to_string(++next);
  resource(export_node,iri(vocab,"slice"),node);
  resource(node,iri(rdf,"type"),iri(vocab,"AssertionSlice"));
  emit(node,"validFromMillis",row.at("validFrom"));
  if(!row.at("validTo").is_null())emit(node,"validToMillis",row.at("validTo"));
  const auto& values=row.at("values");
  for(const char* field:{"assertion","subject","predicate","object","direction","asserted","source","recordedBy","recordingRevision"})
   if(values.contains(field))emit(node,field,values.at(field));
 }
 const auto& format=scope.at("format");
 auto document=format==jsonld_format?expanded_jsonld(data):J(print_nquads(data));
 return {{"revision",revision},{"format",format},{"profile",assertion_export_profile},{"document",std::move(document)}};
}
static Dataset parse(const std::string& source,const std::string& format){
 if(format==jsonld_format)return expanded_jsonld(source);
 require(format==nquads_format,"Unsupported RDF interchange format");
 return parse_nquads(source);
}

class ModelGraph {
 std::map<std::string,std::vector<const Quad*>> nodes;
 std::set<const Quad*> consumed;
public:
 explicit ModelGraph(const Dataset& data){
  for(const auto& quad:data)nodes[quad.subject].push_back(&quad);
 }
 std::vector<std::string> subjects()const{
  std::vector<std::string> result;
  for(const auto& node:nodes)result.push_back(node.first);
  return result;
 }
 std::vector<const Quad*> values(const std::string& subject,const std::string& predicate){
  std::vector<const Quad*> result;
  const auto found=nodes.find(subject);
  if(found==nodes.end())return result;
  for(const auto* quad:found->second){
   if(quad->predicate!=predicate)continue;
   result.push_back(quad);
   consumed.insert(quad);
  }
  return result;
 }
 bool declaration(const std::string& subject,const std::string& type){
  const auto found=nodes.find(subject);
  if(found==nodes.end())return false;
  bool declared=false;
  for(const auto* quad:found->second){
   if(quad->predicate!=iri(rdf,"type")||quad->literal||quad->object!=type)continue;
   consumed.insert(quad);
   declared=true;
  }
  return declared;
 }
 const Quad* one(const std::string& subject,const std::string& predicate,bool mandatory=false){
  auto found=values(subject,predicate);
  if(found.empty()){
   require(!mandatory,"Missing RDF model term");
   return nullptr;
  }
  for(const auto* value:found){
   require(value->literal==found.front()->literal&&value->object==found.front()->object&&
           value->language==found.front()->language&&value->datatype==found.front()->datatype,
           "Conflicting RDF values for one model field");
  }
  return found.front();
 }
 std::string named(const std::string& subject,const std::string& predicate){
  auto value=one(subject,predicate,true);
  require(!value->literal,"Expected an RDF resource");
  return term_id(value->object,false);
 }
 std::vector<std::string> iri_list(const std::string& head,const std::string& expected_graph,
                                   std::size_t maximum=64){
  std::vector<std::string> result;
  std::set<std::string> visited;
  auto current=term_id(head,true);
  const auto nil=iri(rdf,"nil"),first=iri(rdf,"first"),rest=iri(rdf,"rest");
  while(current!=nil){
   require(visited.emplace(current).second,"Cyclic SHACL RDF list");
   require(result.size()<maximum,"SHACL sh:in list exceeds 64 values");
   auto first_values=values(current,first),rest_values=values(current,rest);
   require(first_values.size()==1&&rest_values.size()==1,"Malformed SHACL RDF list cell");
   const auto* item=first_values.front();
   const auto* tail=rest_values.front();
   require(item->graph==expected_graph&&tail->graph==expected_graph,
           "SHACL sh:in RDF list must stay in the property shape graph");
   require(!item->literal,"SHACL sh:in values must be named IRIs");
   auto identifier=term_id(item->object,false);
   require(identifier.size()<=100,"SHACL sh:in value exceeds relationship endpoint limit");
   result.push_back(std::move(identifier));
   require(!tail->literal,"SHACL RDF list rest must be a resource");
   current=term_id(tail->object,true);
  }
  return result;
 }
 std::vector<const Quad*> literal_list(const std::string& head,const std::string& expected_graph,
                                       std::size_t maximum=64){
  std::vector<const Quad*> result;
  std::set<std::string> visited;
  auto current=term_id(head,true);
  const auto nil=iri(rdf,"nil"),first=iri(rdf,"first"),rest=iri(rdf,"rest");
  while(current!=nil){
   require(visited.emplace(current).second,"Cyclic SHACL RDF list");
   require(result.size()<maximum,"SHACL sh:in list exceeds 64 values");
   auto first_values=values(current,first),rest_values=values(current,rest);
   require(first_values.size()==1&&rest_values.size()==1,"Malformed SHACL RDF list cell");
   const auto* item=first_values.front();
   const auto* tail=rest_values.front();
   require(item->graph==expected_graph&&tail->graph==expected_graph,
           "SHACL sh:in RDF list must stay in the property shape graph");
   result.push_back(item);
   require(!tail->literal,"SHACL RDF list rest must be a resource");
   current=term_id(tail->object,true);
  }
  return result;
 }
 void verify_complete()const{
  for(const auto& node:nodes)for(const auto* quad:node.second){
   if(consumed.count(quad))continue;
   throw std::runtime_error("Unsupported RDF statement on "+quad->subject+" using "+quad->predicate);
  }
 }
};

static std::string lexical(const Quad& quad){
 require(quad.literal,"Expected an RDF literal");
 return quad.object;
}
static std::string catalog_id(ModelGraph& graph,const std::string& term){
 term_id(term,false);
 const auto value=graph.one(term,stable_id_predicate);
 if(value){
  require(value->datatype==iri(xsd,"string"),"Stable RDF ID must be an xsd:string");
  return native_domain::sec_name(lexical(*value));
 }
 auto separator=term.find_last_of("#/:");
 return native_domain::sec_name(term.substr(separator+1));
}
static std::string display_label(ModelGraph& graph,const std::string& term,const std::string& fallback){
 const auto labels=graph.values(term,iri(rdfs,"label"));
 const Quad* display=nullptr;
 for(const auto* label:labels){
  require(label->literal&&(label->datatype==iri(xsd,"string")||label->datatype==iri(rdf,"langString")),
          "RDF labels require string literals");
  if(!display||(display->language.size()&&!label->language.size()))display=label;
 }
 if(!display)return fallback;
 auto label=lexical(*display);
 require(!label.empty()&&label.size()<=120,"RDF label length exceeds catalog limits");
 for(unsigned char c:label)require(c>=32&&c!=127,"Invalid RDF display label");
 return label;
}
static void metadata(ModelGraph& graph,const std::string& term){
 for(const auto& predicate:{iri(rdfs,"comment"),iri(owl,"versionIRI"),iri(owl,"versionInfo"),
      std::string("http://www.w3.org/ns/prov#wasDerivedFrom"),std::string("http://purl.org/dc/terms/source"),
      std::string("http://purl.org/dc/terms/created"),std::string("http://purl.org/dc/terms/modified")})
  (void)graph.values(term,predicate);
}
static std::string datatype(const std::string& identifier){
 const std::map<std::string,std::string> supported={
  {iri(xsd,"string"),"string"},{iri(xsd,"integer"),"bigint"},
  {iri(xsd,"boolean"),"boolean"},{iri(xsd,"double"),"number"},{iri(xsd,"decimal"),"decimal"},
  {iri(xsd,"base64Binary"),"bytes"},{iri(xsd,"date"),"date"},{iri(xsd,"time"),"time"},
  {iri(xsd,"dateTimeStamp"),"instant"},{"urn:raftdb:vocab:ianaTimeZone","zone"}
 };
 auto found=supported.find(identifier);
 if(found==supported.end())throw std::runtime_error("Unsupported RDF datatype "+identifier);
 return found->second;
}
static std::string generated_id(const char* prefix,const J& parts){
 std::uint64_t hash=14695981039346656037ull;
 for(const unsigned char c:parts.dump()){
  hash^=c;
  hash*=1099511628211ull;
 }
 constexpr char digits[]="0123456789abcdef";
 std::string text(16,'0');
 for(auto out=text.rbegin();out!=text.rend();++out){
  *out=digits[hash&15];
  hash>>=4;
 }
 return std::string(prefix)+text;
}
static int count_literal(const Quad& count){
 const auto text=lexical(count);
 require(count.datatype==iri(xsd,"integer")&&!text.empty(),"SHACL count requires an xsd:integer literal");
 const char* first=text.data()+int(text[0]=='+');
 const char* end=text.data()+text.size();
 int value=0;
 const auto parsed=std::from_chars(first,end,value);
 require(parsed.ec==std::errc()&&parsed.ptr==end&&value>=0&&value<=64,"SHACL count exceeds supported range");
 return value;
}
static J numeric_bound(const Quad& bound,const std::string& property_type){
 require(bound.literal,"SHACL numeric bounds require literal values");
 const std::string expected=property_type=="decimal"?iri(xsd,"decimal"):
                           property_type=="bigint"?iri(xsd,"integer"):std::string{};
 require(!expected.empty()&&bound.datatype==expected,
         "SHACL numeric bound datatype must match an xsd:decimal or xsd:integer property range");
 const auto kind=property_type=="decimal"?typed_values::Kind::decimal:typed_values::Kind::bigint;
 auto value=typed_values::encode(kind,bound.object);
 require(static_cast<bool>(typed_values::scalar(value)),"Invalid SHACL numeric bound lexical form");
 return value;
}
static bool value_matches_datatype(const J& value,const std::string& identifier){
 if(identifier==iri(xsd,"string"))return value.is_string();
 const auto scalar=typed_values::scalar(value);
 if(identifier==iri(xsd,"decimal"))return scalar&&scalar.kind==typed_values::Kind::decimal;
 if(identifier==iri(xsd,"integer"))return scalar&&scalar.kind==typed_values::Kind::bigint;
 return false;
}
static bool same_literal_term(const J& left,const J& right,const std::string& identifier){
 if(!value_matches_datatype(left,identifier)||!value_matches_datatype(right,identifier))return false;
 if(identifier==iri(xsd,"string"))return left==right;
 const auto a=typed_values::scalar(left),b=typed_values::scalar(right);
 return a.kind==b.kind&&a.text==b.text;
}
static std::size_t string_length_bound(const Quad& bound){
 require(bound.literal&&bound.datatype==iri(xsd,"integer"),
         "SHACL string length bounds require xsd:integer literals");
 std::string_view text=bound.object;
 if(!text.empty()&&text.front()=='+')text.remove_prefix(1);
 require(!text.empty(),"Invalid SHACL string length bound");
 std::size_t value=0;
 const auto parsed=std::from_chars(text.data(),text.data()+text.size(),value);
 require(parsed.ec==std::errc()&&parsed.ptr==text.data()+text.size()&&value<=4096,
         "SHACL string length bound must be from 0 through 4096");
 return value;
}
static std::size_t string_codepoints(std::string_view text){
 std::size_t count=0;
 for(std::size_t i=0;i<text.size();){
  const auto lead=static_cast<unsigned char>(text[i]);
  std::size_t width=0;
  if(lead<=0x7f)width=1;
  else if(lead>=0xc2&&lead<=0xdf)width=2;
  else if(lead>=0xe0&&lead<=0xef)width=3;
  else if(lead>=0xf0&&lead<=0xf4)width=4;
  else require(false,"Invalid UTF-8 string value");
  require(i+width<=text.size(),"Invalid UTF-8 string value");
  for(std::size_t j=1;j<width;++j)
   require((static_cast<unsigned char>(text[i+j])&0xc0)==0x80,"Invalid UTF-8 string value");
  if(width==3){
   const auto second=static_cast<unsigned char>(text[i+1]);
   require((lead!=0xe0||second>=0xa0)&&(lead!=0xed||second<=0x9f),"Invalid UTF-8 string value");
  }else if(width==4){
   const auto second=static_cast<unsigned char>(text[i+1]);
   require((lead!=0xf0||second>=0x90)&&(lead!=0xf4||second<=0x8f),"Invalid UTF-8 string value");
  }
  i+=width;
  ++count;
 }
 return count;
}
struct StringPatternToken{bool any=false,negated=false;char quantifier=' ';std::vector<std::pair<std::uint32_t,std::uint32_t>> ranges;};
static std::vector<std::uint32_t> string_pattern_codepoints(std::string_view text){
 std::vector<std::uint32_t> result;
 for(std::size_t i=0;i<text.size();){
  const auto lead=static_cast<unsigned char>(text[i]);std::size_t width=0;std::uint32_t cp=0;
  if(lead<=0x7f){width=1;cp=lead;}else if(lead>=0xc2&&lead<=0xdf){width=2;cp=lead&0x1f;}
  else if(lead>=0xe0&&lead<=0xef){width=3;cp=lead&0x0f;}else if(lead>=0xf0&&lead<=0xf4){width=4;cp=lead&0x07;}
  else require(false,"Invalid UTF-8 string value");
  require(i+width<=text.size(),"Invalid UTF-8 string value");
  for(std::size_t j=1;j<width;++j){const auto b=static_cast<unsigned char>(text[i+j]);require((b&0xc0)==0x80,"Invalid UTF-8 string value");cp=(cp<<6)|(b&0x3f);}
  if(width==3){const auto b=static_cast<unsigned char>(text[i+1]);require((lead!=0xe0||b>=0xa0)&&(lead!=0xed||b<=0x9f),"Invalid UTF-8 string value");}
  if(width==4){const auto b=static_cast<unsigned char>(text[i+1]);require((lead!=0xf0||b>=0x90)&&(lead!=0xf4||b<=0x8f),"Invalid UTF-8 string value");}
  result.push_back(cp);i+=width;
 }
 return result;
}
struct StringPattern{bool anchor_start=false,anchor_end=false;std::vector<StringPatternToken> tokens;};
static StringPattern parse_string_pattern(std::string_view pattern){
 require(pattern.size()<=128,"SHACL sh:pattern exceeds 128 UTF-8 bytes");
 const auto cps=string_pattern_codepoints(pattern);
 for(const auto cp:cps)require(cp>=0x20&&cp<=0x7e,"SHACL sh:pattern syntax must be printable ASCII");
 StringPattern out;std::size_t i=0;if(i<cps.size()&&cps[i]=='^'){out.anchor_start=true;++i;}
 std::size_t end=cps.size();
 if(end>i&&cps[end-1]==36){
  std::size_t escapes=0;
  for(std::size_t p=end-1;p>i&&cps[p-1]=='\\';--p)++escapes;
  if((escapes&1)==0){out.anchor_end=true;--end;}
 }
 while(i<end){
  StringPatternToken t;auto cp=cps[i++];
  if(cp=='.')t.any=true;
  else if(cp=='['){
   if(i<end&&cps[i]=='^'){t.negated=true;++i;}bool any=false;
   while(i<end&&cps[i]!=']'){
    auto lo=cps[i++];require(lo!='\\',"Escapes in SHACL sh:pattern character classes are unsupported");require(lo!='[',"Nested character classes in SHACL sh:pattern are unsupported");auto hi=lo;
    if(i+1<end&&cps[i]=='-'&&cps[i+1]!=']'){++i;hi=cps[i++];if(hi=='[')require(false,"Nested character classes in SHACL sh:pattern are unsupported");require(hi!='\\'&&lo<=hi,"Invalid SHACL sh:pattern character range");}
    t.ranges.emplace_back(lo,hi);any=true;
   }
   require(i<end&&cps[i]==']'&&any,"Invalid or empty SHACL sh:pattern character class");++i;
  }else if(cp=='\\'){
   require(i<end,"Trailing escape in SHACL sh:pattern");cp=cps[i++];
   require(cp=='\\'||cp=='.'||cp=='^'||cp==36||cp=='*'||cp=='+'||cp=='?'||cp=='['||cp==']'||cp=='-'||cp=='('||cp==')'||cp=='|',"Unsupported SHACL sh:pattern escape");
   t.ranges.emplace_back(cp,cp);
  }else{
   require(cp!='^'&&cp!=36&&cp!='*'&&cp!='+'&&cp!='?'&&cp!='{'&&cp!='}'&&cp!='('&&cp!=')'&&cp!='|',"SHACL sh:pattern groups, alternation and counted repetitions are unsupported");
   t.ranges.emplace_back(cp,cp);
  }
  if(i<end&&(cps[i]=='*'||cps[i]=='+'||cps[i]=='?'))t.quantifier=static_cast<char>(cps[i++]);
  out.tokens.push_back(std::move(t));
 }
 return out;
}
static bool string_pattern_token_matches(const StringPatternToken& t,std::uint32_t cp){
 if(t.any)return cp!=0x0a&&cp!=0x0d;bool found=false;for(const auto& r:t.ranges)if(cp>=r.first&&cp<=r.second){found=true;break;}return t.negated?!found:found;
}
static bool string_pattern_matches(std::string_view pattern,std::string_view value){
 const auto p=parse_string_pattern(pattern);const auto cps=string_pattern_codepoints(value);
 if(cps.size()>4096)return false;
 std::vector<unsigned char> state(cps.size()+1,0),next(cps.size()+1,0);
 if(p.anchor_start)state[0]=1;else std::fill(state.begin(),state.end(),1);
 for(const auto& t:p.tokens){
  std::fill(next.begin(),next.end(),0);
  if(t.quantifier=='*'){next=state;for(std::size_t j=1;j<=cps.size();++j)if(next[j-1]&&string_pattern_token_matches(t,cps[j-1]))next[j]=1;}
  else if(t.quantifier=='+'){for(std::size_t j=1;j<=cps.size();++j)if(string_pattern_token_matches(t,cps[j-1])&&(state[j-1]||next[j-1]))next[j]=1;}
  else{if(t.quantifier=='?')next=state;for(std::size_t j=1;j<=cps.size();++j)if(state[j-1]&&string_pattern_token_matches(t,cps[j-1]))next[j]=1;}
  state.swap(next);
 }
 if(p.anchor_end)return state[cps.size()]!=0;
 return std::find(state.begin(),state.end(),static_cast<unsigned char>(1))!=state.end();
}
static J messages(ModelGraph& graph,const std::string& shape,const std::string& shape_graph){
 const auto entries=graph.values(shape,iri(shacl,"message"));
 require(entries.size()<=8,"SHACL message limit exceeded");
 std::set<std::string> languages;
 J result=J::array();
 for(const auto* entry:entries){
  require(entry->graph==shape_graph&&entry->literal,
          "SHACL message must be a literal in its shape graph");
  require(entry->datatype==iri(xsd,"string")||entry->datatype==iri(rdf,"langString"),
          "SHACL message must be an xsd:string or language-tagged string");
  require(entry->object.size()<=512,"SHACL message exceeds 512 UTF-8 bytes");
  require((entry->datatype==iri(rdf,"langString"))==!entry->language.empty(),
          "Invalid SHACL message language tag");
  require(languages.emplace(entry->language).second,"Duplicate SHACL message language tag");
  result.push_back({{"text",entry->object},{"language",entry->language.empty()?J():J(entry->language)}});
 }
 return result;
}
static std::string severity(ModelGraph& graph,const std::string& shape,const std::string& shape_graph){
 const auto entries=graph.values(shape,iri(shacl,"severity"));
 require(entries.size()<=1&&(entries.empty()||(!entries.front()->literal&&entries.front()->graph==shape_graph)),
         "SHACL severity must be a single IRI in its shape graph");
 if(entries.empty())return iri(shacl,"Violation");
 const auto& value=entries.front()->object;
 require(value==iri(shacl,"Info")||value==iri(shacl,"Warning")||value==iri(shacl,"Violation"),
         "SHACL profile supports only sh:Info, sh:Warning, and sh:Violation severities");
 return value;
}

static const Quad* shape_parameter(ModelGraph& graph,const std::string& node,const std::string& predicate,
                                   const std::string& shape_graph){
 const auto values=graph.values(node,predicate);
 require(values.size()<=1&&(values.empty()||values.front()->graph==shape_graph),
         "SHACL parameter must occur once in its shape graph");
 return values.empty()?nullptr:values.front();
}

static bool boolean_parameter(const Quad& value,const std::string& message){
 require(value.literal&&value.language.empty()&&value.datatype==iri(xsd,"boolean"),message.c_str());
 const auto first=value.object.find_first_not_of(" \t\r\n");
 const auto lexical=first==std::string::npos?std::string{}:
  value.object.substr(first,value.object.find_last_not_of(" \t\r\n")-first+1);
 require(lexical=="true"||lexical=="false"||lexical=="1"||lexical=="0",message.c_str());
 return lexical=="true"||lexical=="1";
}

struct Model {
 J definition={{"classes",J::array()},{"properties",J::array()},{"relationships",J::array()},{"rules",J::array()}};
 J shapes=J::array();
 J identifiers=J::object();
};

static Model compile(const Dataset& data){
 ModelGraph graph(data);
 Model result;
 const auto subjects=graph.subjects();
 std::map<std::string,std::string> classes,relationships,properties,property_types,property_classes;
 std::map<std::string,std::pair<std::string,std::string>> endpoint_types;
 const auto register_term=[&](const std::string& term){
  const auto id=catalog_id(graph,term);
  require(!result.identifiers.contains(id),"RDF terms collide on a catalog ID");
  result.identifiers[id]=term;
  metadata(graph,term);
  return J{{"id",id},{"name",display_label(graph,term,id)}};
 };
 for(const auto& term:subjects){
  bool class_type=graph.declaration(term,iri(owl,"Class"));
  class_type=graph.declaration(term,iri(rdfs,"Class"))||class_type;
  if(class_type){
   auto type=register_term(term);
   classes.emplace(term,type.at("id").get<std::string>());
   result.definition["classes"].push_back(std::move(type));
  }
  if(graph.declaration(term,iri(owl,"Ontology"))){
   metadata(graph,term);
   (void)display_label(graph,term,"");
  }
 }
 for(const auto& term:subjects){
  const bool property=graph.declaration(term,iri(owl,"DatatypeProperty"));
  const bool relation=graph.declaration(term,iri(owl,"ObjectProperty"));
  require(!property||!relation,"RDF property must have a single catalog kind");
  if(!property&&!relation)continue;
  const auto domain=classes.at(graph.named(term,iri(rdfs,"domain")));
  const auto range=graph.named(term,iri(rdfs,"range"));
  if(property){
   auto field=register_term(term);
   field["class"]=domain;
   const auto property_type=datatype(range);
   properties.emplace(term,field.at("id").get<std::string>());
   property_types.emplace(field.at("id").get<std::string>(),property_type);
   property_classes.emplace(field.at("id").get<std::string>(),domain);
   field["type"]=property_type;
   result.definition["properties"].push_back(std::move(field));
  }else{
   auto edge=register_term(term);
   relationships.emplace(term,edge.at("id").get<std::string>());
   edge["source"]=domain;
   edge["target"]=classes.at(range);
   endpoint_types.emplace(edge.at("id").get<std::string>(),std::make_pair(domain,classes.at(range)));
   result.definition["relationships"].push_back(std::move(edge));
  }
 }
 std::map<std::string,J> rules;
 const auto rule=[&](J binding){
  const auto id=generated_id("rdf-rule-",binding);
  binding["id"]=id;
  auto [where,added]=rules.emplace(id,binding);
  require(added||where->second==binding,"RDF rule identifier collision");
 };
 const auto hierarchy=[&](const std::string& term,const auto& registry,const char* predicate,const char* kind,
                          bool both,const char* vocabulary){
  for(const auto* value:graph.values(term,iri(vocabulary,predicate))){
   require(!value->literal,"Hierarchy or equivalence requires named RDF terms");
   const auto& child=registry.at(term);
   const auto& parent=registry.at(value->object);
   if(std::string_view(kind)=="subproperty")
    require(endpoint_types.at(child)==endpoint_types.at(parent),"OWL property hierarchy requires matching endpoint classes");
   rule({{"kind",kind},{"child",child},{"parent",parent}});
   if(both)rule({{"kind",kind},{"child",parent},{"parent",child}});
  }
 };
 for(const auto& [term,id]:classes){
  hierarchy(term,classes,"subClassOf","subclass",false,rdfs);
  hierarchy(term,classes,"equivalentClass","subclass",true,owl);
 }
 for(const auto& [term,id]:relationships){
  hierarchy(term,relationships,"subPropertyOf","subproperty",false,rdfs);
  hierarchy(term,relationships,"equivalentProperty","subproperty",true,owl);
  for(const auto* inverse:graph.values(term,iri(owl,"inverseOf"))){
   require(!inverse->literal,"OWL inverse needs a named object property");
   const auto& other=relationships.at(inverse->object);
   rule({{"kind","inverse"},{"relationship",std::min(id,other)},{"inverse",std::max(id,other)}});
  }
  if(graph.declaration(term,iri(owl,"SymmetricProperty")))rule({{"kind","symmetric"},{"relationship",id}});
  if(graph.declaration(term,iri(owl,"TransitiveProperty")))rule({{"kind","transitive"},{"relationship",id}});
 }
 std::map<std::string,std::set<std::string>> class_parents;
 for(const auto& [id,binding]:rules)if(binding.value("kind",std::string())=="subclass")
  class_parents[binding.at("child").get<std::string>()].insert(binding.at("parent").get<std::string>());
 const auto class_is_a=[&](const std::string& child,const std::string& parent){
  std::set<std::string> seen;
  std::vector<std::string> pending{child};
  while(!pending.empty()){
   auto current=std::move(pending.back());pending.pop_back();
   if(current==parent)return true;
   if(!seen.insert(current).second)continue;
   const auto found=class_parents.find(current);
   if(found!=class_parents.end())pending.insert(pending.end(),found->second.begin(),found->second.end());
  }
  return false;
 };
 for(auto& [id,body]:rules)result.definition["rules"].push_back(std::move(body));

 std::set<std::string> shape_ids,qualifiers,logical_operands;
 for(const auto& term:data){
  if(term.predicate==iri(shacl,"qualifiedValueShape")&&!term.literal)qualifiers.insert(term.object);
  if(term.predicate==iri(shacl,"or")||term.predicate==iri(shacl,"xone")||term.predicate==iri(shacl,"and")){
   require(!term.literal,"SHACL logical constraint must point to an RDF list");
   for(const auto* item:graph.literal_list(term.object,term.graph)){
    require(!item->literal,"SHACL logical list members must be shape resources");
    logical_operands.insert(term_id(item->object,true));
   }
  }
  if(term.predicate==iri(shacl,"not")){
   require(!term.literal,"SHACL sh:not must point to a NodeShape");
   logical_operands.insert(term_id(term.object,true));
  }
 }
 const auto qualified_class_for=[&](const std::string& qualifier,const std::string& shape_graph){
  const auto* type=shape_parameter(graph,qualifier,iri(rdf,"type"),shape_graph);
  require(!type||(!type->literal&&type->object==iri(shacl,"NodeShape")),
          "SHACL qualifier must be a node shape");
  const auto* constraint=shape_parameter(graph,qualifier,iri(shacl,"class"),shape_graph);
  require(constraint&&!constraint->literal&&classes.count(constraint->object),
          "SHACL qualified value shape requires one named class");
  return classes.at(constraint->object);
 };
 const auto qualified_siblings=[&](const std::string& property_shape,const std::string& shape_graph,
                                   const std::string& own_qualifier){
  std::set<std::string> sibling_shapes;
  for(const auto& parent:subjects){
   // Leave nested operands untouched so their unsupported declarations fail verify_complete().
   if(qualifiers.count(parent)||logical_operands.count(parent))continue;
   const auto properties=graph.values(parent,iri(shacl,"property"));
   const bool contains_current=std::any_of(properties.begin(),properties.end(),[&](const Quad* value){
    return value->graph==shape_graph&&!value->literal&&value->object==property_shape;
   });
   if(!contains_current)continue;
   std::vector<std::string> parent_siblings;
   for(const auto* sibling:properties){
    if(sibling->graph!=shape_graph||sibling->literal||sibling->object==property_shape)continue;
    const auto* operand=shape_parameter(graph,sibling->object,iri(shacl,"qualifiedValueShape"),shape_graph);
    if(!operand)continue;
    require(!operand->literal,"SHACL qualified value shape must be a node shape");
    if(operand->object!=own_qualifier)parent_siblings.push_back(operand->object);
   }
   if(parent_siblings.empty())continue;
   bool supported_target=false;
   for(const auto& predicate:{iri(shacl,"targetClass"),iri(shacl,"targetSubjectsOf"),
                              iri(shacl,"targetObjectsOf"),iri(shacl,"targetNode")})
    for(const auto* selector:graph.values(parent,predicate))
     if(selector->graph==shape_graph)supported_target=true;
   require(supported_target,
           "SHACL qualified sibling parent must use a supported same-graph target");
   sibling_shapes.insert(parent_siblings.begin(),parent_siblings.end());
  }
  require(sibling_shapes.size()<=16,"SHACL qualified sibling shape limit exceeded");
  J sibling_classes=J::array();
  std::set<std::string> distinct_classes;
  for(const auto& sibling:sibling_shapes){
   for(const auto& statement:data)
    if(statement.subject==sibling&&statement.graph==shape_graph&&
       statement.predicate.rfind(iri(shacl,""),0)==0)
     require(statement.predicate==iri(shacl,"class")||statement.predicate==iri(rdf,"type"),
             "SHACL qualified sibling value shape supports only one named class");
   const auto type=qualified_class_for(sibling,shape_graph);
   if(distinct_classes.emplace(type).second)sibling_classes.push_back(type);
  }
  return sibling_classes;
 };
 for(const auto& term:subjects){
  if(qualifiers.count(term)||logical_operands.count(term))continue;
  const bool declared=graph.declaration(term,iri(shacl,"NodeShape"));
  const auto* target_class=graph.one(term,iri(shacl,"targetClass"));
  const auto subject_targets=graph.values(term,iri(shacl,"targetSubjectsOf"));
  const auto object_targets=graph.values(term,iri(shacl,"targetObjectsOf"));
  const auto node_targets=graph.values(term,iri(shacl,"targetNode"));
  const auto closed_values=graph.values(term,iri(shacl,"closed"));
  const auto ignored_properties=graph.values(term,iri(shacl,"ignoredProperties"));
  require(closed_values.size()<=1,"SHACL sh:closed accepts one boolean value");
  const bool closed=!closed_values.empty()&&
                    (closed_values.front()->object=="true"||closed_values.front()->object=="1");
  if(closed)for(const auto& statement:data)
   if(statement.subject==term&&statement.predicate==iri(shacl,"targetClass"))
    require(statement.graph==closed_values.front()->graph,
            "SHACL closed targetClass declarations must share one graph");
  if(!closed_values.empty()){
   const auto& value=*closed_values.front();
   require(value.literal&&value.datatype==iri(xsd,"boolean")&&
           (value.object=="true"||value.object=="false"||value.object=="1"||value.object=="0"),
           "SHACL sh:closed requires one xsd:boolean literal");
   if(closed){
    require(target_class,"SHACL sh:closed supports targetClass NodeShapes only");
    require(value.graph==target_class->graph,"SHACL sh:closed declaration must share the target's graph");
    for(const auto& statement:data)if(statement.subject==term&&statement.predicate==iri(rdf,"type")&&
       statement.object==iri(shacl,"NodeShape"))
     require(statement.graph==target_class->graph,"SHACL NodeShape declaration must share the target's graph");
    require(ignored_properties.empty(),
            "SHACL sh:ignoredProperties is unsupported in the closed profile");
   }
  }
  require(subject_targets.size()+object_targets.size()+std::size_t(target_class!=nullptr)+node_targets.size()<=1,
           "SHACL profile requires one target selector per node shape");
  const bool object_target=!object_targets.empty();
  const bool node_target=!node_targets.empty();
  const auto* target=object_target?object_targets.front():!subject_targets.empty()?subject_targets.front():
   target_class?target_class:node_target?node_targets.front():nullptr;
  require(target||!declared,"SHACL node shape requires a supported target");
  if(!target)continue;
  require(!target->literal,"SHACL target must name a class or object property");
  const std::string target_entity=node_target?term_id(target->object,false):std::string{};
  if(node_target){
   require(target_entity.size()<=100,"SHACL targetNode exceeds entity key limit");
   for(const auto& statement:data)if(statement.subject==term&&
      (statement.predicate==iri(rdf,"type")||statement.predicate==iri(shacl,"targetNode")||
       statement.predicate==iri(shacl,"property")))
    require(statement.graph==target->graph,"SHACL targetNode shape declarations must share one graph");
  }
  const auto target_predicate=(target_class||node_target)?std::string{}:relationships.at(target->object);
  std::string focus_class;
  if(target_class)focus_class=classes.at(target->object);
  else if(!node_target)focus_class=object_target?endpoint_types.at(target_predicate).second:
                                               endpoint_types.at(target_predicate).first;
  term_id(term,false);
  metadata(graph,term);
  (void)display_label(graph,term,"");
  require(graph.values(term,iri(shacl,"message")).empty(),
          "SHACL messages on NodeShape are unsupported; declare them on PropertyShape");
  require(graph.values(term,iri(shacl,"severity")).empty(),
          "SHACL severity on NodeShape is unsupported; declare it on PropertyShape");
  require(graph.values(term,iri(shacl,"or")).empty(),
          "SHACL sh:or is supported only on a relationship PropertyShape");
  require(graph.values(term,iri(shacl,"xone")).empty(),
          "SHACL sh:xone is supported only on a relationship PropertyShape");
  require(graph.values(term,iri(shacl,"and")).empty(),
          "SHACL sh:and is supported only on a relationship PropertyShape");
  require(graph.values(term,iri(shacl,"not")).empty(),
          "SHACL sh:not is supported only on a relationship PropertyShape");
  require(graph.values(term,iri(shacl,"nodeKind")).empty(),
          "SHACL sh:nodeKind is supported only on a PropertyShape");
  auto fields=graph.values(term,iri(shacl,"property"));
  require(!fields.empty(),"SHACL node shape needs a property shape");
  std::vector<std::string> closed_properties;
  for(const auto* field:fields){
   require(!field->literal&&field->graph==target->graph,"SHACL property shape must share its target's graph");
   const auto& property_shape=field->object;
   (void)graph.declaration(property_shape,iri(shacl,"PropertyShape"));
   if(closed)for(const auto& statement:data)if(statement.subject==property_shape&&
      statement.predicate==iri(rdf,"type")&&statement.object==iri(shacl,"PropertyShape"))
    require(statement.graph==field->graph,"SHACL PropertyShape declaration must share the target's graph");
   if(node_target){
    for(const auto& statement:data)
     if(statement.subject==property_shape&&
        (statement.predicate==iri(rdf,"type")||statement.predicate==iri(shacl,"path")))
      require(statement.graph==field->graph,
              "SHACL targetNode PropertyShape declarations must share one graph");
   }
   const auto* disjunction=shape_parameter(graph,property_shape,iri(shacl,"or"),field->graph);
   const auto* exclusive_disjunction=shape_parameter(graph,property_shape,iri(shacl,"xone"),field->graph);
   const auto* conjunction=shape_parameter(graph,property_shape,iri(shacl,"and"),field->graph);
   const auto* negated_shape=shape_parameter(graph,property_shape,iri(shacl,"not"),field->graph);
   // Check every declaration before graph.one selects a representative.
   // Duplicate RDF statements can be otherwise identical except for graph, and
   // the representative's sort order must not decide whether a closed shape is accepted.
   if(closed)for(const auto& statement:data)
    if(statement.subject==property_shape&&statement.predicate==iri(shacl,"path"))
     require(statement.graph==field->graph,
             "SHACL closed path declarations must share one graph");
   const auto* path=graph.one(property_shape,iri(shacl,"path"),true);
   require(path->graph==field->graph&&!path->literal,"SHACL path must be a named property in the shape graph");
   if(closed)require(path->object.compare(0,2,"_:")!=0,
                     "SHACL closed path must be a named property IRI");
   const bool numeric_property=properties.count(path->object)!=0;
   const auto* declared_node_kind=shape_parameter(graph,property_shape,iri(shacl,"nodeKind"),field->graph);
   std::string expected_node_kind;
   if(declared_node_kind){
    expected_node_kind=numeric_property?iri(shacl,"Literal"):iri(shacl,"IRI");
    require(!declared_node_kind->literal&&declared_node_kind->object==expected_node_kind,
            "SHACL sh:nodeKind supports only sh:Literal for datatype properties and sh:IRI for relationship properties");
   }
   if(closed){
    require(path->object.compare(0,2,"_:")!=0,
            "SHACL closed path must be a named property IRI");
    if(numeric_property){
     const auto property=properties.at(path->object);
     require(class_is_a(focus_class,property_classes.at(property)),
             "SHACL closed datatype path must be adopted by the target class or one of its supertypes");
     closed_properties.push_back(property);
    }else{
     const auto path_term=term_id(path->object,false);
     const auto relation=relationships.find(path_term);
     require(relation!=relationships.end(),"SHACL closed path must name an adopted property");
     require(class_is_a(focus_class,endpoint_types.at(relation->second).first),
             "SHACL closed relationship path must be adopted by the target class or one of its supertypes");
     closed_properties.push_back(relation->second);
    }
   }
   bool path_only_closed=closed;
   const std::set<std::string> closed_annotations={iri(rdfs,"label"),iri(rdfs,"comment"),iri(owl,"versionIRI"),iri(owl,"versionInfo"),
      "http://www.w3.org/ns/prov#wasDerivedFrom","http://purl.org/dc/terms/source",
      "http://purl.org/dc/terms/created","http://purl.org/dc/terms/modified"};
   if(closed)for(const auto& statement:data)if(statement.subject==property_shape&&
      statement.predicate!=iri(rdf,"type")&&statement.predicate!=iri(shacl,"path")&&
      !closed_annotations.count(statement.predicate))path_only_closed=false;
   if(path_only_closed){
    metadata(graph,property_shape);
    (void)display_label(graph,property_shape,"");
    continue;
   }
   if(node_target){
    require(!numeric_property,"SHACL targetNode supports relationship PropertyShapes only");
    const auto path_term=term_id(path->object,false);
    require(relationships.count(path_term),"SHACL targetNode path must be a declared relationship");
    const auto inferred_focus=endpoint_types.at(relationships.at(path_term)).first;
    if(focus_class.empty())focus_class=inferred_focus;
    require(inferred_focus==focus_class,"SHACL targetNode properties must share one relationship source class");
   }
   if(numeric_property){
    require(!disjunction,"SHACL sh:or is supported only on a relationship PropertyShape");
    require(!exclusive_disjunction,"SHACL sh:xone is supported only on a relationship PropertyShape");
    require(!conjunction,"SHACL sh:and is supported only on a relationship PropertyShape");
    require(!negated_shape,"SHACL sh:not is supported only on a relationship PropertyShape");
    const auto& property_owner=property_classes.at(properties.at(path->object));
    require(target_class&&(property_owner==focus_class||
            (closed&&declared_node_kind&&class_is_a(focus_class,property_owner))),
            "SHACL datatype property requires a matching sh:targetClass");
   }else{
    require(relationships.count(path->object)!=0,"SHACL path must name a declared relationship or datatype property");
    const auto& path_types=endpoint_types.at(relationships.at(path->object));
    require(focus_class==path_types.first||
            (closed&&declared_node_kind&&class_is_a(focus_class,path_types.first)),
            object_target?"SHACL object target range must match the path's declared source class":
                          "SHACL target and path must share the declared source class");
   }
   const auto id=generated_id("rdf-shape-",J::array({target->graph,term,property_shape}));
   if(!shape_ids.emplace(id).second)continue;
   J shape={{"id",id},{"shapeIri",term},{"propertyShape",property_shape},
            {"graph",target->graph.empty()?J(nullptr):J(target->graph)},
            {"class",focus_class}};
   if(!expected_node_kind.empty())shape["nodeKind"]=expected_node_kind;
   if(numeric_property){
    const auto property_id=properties.at(path->object);
    const auto& property_type=property_types.at(property_id);
    const auto* minimum=shape_parameter(graph,property_shape,iri(shacl,"minInclusive"),field->graph);
    const auto* maximum=shape_parameter(graph,property_shape,iri(shacl,"maxInclusive"),field->graph);
    const auto* min_length=shape_parameter(graph,property_shape,iri(shacl,"minLength"),field->graph);
    const auto* max_length=shape_parameter(graph,property_shape,iri(shacl,"maxLength"),field->graph);
    const auto* pattern=shape_parameter(graph,property_shape,iri(shacl,"pattern"),field->graph);
    const auto* flags=shape_parameter(graph,property_shape,iri(shacl,"flags"),field->graph);
    require(!flags,"SHACL sh:flags are unsupported by the bounded string pattern profile");
    const auto* required=shape_parameter(graph,property_shape,iri(shacl,"hasValue"),field->graph);
    const auto* declared_datatype=shape_parameter(graph,property_shape,iri(shacl,"datatype"),field->graph);
    const auto* allowed_values=shape_parameter(graph,property_shape,iri(shacl,"in"),field->graph);
    const auto* equals_property=shape_parameter(graph,property_shape,iri(shacl,"equals"),field->graph);
    const auto* less_than_property=shape_parameter(graph,property_shape,iri(shacl,"lessThan"),field->graph);
    const auto* less_than_or_equals_property=shape_parameter(graph,property_shape,iri(shacl,"lessThanOrEquals"),field->graph);
    const bool numeric_type=property_type=="decimal"||property_type=="bigint";
    std::string expected_datatype=property_type=="string"?iri(xsd,"string"):
                                  property_type=="decimal"?iri(xsd,"decimal"):
                                  property_type=="bigint"?iri(xsd,"integer"):std::string{};
    if(declared_datatype){
     require(!declared_datatype->literal&&!expected_datatype.empty()&&
             declared_datatype->object==expected_datatype,
             "SHACL sh:datatype must be a named xsd:string, xsd:decimal or xsd:integer IRI matching the adopted property range");
     shape["datatype"]=expected_datatype;
    }
    if(allowed_values){
     require(!allowed_values->literal,"SHACL sh:in must point to an RDF list");
     J allowed=J::array();
     for(const auto* item:graph.literal_list(allowed_values->object,field->graph)){
      require(item->literal&&item->language.empty(),
              "SHACL datatype-property sh:in values must be typed literals without language tags");
      if(property_type=="string"){
       require(item->datatype==iri(xsd,"string"),
               "SHACL datatype-property sh:in literal datatype must match the adopted xsd:string range");
       require(item->object.size()<=4096,"SHACL string sh:in value exceeds supported length");
       allowed.push_back(item->object);
      }else{
       allowed.push_back(numeric_bound(*item,property_type));
      }
     }
     shape["allowedValues"]=std::move(allowed);
    }
    if(equals_property){
     require(!equals_property->literal,"SHACL datatype-property sh:equals must name an adopted property IRI");
     const auto term=term_id(equals_property->object,false);
     require(properties.count(term)!=0,"SHACL datatype-property sh:equals must name an adopted datatype property");
     const auto other_id=properties.at(term);
     require(property_classes.at(other_id)==focus_class,
             "SHACL datatype-property sh:equals must share the focus class");
     require(property_types.at(other_id)==property_type,
             "SHACL datatype-property sh:equals properties must have the same XSD datatype");
     shape["equalsProperty"]=other_id;
    }
    if(less_than_property){
     require(!less_than_property->literal&&numeric_type,
             "SHACL datatype-property sh:lessThan supports adopted xsd:decimal or xsd:integer properties");
     const auto term=term_id(less_than_property->object,false);
     require(properties.count(term)!=0,"SHACL datatype-property sh:lessThan must name an adopted datatype property");
     const auto other_id=properties.at(term);
     require(property_classes.at(other_id)==focus_class,
             "SHACL datatype-property sh:lessThan must share the focus class");
     require(property_types.at(other_id)==property_type,
             "SHACL datatype-property sh:lessThan properties must have the same numeric XSD datatype");
     shape["lessThanProperty"]=other_id;
    }
    if(less_than_or_equals_property){
     require(!less_than_or_equals_property->literal&&numeric_type,
             "SHACL datatype-property sh:lessThanOrEquals supports adopted xsd:decimal or xsd:integer properties");
     const auto term=term_id(less_than_or_equals_property->object,false);
     require(properties.count(term)!=0,
             "SHACL datatype-property sh:lessThanOrEquals must name an adopted datatype property");
     const auto other_id=properties.at(term);
     require(property_classes.at(other_id)==focus_class,
             "SHACL datatype-property sh:lessThanOrEquals must share the focus class");
     require(property_types.at(other_id)==property_type,
             "SHACL datatype-property sh:lessThanOrEquals properties must have the same numeric XSD datatype");
     shape["lessThanOrEqualsProperty"]=other_id;
    }
    if(pattern){
     require(property_type=="string"&&!minimum&&!maximum,
             "SHACL sh:pattern supports only adopted xsd:string properties");
     require(pattern->literal&&pattern->graph==field->graph&&pattern->datatype==iri(xsd,"string")&&pattern->language.empty(),
             "SHACL sh:pattern must be one xsd:string literal without a language tag");
     (void)parse_string_pattern(pattern->object);
     shape["pattern"]=pattern->object;
    }
    if(min_length||max_length)
     require(property_type=="string"&&!minimum&&!maximum,
             "SHACL string length bounds require an xsd:string property and no numeric bounds");
    else if(property_type=="string")
     require(!minimum&&!maximum&&(required||declared_datatype||allowed_values||equals_property||pattern||declared_node_kind),
             "SHACL xsd:string property requires hasValue, datatype, sh:in, sh:equals, sh:pattern or string length facets");
    else if(!numeric_type){
     require(!minimum&&!maximum,
             "SHACL inclusive numeric bounds support only adopted xsd:decimal or xsd:integer properties");
     require(node_kind_only_shape(shape)&&!min_length&&!max_length&&!pattern&&!required&&
             !declared_datatype&&!allowed_values&&!equals_property&&!less_than_property&&
             !less_than_or_equals_property,
             "Other adopted datatype ranges support only a standalone sh:nodeKind sh:Literal declaration");
    }else{
     require(minimum||maximum||required||declared_datatype||allowed_values||equals_property||less_than_property||less_than_or_equals_property||declared_node_kind,
             "SHACL numeric property requires datatype, hasValue, sh:in, sh:equals, sh:lessThan, sh:lessThanOrEquals or inclusive numeric bounds");
    }
    require(!disjunction,"SHACL sh:or is supported only on a relationship PropertyShape");
    require(graph.values(property_shape,iri(shacl,"class")).empty()&&
            graph.values(property_shape,iri(shacl,"minCount")).empty()&&
            graph.values(property_shape,iri(shacl,"maxCount")).empty()&&
            graph.values(property_shape,iri(shacl,"disjoint")).empty()&&
            graph.values(property_shape,iri(shacl,"qualifiedValueShape")).empty()&&
            graph.values(property_shape,iri(shacl,"qualifiedMinCount")).empty()&&
            graph.values(property_shape,iri(shacl,"qualifiedMaxCount")).empty(),
            "SHACL datatype property profile supports exact datatype, hasValue, sh:in, same-range sh:equals/sh:lessThan/sh:lessThanOrEquals, inclusive numeric bounds, string pattern or string length facets");
    if(required){
     require(required->literal&&required->language.empty(),
             "SHACL datatype property hasValue must be a typed literal without a language tag");
     if(property_type=="string"){
      require(required->datatype==iri(xsd,"string"),
              "SHACL xsd:string property hasValue must use xsd:string");
      require(required->object.size()<=4096,"SHACL string hasValue exceeds supported length");
      shape["hasValue"]=required->object;
     }else{
      shape["hasValue"]=numeric_bound(*required,property_type);
     }
    }
    shape["property"]=property_id;
    shape["propertyType"]=property_type;
    if(numeric_type){
     if(minimum)shape["minInclusive"]=numeric_bound(*minimum,property_type);
     if(maximum)shape["maxInclusive"]=numeric_bound(*maximum,property_type);
     if(minimum&&maximum){
      const auto low=typed_values::scalar(shape.at("minInclusive"));
      const auto high=typed_values::scalar(shape.at("maxInclusive"));
      require(typed_values::compare(low,high)<=0,"Invalid SHACL inclusive numeric bounds");
     }
    }else{
     if(min_length)shape["minLength"]=string_length_bound(*min_length);
     if(max_length)shape["maxLength"]=string_length_bound(*max_length);
     require(shape.value("minLength",std::size_t(0))<=shape.value("maxLength",std::size_t(4096)),
             "Invalid SHACL string length bounds");
    }
   }else{
    require(!shape_parameter(graph,property_shape,iri(shacl,"datatype"),field->graph),
            "SHACL sh:datatype is supported only on adopted datatype-property paths");
    require(!shape_parameter(graph,property_shape,iri(shacl,"pattern"),field->graph),
            "SHACL sh:pattern supports only adopted xsd:string properties");
    require(!shape_parameter(graph,property_shape,iri(shacl,"flags"),field->graph),
            "SHACL sh:flags are unsupported by the bounded string pattern profile");
    shape["predicate"]=relationships.at(path->object);
    if(disjunction){
     require(!disjunction->literal&&disjunction->graph==field->graph,
             "SHACL sh:or must point to a list in the property shape graph");
     std::vector<std::string> operands;
     for(const auto* item:graph.literal_list(disjunction->object,field->graph)){
      require(!item->literal,"SHACL sh:or list members must be shape resources");
      operands.push_back(term_id(item->object,true));
     }
     require(operands.size()>=2&&operands.size()<=8,
             "SHACL relationship sh:or requires 2 through 8 class alternatives");
     J alternatives=J::array();std::set<std::string> unique;
     for(const auto& operand:operands){
      for(const auto& statement:data)if(statement.subject==operand)
       require(statement.graph==field->graph&&(statement.predicate==iri(rdf,"type")||statement.predicate==iri(shacl,"class")),
               "SHACL sh:or alternatives support only one named sh:class");
      const auto kinds=graph.values(operand,iri(rdf,"type"));
      require(kinds.empty()||(kinds.size()==1&&kinds.front()->graph==field->graph&&
              !kinds.front()->literal&&kinds.front()->object==iri(shacl,"NodeShape")),
              "SHACL sh:or alternative must be a same-graph NodeShape");
      const auto classes_for_operand=graph.values(operand,iri(shacl,"class"));
      require(classes_for_operand.size()==1&&classes_for_operand.front()->graph==field->graph&&
              !classes_for_operand.front()->literal&&classes.count(classes_for_operand.front()->object),
              "SHACL sh:or alternative requires exactly one named catalog class");
      const auto class_id=classes.at(classes_for_operand.front()->object);
      require(unique.emplace(class_id).second,"SHACL sh:or class alternatives must be distinct");
      alternatives.push_back(class_id);
     }
     shape["orClasses"]=std::move(alternatives);
    }
    require(!(conjunction&&(disjunction||exclusive_disjunction)),
            "SHACL relationship sh:and cannot be combined with sh:or or sh:xone");
    require(!(negated_shape&&(disjunction||exclusive_disjunction||conjunction)),
            "SHACL relationship sh:not cannot be combined with sh:or, sh:xone or sh:and");
    if(negated_shape){
     require(!negated_shape->literal&&negated_shape->graph==field->graph,
             "SHACL sh:not must reference a same-graph NodeShape");
     const auto excluded=term_id(negated_shape->object,true);
     for(const auto& statement:data)if(statement.subject==excluded)
      require(statement.graph==field->graph&&(statement.predicate==iri(rdf,"type")||statement.predicate==iri(shacl,"class")),
              "SHACL sh:not supports only one named sh:class");
     const auto kinds=graph.values(excluded,iri(rdf,"type"));
     require(kinds.empty()||(kinds.size()==1&&kinds.front()->graph==field->graph&&
             !kinds.front()->literal&&kinds.front()->object==iri(shacl,"NodeShape")),
             "SHACL sh:not operand must be a same-graph NodeShape");
     const auto classes_for_operand=graph.values(excluded,iri(shacl,"class"));
     require(classes_for_operand.size()==1&&classes_for_operand.front()->graph==field->graph&&
             !classes_for_operand.front()->literal&&classes.count(classes_for_operand.front()->object),
             "SHACL sh:not requires exactly one named catalog class");
     shape["notClass"]=classes.at(classes_for_operand.front()->object);
    }
    if(conjunction){
     require(!conjunction->literal&&conjunction->graph==field->graph,
             "SHACL sh:and must point to a list in the property shape graph");
     std::vector<std::string> operands;
     for(const auto* item:graph.literal_list(conjunction->object,field->graph)){
      require(!item->literal,"SHACL sh:and list members must be shape resources");
      operands.push_back(term_id(item->object,true));
     }
     require(operands.size()>=2&&operands.size()<=8,
             "SHACL relationship sh:and requires 2 through 8 class conjuncts");
     J conjuncts=J::array();std::set<std::string> unique;
     for(const auto& operand:operands){
      for(const auto& statement:data)if(statement.subject==operand)
       require(statement.graph==field->graph&&(statement.predicate==iri(rdf,"type")||statement.predicate==iri(shacl,"class")),
               "SHACL sh:and conjuncts support only one named sh:class");
      const auto kinds=graph.values(operand,iri(rdf,"type"));
      require(kinds.empty()||(kinds.size()==1&&kinds.front()->graph==field->graph&&
              !kinds.front()->literal&&kinds.front()->object==iri(shacl,"NodeShape")),
              "SHACL sh:and alternative must be a same-graph NodeShape");
      const auto classes_for_operand=graph.values(operand,iri(shacl,"class"));
      require(classes_for_operand.size()==1&&classes_for_operand.front()->graph==field->graph&&
              !classes_for_operand.front()->literal&&classes.count(classes_for_operand.front()->object),
              "SHACL sh:and alternative requires exactly one named catalog class");
      const auto class_id=classes.at(classes_for_operand.front()->object);
      require(unique.emplace(class_id).second,"SHACL sh:and class conjuncts must be distinct");
      conjuncts.push_back(class_id);
     }
     shape["andClasses"]=std::move(conjuncts);
    }
    if(exclusive_disjunction){
     require(!exclusive_disjunction->literal&&exclusive_disjunction->graph==field->graph,
             "SHACL sh:xone must point to a list in the property shape graph");
     std::vector<std::string> operands;
     for(const auto* item:graph.literal_list(exclusive_disjunction->object,field->graph)){
      require(!item->literal,"SHACL sh:xone list members must be shape resources");
      operands.push_back(term_id(item->object,true));
     }
     require(operands.size()>=2&&operands.size()<=8,
             "SHACL relationship sh:xone requires 2 through 8 class alternatives");
     J alternatives=J::array();std::set<std::string> unique;
     for(const auto& operand:operands){
      for(const auto& statement:data)if(statement.subject==operand)
       require(statement.graph==field->graph&&(statement.predicate==iri(rdf,"type")||statement.predicate==iri(shacl,"class")),
               "SHACL sh:xone alternatives support only one named sh:class");
      const auto kinds=graph.values(operand,iri(rdf,"type"));
      require(kinds.empty()||(kinds.size()==1&&kinds.front()->graph==field->graph&&
              !kinds.front()->literal&&kinds.front()->object==iri(shacl,"NodeShape")),
              "SHACL sh:xone alternative must be a same-graph NodeShape");
      const auto classes_for_operand=graph.values(operand,iri(shacl,"class"));
      require(classes_for_operand.size()==1&&classes_for_operand.front()->graph==field->graph&&
              !classes_for_operand.front()->literal&&classes.count(classes_for_operand.front()->object),
              "SHACL sh:xone alternative requires exactly one named catalog class");
      const auto class_id=classes.at(classes_for_operand.front()->object);
      require(unique.emplace(class_id).second,"SHACL sh:xone class alternatives must be distinct");
      alternatives.push_back(class_id);
     }
     shape["xoneClasses"]=std::move(alternatives);
    }
    if(const auto* values=shape_parameter(graph,property_shape,iri(shacl,"in"),field->graph)){
     require(!values->literal,"SHACL sh:in must point to an RDF list");
     auto allowed=graph.iri_list(values->object,field->graph);
     shape["allowedValues"]=std::move(allowed);
    }
   }
   if(!target_class&&!node_target)shape["targetPredicate"]=target_predicate;
   if(node_target)shape["targetNode"]=target_entity;
   if(object_target)shape["targetEndpoint"]="object";
   shape["severity"]=severity(graph,property_shape,field->graph);
   auto shape_messages=messages(graph,property_shape,field->graph);
   if(!shape_messages.empty())shape["messages"]=std::move(shape_messages);
   if(auto constraint=graph.one(property_shape,iri(shacl,"class"))){
    require(constraint->graph==field->graph&&!constraint->literal,"Invalid SHACL value class");
    shape["valueClass"]=classes.at(constraint->object);
   }
   if(auto minimum=graph.one(property_shape,iri(shacl,"minCount"))){
    require(minimum->graph==field->graph,"SHACL count must be declared in its shape graph");
    shape["minCount"]=count_literal(*minimum);
   }
   if(auto maximum=graph.one(property_shape,iri(shacl,"maxCount"))){
    require(maximum->graph==field->graph,"SHACL count must be declared in its shape graph");
    shape["maxCount"]=count_literal(*maximum);
   }
   if(!numeric_property)if(const auto* required=shape_parameter(graph,property_shape,iri(shacl,"hasValue"),field->graph)){
    require(!required->literal,"SHACL hasValue must be a named IRI on a relationship path");
    auto required_id=term_id(required->object,false);
    require(required_id.size()<=100,"SHACL hasValue exceeds relationship endpoint limit");
    shape["hasValue"]=std::move(required_id);
   }
   if(const auto* other=shape_parameter(graph,property_shape,iri(shacl,"disjoint"),field->graph)){
    require(!other->literal,"SHACL disjoint path must be a named IRI");
    const auto term=term_id(other->object,false);
    require(relationships.count(term),"SHACL disjoint path must name a declared relationship");
    const auto& other_id=relationships.at(term);
    require(endpoint_types.at(other_id).first==focus_class,
            "SHACL disjoint path must share the focus class's declared source class");
    shape["disjoint"]=other_id;
   }
   if(!numeric_property)if(const auto* other=shape_parameter(graph,property_shape,iri(shacl,"equals"),field->graph)){
    require(!other->literal,"SHACL equals path must be a named IRI");
    const auto term=term_id(other->object,false);
    require(relationships.count(term),"SHACL equals path must name a declared relationship");
    const auto& other_id=relationships.at(term);
    require(endpoint_types.at(other_id).first==focus_class,
            "SHACL equals path must share its declared source class");
    shape["equals"]=other_id;
   }
   const auto* qualification=shape_parameter(graph,property_shape,iri(shacl,"qualifiedValueShape"),field->graph);
   const auto* qualified_min=shape_parameter(graph,property_shape,iri(shacl,"qualifiedMinCount"),field->graph);
   const auto* qualified_max=shape_parameter(graph,property_shape,iri(shacl,"qualifiedMaxCount"),field->graph);
   const auto* qualified_disjoint=shape_parameter(graph,property_shape,iri(shacl,"qualifiedValueShapesDisjoint"),field->graph);
   if(qualified_disjoint)
    require(qualification&&(qualified_min||qualified_max),
            "SHACL qualifiedValueShapesDisjoint needs a qualified value shape and a bound");
   if(qualification||qualified_min||qualified_max||qualified_disjoint){
    require(qualification&&!qualification->literal&&(qualified_min||qualified_max),
            "SHACL qualified counts need one value shape and a bound");
    const auto& qualifier=qualification->object;
    shape["qualifiedClass"]=qualified_class_for(qualifier,field->graph);
    shape["qualifiedValueShape"]=qualifier;
    if(qualified_min)shape["qualifiedMinCount"]=count_literal(*qualified_min);
    if(qualified_max)shape["qualifiedMaxCount"]=count_literal(*qualified_max);
    require(shape.value("qualifiedMinCount",0)<=shape.value("qualifiedMaxCount",64),
            "Invalid SHACL qualified count bounds");
    if(qualified_disjoint&&boolean_parameter(*qualified_disjoint,
       "SHACL qualifiedValueShapesDisjoint must be one xsd:boolean literal")){
     shape["qualifiedValueShapesDisjoint"]=true;
     shape["qualifiedDisjointClasses"]=qualified_siblings(property_shape,field->graph,qualifier);
    }
   }
   require((shape.contains("valueClass")||shape.contains("orClasses")||shape.contains("xoneClasses")||shape.contains("andClasses")||shape.contains("notClass")||shape.contains("minCount")||shape.contains("maxCount")||
            shape.contains("qualifiedClass")||shape.contains("hasValue")||shape.contains("disjoint")||
            shape.contains("equals")||
            shape.contains("allowedValues")||shape.contains("equalsProperty")||shape.contains("lessThanProperty")||
            shape.contains("lessThanOrEqualsProperty")||
            shape.contains("minInclusive")||shape.contains("maxInclusive")||
            shape.contains("minLength")||shape.contains("maxLength")||shape.contains("datatype")||shape.contains("pattern")||shape.contains("nodeKind"))&&shape.value("minCount",0)<=shape.value("maxCount",64),
           "Invalid SHACL relationship constraints");
   metadata(graph,property_shape);
   (void)display_label(graph,property_shape,"");
   result.shapes.push_back(std::move(shape));
  }
  if(closed){
   require(!closed_properties.empty(),"SHACL closed NodeShape needs named adopted property paths");
   std::sort(closed_properties.begin(),closed_properties.end());
   closed_properties.erase(std::unique(closed_properties.begin(),closed_properties.end()),closed_properties.end());
   const auto id=generated_id("rdf-closed-shape-",J::array({target->graph,term}));
   result.shapes.push_back({{"id",id},{"shapeIri",term},
                            {"graph",target->graph.empty()?J(nullptr):J(target->graph)},
                            {"class",focus_class},{"closedOnly",true},{"closedProperties",std::move(closed_properties)}});
  }
 }
 graph.verify_complete();
 require(!classes.empty(),"RDF model must declare at least one class");
 return result;
}
}




