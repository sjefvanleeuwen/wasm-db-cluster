#include "analytics.hpp"
// Local diagnostics, never an authorization boundary.
static void workflow_metrics(Db& db,const std::string& id,const std::string& version,I tx,I valid){
 workflow_replication::name(id);workflow_replication::name(version);
 if(tx>db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions"))throw std::runtime_error("Revision unavailable");
 Statement q(db.db,R"SQL(SELECT json_extract(value_json,'$.instance'),json_extract(value_json,'$.from'),
 json_extract(value_json,'$.to'),json_extract(value_json,'$.revision'),valid_from,tx_from,json_extract(value_json,'$.terminal')
 FROM temporal_versions WHERE relation='@operator/workflow_events' AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)
 AND valid_from<=? AND (valid_to IS NULL OR valid_to>?)
 AND json_extract(value_json,'$.definition')=? AND json_extract(value_json,'$.version')=?
 ORDER BY entity_key LIMIT 100001)SQL");
 q.integer(1,tx);q.integer(2,tx);q.integer(3,valid);q.integer(4,valid);q.text(5,id);q.text(6,version);
 std::vector<raftdb::workflow::Observation> rows;
 while(q.row()){
  if(rows.size()>=100000)throw std::runtime_error("Metrics scan limit");
  rows.push_back({q.str(0),q.str(1),q.str(2),static_cast<std::uint64_t>(q.number(3)),q.number(4),q.number(5),q.number(6)!=0});
 }
 auto m=raftdb::workflow::mine(std::move(rows),tx,valid);
 std::cout<<"{\"instances\":"<<m.instances<<",\"completed\":"<<m.completed<<",\"transitions\":"<<m.transitions<<",\"edges\":[";
 bool first=true;for(const auto& [edge,value]:m.edges){
  if(!first)std::cout<<",";first=false;
  std::cout<<"{\"from\":"<<quote(edge.first)<<",\"to\":"<<quote(edge.second)<<",\"count\":"<<value.count<<",\"meanDwellMs\":"<<static_cast<double>(value.total_dwell_ms/value.count)<<"}";
 }std::cout<<"]}\n";
}

static void workflow_simulate(Db& db,const std::string& instance,I tx,I valid,const std::vector<std::string>& events){
 workflow_replication::name(instance);
 if(tx>db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions"))throw std::runtime_error("Revision unavailable");
 Statement q(db.db,R"SQL(SELECT json_extract(value_json,'$.to'),json_extract(value_json,'$.graph'),json_extract(value_json,'$.revision')
 FROM temporal_versions WHERE relation='@operator/workflow_events' AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)
 AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) AND json_extract(value_json,'$.instance')=?
 ORDER BY CAST(json_extract(value_json,'$.revision') AS INTEGER))SQL");
 q.integer(1,tx);q.integer(2,tx);q.integer(3,valid);q.integer(4,valid);q.text(5,instance);
 std::string graph,state;I revision=0;
 while(q.row()){
  if(q.number(2)!=revision+1)throw std::runtime_error("Incomplete workflow history");
  if(++revision==1)graph=q.str(1);
  state=q.str(0);
 }
 if(revision==0)throw std::runtime_error("Workflow not visible at requested times");
 auto d=workflow_replication::definition(db,graph);
 auto result=raftdb::workflow::simulate(d,state,events);
 std::cout<<"{\"baseRevision\":"<<revision<<",\"state\":"<<quote(result.state)<<",\"applied\":"<<result.applied
 <<",\"terminal\":"<<(result.terminal?"true":"false")<<"}\n";
}
