#define RAFTDB_ONTOLOGY_DEPENDENCY_SCAN_UNIT_TEST
#include "native-raft-runtime.cpp"
#include <algorithm>
#include <cassert>
#include <string>

namespace {
using namespace native_ontology_dependencies;

void put(Db& db,const std::string& relation,const std::string& key,const J& value){
 Statement row(db.db,"INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) "
                     "VALUES(?,?,0,NULL,1,NULL,?)");
 row.text(1,relation);row.text(2,key);row.text(3,value.dump());row.done();
}
void register_hidden_edge(Db& db,const std::string& context,const Node& root,std::size_t index){
 const Node consumer{"consumer","owner-"+std::to_string(index),"step"};
 put(db,consumers,context+":"+consumer.key(),J{{"actor","publisher"},{"visibility","owner"}});
 const Edge edge{consumer,root};
 const J value={{"from",consumer.json()},{"to",root.json()}};
 put(db,forward_index,edge_id(context,edge.from,edge.to),value);
 put(db,reverse_index,edge_id(context,edge.to,edge.from),value);
}
}

void verify_private_index_bound(){
 using namespace native_ontology_dependencies;
 Db db(":memory:");
 db.init();
 const J scope={{"tenant","A"},{"catalog","purchasing"}};
 const auto context=series(scope);
 const Node root{"consumer","reader-owned","approval"};
 put(db,consumers,context+":"+root.key(),J{{"actor","reader"},{"visibility","owner"}});
 for(std::size_t index=0;index<max_neighbor_scan;++index)
  register_hidden_edge(db,context,root,index);

 Graph graph(db,1,scope,"reader",false);
 auto within=walk(graph,root,true,16,256);
 assert(within.complete);
 assert(within.paths.empty());

 register_hidden_edge(db,context,root,max_neighbor_scan);
 Graph over_graph(db,1,scope,"reader",false);
 auto over=walk(over_graph,root,true,16,256);
 assert(!over.complete);
 assert(over.paths.empty());
 assert(!over_graph.can_verify());
}

void verify_legacy_fallback_bound(int property_count,bool expected_scan_limit){
 using namespace native_ontology_dependencies;
 Db db(":memory:");
 db.init();
 const J scope={{"tenant","A"},{"catalog","purchasing"}};
 const auto context=series(scope);
 J properties=J::array();
 for(int index=0;index<property_count;++index)
  properties.push_back({{"id","property-"+std::to_string(index)},{"class","part"},{"name","Property"}});
 const J publication={{"version","legacy"},{"catalog","purchasing"},
                      {"definition",{{"classes",J::array({J{{"id","part"},{"name","Part"}}})},
                                     {"properties",properties},{"relationships",J::array()},{"rules",J::array()}}}};
 put(db,native_ontology::versions,context+":legacy",publication);
 Graph graph(db,1,scope,"reader",false);
 bool scan_limit=false;
 auto neighbors=graph.neighbors(Node{"class","legacy","part"},true,scan_limit);
 assert(scan_limit==expected_scan_limit);
 assert(neighbors.size()==static_cast<std::size_t>(std::min(property_count,511)));
}

int main(){
 verify_private_index_bound();
 verify_legacy_fallback_bound(511,false); // One class edge plus 511 property edges.
 verify_legacy_fallback_bound(512,true);
 std::cout<<"PASS: bounded ontology dependency scans include hidden and legacy edges without revealing private paths\n";
}
