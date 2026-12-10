#pragma once
// Consumer migrations preserve the old contract and commit a reviewed new
// dependency set and activation record in one state-machine transaction.
namespace native_ontology_migration {
using native_query::J;
using native_query::count;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;
using native_ontology::record;
using native_ontology::store;
using native_ontology::reject;
using native_ontology_dependencies::Node;

constexpr int security_operation=11;
constexpr const char* drafts="@ontology/migration-drafts";
constexpr const char* parts="@ontology/migration-parts";
constexpr const char* completed="@ontology/migration-results";
constexpr const char* active="@ontology/consumer-activations";
constexpr const char* wire_part="migPart";

static bool mutation(const std::string& op){
 return op=="ontologyMigrationDraft"||op=="ontologyMigrationPart"||op=="ontologyMigrationReview"||op=="ontologyMigrationApply";
}
static bool lookup(const std::string& op){return op=="ontologyMigrationGet"||op=="ontologyConsumerActivation";}
static J mutation_body(const J& input){
 const auto op=input.at("op")==wire_part?J("ontologyMigrationPart"):input.at("op");
 J body={{"op",op},{"actor",sec_name(input.at("actor"))},{"ik",native_domain::client_key(input.at("ik"))},
         {"tenant",sec_name(input.at("tenant"))},{"draft",sec_name(input.at("draft"))}};
 if(op=="ontologyMigrationDraft"){
  require(input.size()==7,"Invalid migration draft fields");
  body["parts"]=count(input.at("parts"),1,native_ontology::max_parts);
 }else if(op=="ontologyMigrationPart"){
  require(input.size()==8,"Invalid migration part fields");
  body["index"]=count(input.at("index"),0,native_ontology::max_parts-1);
  auto hex=native_ontology::text(input.at("hex"),2*native_ontology::max_part_bytes);
  require(hex.size()%2==0,"Invalid migration part encoding");
  for(char c:hex)require(raft_pipe::nibble(c)>=0,"Invalid migration part encoding");
  body["hex"]=std::move(hex);
 }else require(input.size()==6,"Invalid migration command fields");
 return body;
}
static J lookup_body(const J& input){
 const bool pinned=input.contains("revision");
 const bool activation=input.at("op")=="ontologyConsumerActivation";
 require(input.size()==3+pinned+activation,"Invalid migration lookup fields");
 J body={{"op",input.at("op")},{"tenant",sec_name(input.at("tenant"))}};
 if(activation){body["catalog"]=sec_name(input.at("catalog"));body["consumer"]=sec_name(input.at("consumer"));}
 else body["draft"]=sec_name(input.at("draft"));
 if(pinned)body["revision"]=native_ontology_schema::revision(input.at("revision"));
 return body;
}
static bool allowed(const Policy& policy,const J& body){
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 if(policy.admin())return true;
 const auto& op=body.at("op");
 if(op=="ontologyMigrationReview")return policy.has_role("ontology-reviewer");
 if(lookup(op.get<std::string>()))return policy.has_role("ontology-publisher")||policy.has_role("ontology-reviewer")||
                                         policy.has_role("ontology-author")||policy.has_role("ontology-reader");
 return policy.has_role("ontology-publisher");
}

struct Manifest {
 J scope;
 std::string consumer,from_consumer,to_consumer,base_version,target_version;
 I base_revision;
 std::map<std::string,std::string> bindings;
};
static Manifest manifest(const J& draft,const std::string& text){
 auto value=native_query::parse(text);
 require(value.is_object()&&value.size()==8,"Invalid migration manifest");
 Manifest m{{{"tenant",draft.at("tenant")},{"catalog",sec_name(value.at("catalog"))}},
            sec_name(value.at("consumer")),sec_name(value.at("fromConsumer")),sec_name(value.at("toConsumer")),
            sec_name(value.at("baseVersion")),sec_name(value.at("targetVersion")),
            native_ontology_schema::revision(value.at("baseRevision")),{}};
 require(m.from_consumer!=m.to_consumer&&m.base_version!=m.target_version,"Migration requires new versions");
 const auto& matches=value.at("bindings");
 require(matches.is_object()&&matches.size()<=128,"Invalid migration bindings");
 for(auto item=matches.begin();item!=matches.end();++item)m.bindings.emplace(sec_name(J(item.key())),sec_name(item.value()));
 return m;
}
static std::string consumer_key(const Manifest& m,const Node& consumer){
 return native_ontology_dependencies::series(m.scope)+":"+consumer.key();
}
static std::string activation_key(const Manifest& m){return native_ontology_dependencies::series(m.scope)+":"+m.consumer;}
static std::vector<Node> registered(Db& db,const Manifest& m,const Node& from,I revision){
 using namespace native_ontology_dependencies;
 const auto prefix=indexed_prefix(series(m.scope),from);
 Statement s(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                   "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY entity_key");
 s.text(1,forward_index);s.text(2,prefix);s.text(3,prefix.substr(0,prefix.size()-1)+";");
 s.integer(4,revision);s.integer(5,revision);
 std::vector<Node> out;
 while(s.row()){
  require(out.size()<128,"Migration edge limit");
  out.push_back(node(J::parse(s.str(0)).at("to")));
 }
 return out;
}
static bool matching_reachable(native_ontology_dependencies::Graph& before,native_ontology_dependencies::Graph& after,
                               const Node& root,const std::string& version){
 using namespace native_ontology_dependencies;
 const auto matches=[&](const Node& n){
  const auto& old=before.get(n).value;
  const auto& next=after.get(Node{n.kind,version,n.id}).value;
  return !old.is_null()&&!next.is_null()&&matching_contract(n,old,next);
 };
 const auto closure=walk(before,root,false,16,128);
 if(!closure.complete||!matches(root))return false;
 for(const auto& path:closure.paths)if(!matches(path.nodes.back()))return false;
 return true;
}
static J proposal(Db& db,const J& draft,const Manifest& m,I revision,const Policy& policy){
 using namespace native_ontology_dependencies;
 require(m.base_revision<=revision,"Migration base unavailable");
 const Node source{"consumer",m.from_consumer,m.consumer},destination{"consumer",m.to_consumer,m.consumer};
 const auto owner=record(db,consumers,consumer_key(m,source),revision);
 require(!owner.is_null()&&owner.at("actor")==draft.at("author"),"Migration source ownership does not match");
 require(owner==record(db,consumers,consumer_key(m,source),m.base_revision),"Migration source changed since preview");
 require(record(db,consumers,consumer_key(m,destination),revision).is_null(),"Destination consumer already exists");
 const auto activation=record(db,active,activation_key(m),revision);
 require(activation==record(db,active,activation_key(m),m.base_revision),"Consumer activation changed since preview");
 if(!activation.is_null())require(activation.at("toConsumer")==source.json()&&activation.at("targetVersion")==m.base_version,
                                  "Consumer activation does not match reviewed source");
 J next_scope=m.scope;next_scope["version"]=m.target_version;
 require(!record(db,native_ontology_schema::adoptions,native_ontology::version_key(next_scope),revision).is_null(),
         "Migration target schema is not adopted");
 const auto prior=registered(db,m,source,m.base_revision);
 require(!prior.empty()&&prior==registered(db,m,source,revision),"Migration source dependency set changed since preview");
 Graph before(db,m.base_revision,m.scope,draft.at("author").get<std::string>(),policy.admin());
 Graph after(db,revision,m.scope,draft.at("author").get<std::string>(),policy.admin());
 std::set<std::string> used;
 std::map<std::string,Node> plan;
 for(const auto& edge:prior){
  require(edge.kind!="consumer"&&edge.version==m.base_version,"Migrate linked consumers and catalog versions independently");
  const auto& old=before.get(edge).value;
  require(!old.is_null(),"Migration source dependency unavailable");
  auto binding=m.bindings.find(edge.id);
  const Node target{edge.kind,m.target_version,binding==m.bindings.end()?edge.id:binding->second};
  const auto& next=after.get(target).value;
  require(!next.is_null(),"Migration destination dependency unavailable");
  if(binding!=m.bindings.end())used.insert(edge.id);
  else require(matching_reachable(before,after,edge,m.target_version),"Breaking dependency requires an explicit reviewed binding");
  const auto closure=walk(after,target,false,16,128);
  require(closure.complete,"Migration destination graph is incomplete");
  plan.emplace(target.key(),target);
 }
 require(used.size()==m.bindings.size(),"Unknown reviewed migration binding");
 J targets=J::array();for(const auto& [key,term]:plan)targets.push_back(term.json());
 return {{"tenant",m.scope.at("tenant")},{"catalog",m.scope.at("catalog")},{"draft",draft.at("draft")},
         {"fromConsumer",source.json()},{"toConsumer",destination.json()},{"baseVersion",m.base_version},
         {"targetVersion",m.target_version},{"baseRevision",m.base_revision},{"bindings",m.bindings},
         {"author",draft.at("author")},{"visibility",owner.at("visibility")},{"targets",std::move(targets)}};
}

static int execute(Host& host){
 const auto& body=host.body;
 const auto& op=body.at("op");
 const auto actor=body.at("actor").get<std::string>();
 Policy policy(host.db,host.previous,host.at,actor);
 if(!allowed(policy,body))return reject(host,"rejected: authorization denied");
 const auto id=native_ontology::key(body,"draft");
 auto draft=record(host.db,drafts,id,host.previous);
 if(op=="ontologyMigrationDraft"){
  if(!draft.is_null())return draft.at("parts")==body.at("parts")&&draft.at("author")==actor?0:
                           reject(host,"rejected: ontology migration conflict");
  store(host,drafts,id,J{{"tenant",body.at("tenant")},{"draft",body.at("draft")},{"parts",body.at("parts")},{"author",actor}});
  return 0;
 }
 if(draft.is_null())return reject(host,"rejected: ontology migration conflict");
 if(op=="ontologyMigrationPart"){
  if(!policy.admin()&&draft.at("author")!=actor)return reject(host,"rejected: authorization denied");
  const auto index=body.at("index").get<int>();
  if(index>=draft.at("parts").get<int>())return reject(host,"rejected: ontology migration conflict");
  const auto key=id+":"+std::to_string(index);
  const J part={{"index",index},{"hex",body.at("hex")}};
  const auto old=record(host.db,parts,key,host.previous);
  if(!old.is_null())return old==part?0:reject(host,"rejected: ontology migration conflict");
  if(draft.contains("review"))return reject(host,"rejected: ontology migration conflict");
  store(host,parts,key,part);return 0;
 }
 const bool reviewing=op=="ontologyMigrationReview";
 if(reviewing&&draft.contains("review"))return 0;
 if(!reviewing){
  if(!draft.contains("review"))return reject(host,"rejected: ontology migration not reviewed");
  if(!record(host.db,completed,id,host.previous).is_null())return 0;
 }
 Manifest m;
 J plan;
 try{
  const auto contents=native_ontology::definition_parts(host.db,id,draft.at("parts").get<int>(),host.previous,parts);
  m=manifest(draft,native_ontology::assemble(contents));
  plan=proposal(host.db,draft,m,host.previous,policy);
 }catch(const std::exception&){return reject(host,"rejected: invalid ontology migration");}
 if(reviewing){
  draft["review"]=plan;
  draft["reviewer"]=actor;
  draft["reviewedAt"]=host.revision;
  store(host,drafts,id,draft);return 0;
 }
 if(draft.at("review")!=plan)return reject(host,"rejected: ontology migration conflict");
 using namespace native_ontology_dependencies;
 const auto from=node(plan.at("fromConsumer")),to=node(plan.at("toConsumer"));
 const auto context=series(m.scope);
 store(host,consumers,consumer_key(m,to),J{{"actor",plan.at("author")},{"visibility",plan.at("visibility")}});
 for(const auto& item:plan.at("targets"))put_edge(host,context,Edge{to,node(item)});
 for(const auto& consumer:{from,to}){
  const auto key=consumer_key(m,consumer);
  if(record(host.db,frozen_consumers,key,host.previous).is_null())store(host,frozen_consumers,key,J{{"frozen",true}});
 }
 plan["reviewer"]=draft.at("reviewer");plan["reviewedAt"]=draft.at("reviewedAt");
 plan["publisher"]=actor;plan["migrationRevision"]=host.revision;
 store(host,active,activation_key(m),plan);
 store(host,completed,id,plan);
 return 0;
}
static J read(Db& db,const J& body,const Policy& policy,const std::string& actor,I revision){
 const bool activation=body.at("op")=="ontologyConsumerActivation";
 const auto id=activation?native_ontology_dependencies::series(body)+":"+body.at("consumer").get<std::string>():
                           native_ontology::key(body,"draft");
 auto finished=record(db,activation?active:completed,id,revision);
 if(finished.is_null())return nullptr;
 if(finished.at("visibility")!="tenant"&&!policy.admin()&&finished.at("author")!=actor&&finished.at("reviewer")!=actor)return nullptr;
 return finished;
}
static I migration_revision(Db& db,const J& body,I revision){
 return record(db,completed,native_ontology::key(body,"draft"),revision).at("migrationRevision").get<I>();
}
}
