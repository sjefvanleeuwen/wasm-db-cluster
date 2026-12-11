#pragma once
// Each versioned edge is inserted into both temporal indexes in the same commit.
namespace native_ontology_dependencies {
using native_query::J;
using native_query::count;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;
using native_ontology::record;
using native_ontology::store;

constexpr int security_operation=9;
constexpr std::size_t max_neighbor_scan=512;
constexpr const char* forward_index="@ontology/dependency-forward";
constexpr const char* reverse_index="@ontology/dependency-reverse";
constexpr const char* consumers="@ontology/dependency-consumers";
constexpr const char* frozen_consumers="@ontology/frozen-consumer-contracts";
constexpr const char* indexed_versions="@ontology/dependency-indexed";
constexpr const char* wire_operation="dep";

struct Node {
 std::string kind,version,id;
 J json()const{return J::array({kind,version,id});}
 std::string key()const{return kind+":"+version+":"+id;}
 bool operator==(const Node& other)const{return kind==other.kind&&version==other.version&&id==other.id;}
};
static Node node(const J& value){
 require(value.is_array()&&value.size()==3,"Invalid ontology dependency reference");
 Node n{sec_name(value.at(0)),sec_name(value.at(1)),sec_name(value.at(2))};
 require(n.kind=="catalog"||n.kind=="class"||n.kind=="property"||n.kind=="relationship"||
         n.kind=="rule"||n.kind=="schema"||n.kind=="consumer","Invalid ontology dependency kind");
 return n;
}
struct Edge {Node from,to;};
static std::string series(const J& context){return native_ontology::key(context,"catalog");}
static std::string indexed_prefix(const std::string& context,const Node& primary){return context+":"+primary.key()+":";}
static std::string edge_id(const std::string& context,const Node& primary,const Node& adjacent){
 return indexed_prefix(context,primary)+adjacent.key();
}
static void put_edge(Host& host,const std::string& context,const Edge& edge){
 const J value={{"from",edge.from.json()},{"to",edge.to.json()}};
 store(host,forward_index,edge_id(context,edge.from,edge.to),value);
 store(host,reverse_index,edge_id(context,edge.to,edge.from),value);
}

template<class Visit>
static bool visit_catalog_edges(const J& publication,Visit&& visit){
 const auto version=publication.at("version").get<std::string>();
 const auto catalog=publication.at("catalog").get<std::string>();
 const Node root{"catalog",version,catalog};
 const auto& def=publication.at("definition");
 auto add=[&](const Node& from,const Node& to){return visit(Edge{from,to});};
 for(const auto& term:def.at("classes"))
  if(!add(Node{"class",version,term.at("id")},root))return false;
 for(const auto& term:def.at("properties"))
  if(!add(Node{"property",version,term.at("id")},Node{"class",version,term.at("class")}))return false;
 for(const auto& term:def.at("relationships")){
  Node relation{"relationship",version,term.at("id")};
  if(!add(relation,Node{"class",version,term.at("source")}))return false;
  if(term.at("source")!=term.at("target")&&!add(relation,Node{"class",version,term.at("target")}))return false;
 }
 for(const auto& term:def.at("rules")){
  const auto dependency_kind=term.at("kind")=="subclass"?"class":"relationship";
  const Node rule{"rule",version,term.at("id")};
  std::set<std::string> targets;
  for(const auto* field:{"child","parent","relationship","inverse","left","right","result"})
   if(term.contains(field))targets.insert(term.at(field).template get<std::string>());
  for(const auto& target:targets)
   if(!add(rule,Node{dependency_kind,version,target}))return false;
 }
 return true;
}
static std::vector<Edge> catalog_edges(const J& publication){
 std::vector<Edge> edges;
 visit_catalog_edges(publication,[&](const Edge& edge){edges.push_back(edge);return true;});
 return edges;
}
template<class Visit>
static bool visit_schema_edges(const J& plan,Visit&& visit){
 const auto version=plan.at("version").get<std::string>();
 const auto catalog=plan.at("catalog").get<std::string>();
 const Node root{"schema",version,catalog};
 if(!visit(Edge{root,Node{"catalog",version,catalog}}))return false;
 for(auto item=plan.at("classes").begin();item!=plan.at("classes").end();++item){
  if(!visit(Edge{root,Node{"class",version,item.key()}}))return false;
  for(const auto& property:item.value().at("properties"))
   if(!visit(Edge{root,Node{"property",version,property.at("id")}}))return false;
 }
 for(const auto& relationship:plan.at("relationships"))
  if(!visit(Edge{root,Node{"relationship",version,relationship.at("id")}}))return false;
 return true;
}
static std::vector<Edge> schema_edges(const J& plan){
 std::vector<Edge> edges;
 visit_schema_edges(plan,[&](const Edge& edge){edges.push_back(edge);return true;});
 return edges;
}
static void index_authoritative(Host& host,const J& value,const char* type,const std::vector<Edge>& edges){
 const auto context=series(value);
 for(const auto& edge:edges)put_edge(host,context,edge);
 store(host,indexed_versions,std::string(type)+":"+native_ontology::version_key(value),J{{"indexed",true}});
}
static void catalog_published(Host& host,const J& value){index_authoritative(host,value,"catalog",catalog_edges(value));}
static void schema_adopted(Host& host,const J& value){index_authoritative(host,value,"schema",schema_edges(value));}

static bool mutation(const std::string& op){return op=="ontologyDependencyRegister";}
static bool lookup(const std::string& op){return op=="ontologyDependencyTrace"||op=="ontologyDependencyCompatibility";}
static J mutation_body(const J& input){
 require(input.size()==9,"Invalid dependency registration fields");
 const auto from=node(input.at("from"));
 const auto to=node(input.at("to"));
 require(from.kind=="consumer","Only committed publications can create catalog dependencies");
 const auto& visibility=input.at("visibility");
 require(visibility=="tenant"||visibility=="owner","Invalid dependency visibility");
 return {{"op",input.at("op")},{"tenant",sec_name(input.at("tenant"))},{"catalog",sec_name(input.at("catalog"))},
         {"from",from.json()},{"to",to.json()},{"visibility",visibility},{"actor",sec_name(input.at("actor"))},
         {"ik",native_domain::client_key(input.at("ik"))}};
}
static J wire_command(const J& input){
 const auto body=mutation_body(input);
 // Preserve actor and idempotency key for receipt lookup. The compact envelope
 // fits the existing Raft entry even at the identifier and key limits.
 return {{"op",wire_operation},{"actor",body.at("actor")},{"ik",body.at("ik")},{"ts",input.at("ts")},
         {"d",J::array({body.at("tenant"),body.at("catalog"),body.at("from"),body.at("to"),body.at("visibility")=="tenant"?1:0})}};
}
static J decode_command(const J& command){
 const auto& d=command.at("d");
 require(command.size()==5&&d.is_array()&&d.size()==5,"Invalid dependency log command");
 return mutation_body({{"op","ontologyDependencyRegister"},{"ts",command.at("ts")},{"actor",command.at("actor")},
                       {"ik",command.at("ik")},{"tenant",d.at(0)},{"catalog",d.at(1)},{"from",d.at(2)},
                       {"to",d.at(3)},{"visibility",count(d.at(4),0,1)==1?"tenant":"owner"}});
}
static J lookup_body(const J& input){
 auto op=input.at("op").get<std::string>();
 const bool compare=op=="ontologyDependencyCompatibility";
 J body={{"op",op},{"tenant",sec_name(input.at("tenant"))},{"catalog",sec_name(input.at("catalog"))},
         {"node",node(input.at("node")).json()}};
 if(compare)body["version"]=sec_name(input.at("version"));
 else{
  auto direction=input.at("direction");
  require(direction=="forward"||direction=="reverse","Invalid dependency direction");
  body["direction"]=direction;
 }
 auto maximum=input.value("limit",J(128));
 body["limit"]=count(maximum,1,256);
 auto levels=input.value("depth",J(8));
 body["depth"]=count(levels,1,16);
 if(input.contains("revision"))body["revision"]=native_ontology_schema::revision(input.at("revision"));
 require(input.size()==5+input.contains("limit")+input.contains("depth")+input.contains("revision"),"Invalid dependency lookup fields");
 return body;
}
static bool allowed(const Policy& policy,const J& body){
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 if(policy.admin()||policy.has_role("ontology-publisher"))return true;
 return !mutation(body.at("op").get<std::string>())&&
        (policy.has_role("ontology-reader")||policy.has_role("ontology-author")||policy.has_role("ontology-reviewer"));
}
static int execute(Host& host){
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 Policy policy(host.db,host.previous,host.at,actor);
 if(!allowed(policy,body))return native_ontology::reject(host,"rejected: authorization denied");
 const auto ctx=series(body);
 const Edge edge{node(body.at("from")),node(body.at("to"))};
 const auto consumer_id=ctx+":"+edge.from.key();
 const auto prior=record(host.db,consumers,consumer_id,host.previous);
 const J owner={{"actor",actor},{"visibility",body.at("visibility")}};
 if(!prior.is_null()&&prior!=owner)return native_ontology::reject(host,"rejected: ontology dependency conflict");
 const auto id=edge_id(ctx,edge.from,edge.to);
 if(!record(host.db,forward_index,id,host.previous).is_null())return 0;
 if(!record(host.db,frozen_consumers,consumer_id,host.previous).is_null())
  return native_ontology::reject(host,"rejected: ontology dependency conflict");
 const auto prefix=indexed_prefix(ctx,edge.from);
 Statement edges(host.db.db,"SELECT COUNT(*) FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                           "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)");
 edges.text(1,forward_index);edges.text(2,prefix);edges.text(3,prefix.substr(0,prefix.size()-1)+";");
 edges.integer(4,host.previous);edges.integer(5,host.previous);
 require(edges.row(),"Dependency index count unavailable");
 if(edges.number(0)>=128)return native_ontology::reject(host,"rejected: ontology dependency limit");
 if(prior.is_null())store(host,consumers,consumer_id,owner);
 put_edge(host,ctx,edge);
 return 0;
}

struct Reference {J value;bool visible=true;};
class Graph {
 Db& db;
 I revision;
 std::string context,catalog,actor;
 bool administrator;
 bool inaccessible=false;
 std::map<std::string,J> publications,schemas;
 std::map<std::string,Reference> references;

 const J& version(const std::string& id,bool schema){
  auto& cache=schema?schemas:publications;
  auto found=cache.find(id);
  if(found!=cache.end())return found->second;
  return cache.emplace(id,record(db,schema?native_ontology_schema::adoptions:native_ontology::versions,
                                context+":"+id,revision)).first->second;
 }
 Reference inspect(const Node& n){
  if(n.kind=="consumer"){
   auto owner=record(db,consumers,context+":"+n.key(),revision);
   const bool shown=owner.is_null()||administrator||owner.at("actor")==actor||owner.at("visibility")=="tenant";
   return {std::move(owner),shown};
  }
  const auto& publication=version(n.version,n.kind=="schema");
  if(publication.is_null())return {};
  if(n.kind=="catalog"||n.kind=="schema")return {n.id==catalog?publication:J(),true};
  const auto group=n.kind=="class"?"classes":n.kind=="property"?"properties":n.kind=="relationship"?"relationships":"rules";
  for(const auto& term:publication.at("definition").at(group))if(term.at("id")==n.id)return {term,true};
  return {};
 }
public:
 Graph(Db& db,I rev,const J& query,const std::string& actor,bool admin)
  :db(db),revision(rev),context(series(query)),catalog(query.at("catalog")),actor(actor),administrator(admin){}
 const Reference& get(const Node& n){
  auto found=references.find(n.key());
  if(found!=references.end())return found->second;
  return references.emplace(n.key(),inspect(n)).first->second;
 }
 bool can_verify()const{return !inaccessible;}
 bool published(const std::string& id){return !version(id,false).is_null();}
 std::vector<Node> neighbors(const Node& n,bool reverse,bool& scan_limit){
  std::map<std::string,Node> found;
  auto add=[&](const Node& target){
   if(get(target).visible)found.emplace(target.key(),target);
   else inaccessible=true;
  };
  const auto prefix=indexed_prefix(context,n);
  Statement edges(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                        "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY entity_key");
  edges.text(1,reverse?reverse_index:forward_index);edges.text(2,prefix);edges.text(3,prefix.substr(0,prefix.size()-1)+";");
  edges.integer(4,revision);edges.integer(5,revision);
  std::size_t scanned=0;
  while(edges.row()){
   // Count every indexed edge, including paths hidden by owner visibility. Otherwise
   // a large private fan-out can consume unbounded work without marking coverage.
   if(++scanned>max_neighbor_scan){scan_limit=true;break;}
   add(node(J::parse(edges.str(0)).at(reverse?"from":"to")));
  }
  if(n.kind!="consumer"&&!scan_limit){
   // Old publications predate the materialized indexes. Visit their immutable
   // edges lazily so an oversized legacy publication cannot bypass the scan cap.
   for(bool schema:{false,true}){
    auto marker=std::string(schema?"schema":"catalog")+":"+context+":"+n.version;
    if(!record(db,indexed_versions,marker,revision).is_null())continue;
    const auto& publication=version(n.version,schema);
    if(publication.is_null())continue;
    auto inspect_edge=[&](const Edge& edge){
     if(++scanned>max_neighbor_scan){scan_limit=true;return false;}
     if((reverse?edge.to:edge.from)==n)add(reverse?edge.from:edge.to);
     return true;
    };
    if(schema)visit_schema_edges(publication,inspect_edge);
    else visit_catalog_edges(publication,inspect_edge);
    if(scan_limit)break;
   }
  }
  std::vector<Node> result;result.reserve(found.size());
  for(auto& [key,adjacent]:found)result.push_back(std::move(adjacent));
  return result;
 }
};

struct Path {std::vector<Node> nodes;const char* status;};
struct Walk {std::vector<Path> paths;bool complete=true;};
static Walk walk(Graph& graph,const Node& root,bool reverse,int depth,int limit){
 Walk result;
 std::vector<std::vector<Node>> queue{{root}};
 std::set<std::string> seen{root.key()};
 for(std::size_t next=0;next<queue.size();++next){
  const auto path=queue[next];
  bool scan_limit=false;
  auto neighbors=graph.neighbors(path.back(),reverse,scan_limit);
  if(scan_limit)result.complete=false;
  for(const auto& adjacent:neighbors){
   const bool closes_cycle=std::find(path.begin(),path.end(),adjacent)!=path.end();
   if(!closes_cycle&&seen.count(adjacent.key()))continue;
   if(path.size()>std::size_t(depth)){result.complete=false;continue;}
   if(result.paths.size()>=std::size_t(limit)){result.complete=false;return result;}
   auto extended=path;extended.push_back(adjacent);
   if(closes_cycle){result.paths.push_back({std::move(extended),"cycle"});continue;}
   seen.insert(adjacent.key());
   if(graph.get(adjacent).value.is_null()){
    result.paths.push_back({std::move(extended),"unresolved"});result.complete=false;continue;
   }
   queue.push_back(extended);
   result.paths.push_back({std::move(extended),"resolved"});
  }
 }
 return result;
}
static J path_json(const std::vector<Node>& path){
 J data=J::array();for(const auto& n:path)data.push_back(n.json());return data;
}

static bool matching_contract(const Node& n,J before,J after){
 if(n.kind=="catalog")return true;
 if(n.kind=="schema"){
  const auto& classes=after.at("classes");
  for(auto old=before.at("classes").begin();old!=before.at("classes").end();++old){
   if(!classes.contains(old.key()))return false;
   const auto& current=classes.at(old.key());
   if(old.value().at("relation")!=current.at("relation")||old.value().at("key")!=current.at("key"))return false;
   const auto& props=current.at("properties");
   for(const auto& p:old.value().at("properties"))if(std::find(props.begin(),props.end(),p)==props.end())return false;
   for(const auto& p:props)if(p.at("required").get<bool>()){
    const auto& previous=old.value().at("properties");
    if(std::find(previous.begin(),previous.end(),p)==previous.end())return false;
   }
  }
  return true;
 }
 before.erase("name");after.erase("name");
 if(n.kind=="property")for(const auto* flag:{"required","unique"}){
  before[flag]=before.value(flag,false);after[flag]=after.value(flag,false);
 }
 return before==after;
}
static J compatibility(Graph& graph,const Node& root,const std::string& target_version,const Walk& report){
 J changes=J::array();
 const bool published=graph.published(target_version);
 const bool verified=published&&report.complete&&graph.can_verify();
 bool compatible=verified;
 auto compare=[&](const std::vector<Node>& path){
  const auto& n=path.back();if(n.kind=="consumer")return;
  const auto& before=graph.get(n).value;
  const auto& after=graph.get(Node{n.kind,target_version,n.id}).value;
  if(before.is_null()||after.is_null()||!matching_contract(n,before,after)){
   compatible=false;
   changes.push_back({{"path",path_json(path)},{"status",before.is_null()?"unresolved":after.is_null()?"missing":"changed"}});
  }else if(before.contains("name")&&before.at("name")!=after.at("name")){
   changes.push_back({{"path",path_json(path)},{"status","renamed"}});
  }
 };
 compare({root});
 for(const auto& path:report.paths)if(std::string_view(path.status)!="cycle")compare(path.nodes);
 return {{"targetVersion",target_version},{"targetAvailable",published},{"verified",verified},
         {"compatible",compatible},{"changes",std::move(changes)}};
}
static J read(Db& db,const J& body,const std::string& actor,const Policy& policy,I rev){
 Graph graph(db,rev,body,actor,policy.admin());
 const auto root=node(body.at("node"));
 const auto& start=graph.get(root);
 if(!start.visible||start.value.is_null())return nullptr;
 const bool reverse=body.value("direction",std::string("forward"))=="reverse";
 auto result=walk(graph,root,reverse,body.at("depth").get<int>(),body.at("limit").get<int>());
 J paths=J::array();
 for(const auto& path:result.paths)paths.push_back({{"nodes",path_json(path.nodes)},{"status",path.status}});
 J response={{"revision",rev},{"root",root.json()},{"paths",std::move(paths)},{"complete",result.complete}};
 if(body.at("op")=="ontologyDependencyCompatibility")response["compatibility"]=compatibility(graph,root,body.at("version"),result);
 return response;
}
}
