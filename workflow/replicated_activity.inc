// Included within workflow_replication namespace after Journal and outcome().
struct ActivityCommand { std::string action,instance,id,worker; I now=0,duration=0,fence=0; };
static ActivityCommand parse_activity(Db& db,const std::string& raw){
 if(raw.empty()||raw.size()>=512||raw.find('\0')!=std::string::npos)throw std::runtime_error("Invalid activity payload");
 Statement valid(db.db,"SELECT json_valid(?)");valid.text(1,raw);if(!valid.row()||valid.number(0)!=1)throw std::runtime_error("Invalid activity JSON");
 Statement unique(db.db,"SELECT 1 FROM json_tree(?) WHERE key IS NOT NULL GROUP BY parent,key HAVING COUNT(*)>1 LIMIT 1");unique.text(1,raw);if(unique.row())throw std::runtime_error("Duplicate JSON key");
 Statement q(db.db,R"SQL(WITH c(j) AS (VALUES(?)) SELECT json_type(j),json_extract(j,'$.op'),
 json_type(j,'$.action'),json_extract(j,'$.action'),json_type(j,'$.instance'),json_extract(j,'$.instance'),
 json_type(j,'$.id'),json_extract(j,'$.id'),json_type(j,'$.worker'),json_extract(j,'$.worker'),
 json_type(j,'$.now'),json_extract(j,'$.now'),json_type(j,'$.duration'),json_extract(j,'$.duration'),
 json_type(j,'$.fence'),json_extract(j,'$.fence') FROM c)SQL");
 q.text(1,raw);
 if(!q.row()||q.str(0)!="object"||q.str(1)!="activity"||q.str(2)!="text"||q.str(4)!="text"||q.str(6)!="text"||q.str(8)!="text"||q.str(10)!="integer")throw std::runtime_error("Invalid activity envelope");
 ActivityCommand c{q.str(3),q.str(5),q.str(7),q.str(9),q.number(11),q.number(13),q.number(15)};
 name(c.instance);name(c.id);name(c.worker);
 if(c.now<-TIME||c.now>TIME)throw std::runtime_error("Invalid activity time");
 if(c.action=="claim"){
  if(q.str(12)!="integer"||c.duration<1||c.duration>86400000||!q.null(14))throw std::runtime_error("Invalid lease duration");
 }else if(c.action=="complete"||c.action=="fail"){
  if(q.str(14)!="integer"||c.fence<=0||c.fence>SAFE||!q.null(12))throw std::runtime_error("Invalid lease fence");
 }else if(c.action=="expire"){
  if(q.str(14)!="integer"||c.fence<=0||c.fence>SAFE||!q.null(12))throw std::runtime_error("Invalid expiry fence");
 }else throw std::runtime_error("Unknown activity action");
 return c;
}
static Status activity_effect(Db& db,const ActivityCommand& c,int request,I index){
 auto a=load_activity(db,c.instance,c.id);if(!a)return Status::missing;
 if(c.now<a->changed)return Status::conflict;
 Command wc{c.now,c.now,a->expected,c.instance,"",""};
 Journal journal(db,wc,index);auto history=journal.load(c.instance);
 if(history.empty())return Status::missing;
 if(history.back().revision!=static_cast<std::uint64_t>(a->expected)){
   // No stale worker may mutate the process; retire only at/after the superseding valid time.
   Statement t(db.db,"SELECT valid_from FROM temporal_versions WHERE relation='@operator/workflow_events' AND entity_key=? AND tx_to IS NULL");
   t.text(1,c.instance+":"+std::to_string(history.back().revision));
   if(!t.row())throw std::runtime_error("Missing workflow revision");
   if(c.now>=t.number(0)&&(a->status=="ready"||a->status=="leased")){
      a->status="stale";a->changed=c.now;record_activity(db,c.instance,c.id,index,*a);
   }
   return Status::conflict;
 }
 if(c.action=="claim"){
   if(!claim(*a,c.worker,c.now,c.duration,index,TIME))return Status::conflict;
   record_activity(db,c.instance,c.id,index,*a);return Status::applied;
 }
 if(c.action=="expire"){
   if(a->status!="leased"||a->worker!=c.worker||a->fence!=c.fence||c.now<a->expires)return Status::conflict;
 }else if(!owns(*a,c.worker,c.fence,c.now))return Status::conflict;
 if(c.action!="complete"&&retry(*a,c.now,TIME)){
   record_activity(db,c.instance,c.id,index,*a);return Status::applied;
 }
 wc.event=c.action=="complete"?a->success:a->failure;
 auto graph=journal.pinned();if(graph.empty())throw std::runtime_error("Missing workflow definition");
 Engine engine(definition(db,graph),journal);
 auto result=engine.signal({c.instance,std::to_string(request),wc.event,static_cast<std::uint64_t>(wc.expected)});
 if(result.status!=Status::applied)return result.status;
 a->status=c.action=="complete"?"completed":"failed";a->changed=c.now;
 record_activity(db,c.instance,c.id,index,*a);return Status::applied;
}
static void apply_activity(Db& db,int request,int index,const std::string& raw){
 auto c=parse_activity(db,raw);
 db.exec("BEGIN IMMEDIATE");
 try{
   {Statement p(db.db,"SELECT command FROM local_receipts WHERE request_id=?");p.integer(1,request);
    if(p.row()){if(p.str(0)!=raw)throw std::runtime_error("Replicated request conflict");db.exec("ROLLBACK");return;}}
   I last=0,physical=c.now,logical=0;
   {Statement t(db.db,"SELECT tx,recorded_at,logical FROM temporal_transactions ORDER BY tx DESC LIMIT 1");
    if(t.row()){last=t.number(0);if(t.number(1)>=physical){physical=t.number(1);if(t.number(2)>=SAFE)throw std::runtime_error("Clock overflow");logical=t.number(2)+1;}}}
   if(index<=last)throw std::runtime_error("Non-monotonic replicated activity revision");
   {Statement t(db.db,"INSERT INTO temporal_transactions VALUES(?,?,?,?)");t.integer(1,index);t.integer(2,request);t.integer(3,physical);t.integer(4,logical);t.done();}
   auto status=activity_effect(db,c,request,index);
   {Statement r(db.db,"INSERT INTO local_receipts VALUES(?,?,?,?)");r.integer(1,request);r.integer(2,index);r.text(3,raw);r.text(4,outcome(status));r.done();}
   db.exec("COMMIT");
 }catch(...){try{db.exec("ROLLBACK");}catch(...){}throw;}
}
// Local diagnostic only: a worker must wait for a committed claim receipt.
static void ready_activities(Db& db,I now,I limit){
 Statement q(db.db,R"SQL(WITH latest AS (
 SELECT v.value_json,v.tx_from FROM temporal_versions v WHERE v.relation='@operator/workflow_activities' AND v.tx_to IS NULL
 AND NOT EXISTS(SELECT 1 FROM temporal_versions n WHERE n.relation=v.relation AND n.tx_to IS NULL AND n.tx_from>v.tx_from
 AND json_extract(n.value_json,'$.instance')=json_extract(v.value_json,'$.instance')
 AND json_extract(n.value_json,'$.id')=json_extract(v.value_json,'$.id')))
 SELECT value_json FROM latest WHERE json_extract(value_json,'$.changed')<=? AND
 ((json_extract(value_json,'$.status')='ready' AND json_extract(value_json,'$.available')<=?) OR
 (json_extract(value_json,'$.status')='leased' AND json_extract(value_json,'$.expires')<=?))
 ORDER BY tx_from LIMIT ?)SQL");
 q.integer(1,now);q.integer(2,now);q.integer(3,now);q.integer(4,limit);
 std::cout<<"[";bool first=true;while(q.row()){if(!first)std::cout<<",";first=false;std::cout<<q.str(0);}std::cout<<"]\n";
}
