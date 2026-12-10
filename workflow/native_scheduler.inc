// Included after NodeHost and Raft exports. Host-side scheduling only.
// The client gateway stripes IDs by node (residues 0 through 6 modulo 8).
static int scheduler_tick(I now){
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(!allow_tick())return 0;
#endif
 if(get(1,0)!=2||get(6,0)!=get(4,0))return 0; // one outstanding proposal at a time
 auto& db=node->db;std::string raw;
 {
  Statement t(db.db,R"SQL(SELECT json_extract(p.value_json,'$.instance'),json_extract(p.value_json,'$.id'),
 json_extract(p.value_json,'$.event'),json_extract(p.value_json,'$.expected')
 FROM temporal_versions p WHERE p.relation='@operator/workflow_timers' AND p.tx_to IS NULL
 AND json_extract(p.value_json,'$.status')='pending' AND json_extract(p.value_json,'$.due')<=?
 AND NOT EXISTS(SELECT 1 FROM temporal_versions f WHERE f.relation=p.relation AND f.tx_to IS NULL
 AND f.entity_key=substr(p.entity_key,1,length(p.entity_key)-1)||'2')
 AND NOT EXISTS(SELECT 1 FROM temporal_versions e WHERE e.relation='@operator/workflow_events' AND e.tx_to IS NULL
 AND json_extract(e.value_json,'$.instance')=json_extract(p.value_json,'$.instance') AND e.valid_from>?)
 ORDER BY CAST(json_extract(p.value_json,'$.due') AS INTEGER),p.entity_key LIMIT 1)SQL");
  t.integer(1,now);t.integer(2,now);
  if(t.row())raw="{\"op\":\"workflow\",\"ts\":"+std::to_string(now)+",\"at\":"+std::to_string(now)+
    ",\"instance\":"+quote(t.str(0))+",\"fire\":"+quote(t.str(1))+",\"event\":"+quote(t.str(2))+
    ",\"expected\":"+std::to_string(t.number(3))+"}";
 }
 if(raw.empty()){
  Statement a(db.db,R"SQL(SELECT json_extract(v.value_json,'$.instance'),json_extract(v.value_json,'$.id'),
 json_extract(v.value_json,'$.worker'),json_extract(v.value_json,'$.fence')
 FROM temporal_versions v WHERE v.relation='@operator/workflow_activities' AND v.tx_to IS NULL
 AND json_extract(v.value_json,'$.status')='leased' AND json_extract(v.value_json,'$.expires')<=?
 AND NOT EXISTS(SELECT 1 FROM temporal_versions n WHERE n.relation=v.relation AND n.tx_to IS NULL AND n.tx_from>v.tx_from
 AND json_extract(n.value_json,'$.instance')=json_extract(v.value_json,'$.instance') AND json_extract(n.value_json,'$.id')=json_extract(v.value_json,'$.id'))
 AND NOT EXISTS(SELECT 1 FROM temporal_versions e WHERE e.relation='@operator/workflow_events' AND e.tx_to IS NULL
 AND json_extract(e.value_json,'$.instance')=json_extract(v.value_json,'$.instance') AND e.valid_from>?)
 ORDER BY CAST(json_extract(v.value_json,'$.expires') AS INTEGER),v.entity_key LIMIT 1)SQL");
  a.integer(1,now);a.integer(2,now);
  if(a.row())raw="{\"op\":\"activity\",\"action\":\"expire\",\"now\":"+std::to_string(now)+
   ",\"instance\":"+quote(a.str(0))+",\"id\":"+quote(a.str(1))+",\"worker\":"+quote(a.str(2))+
   ",\"fence\":"+std::to_string(a.number(3))+"}";
 }
 if(raw.empty())return 0;
 I last=db.scalar("SELECT COALESCE(MAX(request_id),1999999999) FROM local_receipts WHERE request_id>=2000000000 AND request_id%8=7");
 if(last+8>2147483646)throw std::runtime_error("Scheduler request ID space exhausted");
 int request=static_cast<int>(last+8);
 if(raw.size()>=PAYLOAD_BYTES)throw std::runtime_error("Scheduler payload too large");
 std::memcpy(reinterpret_cast<void*>(command_ptr()),raw.data(),raw.size());
 return submit_command(request,static_cast<int>(raw.size()));
}
