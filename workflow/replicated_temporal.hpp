// Included by native-raft-runtime.cpp after its local SQLite bindings.
// Only invoked while applying an authoritative committed Raft entry.
#pragma once
#include "engine.hpp"
#include "activity.hpp"
namespace workflow_replication {
using namespace raftdb::workflow;
static void name(const std::string& value){
 if(value.empty()||value.size()>48)throw std::runtime_error("Invalid workflow identifier");
 for(unsigned char c:value)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'))
   throw std::runtime_error("Invalid workflow identifier");
}
static Definition definition(Db& db,const std::string& raw){
 Statement q(db.db,"SELECT json_type(?,'$.id'),json_extract(?,'$.id'),json_type(?,'$.version'),json_extract(?,'$.version'),json_type(?,'$.initial'),json_extract(?,'$.initial'),json_type(?,'$.steps')");
 for(int i=1;i<=7;++i)q.text(i,raw);
 if(!q.row()||q.str(0)!="text"||q.str(2)!="text"||q.str(4)!="text"||q.str(6)!="object")throw std::runtime_error("Invalid workflow definition");
 Definition d{q.str(1),q.str(3),q.str(5),{}};name(d.id);name(d.version);name(d.initial);
 Statement nodes(db.db,"SELECT key,value,type FROM json_each(?,'$.steps') ORDER BY key");nodes.text(1,raw);
 while(nodes.row()){
   const auto id=nodes.str(0);name(id);
   if(nodes.str(2)!="object"||d.steps.size()>=24)throw std::runtime_error("Invalid workflow step");
   Step s;Statement edges(db.db,"SELECT key,value,type FROM json_each(?) ORDER BY key");edges.text(1,nodes.str(1));
   while(edges.row()){
     auto e=edges.str(0),to=edges.str(1);name(e);name(to);
     if(edges.str(2)!="text"||s.transitions.size()>=24||!s.transitions.emplace(e,to).second)throw std::runtime_error("Invalid workflow edge");
   }
   s.terminal=s.transitions.empty();if(!d.steps.emplace(id,std::move(s)).second)throw std::runtime_error("Duplicate workflow step");
 }
 d.validate();return d;
}
struct TimerSpec { std::string id,event; I due=0; };
struct Command { I recorded, effective, expected;std::string instance,event,graph;
 std::optional<TimerSpec> timer;std::string fire;
 std::optional<Activity> activity;std::string activity_id; };
static Command parse(Db& db,const std::string& raw){
 if(raw.empty()||raw.size()>=512||raw.find('\0')!=std::string::npos)throw std::runtime_error("Invalid workflow payload");
 Statement valid(db.db,"SELECT json_valid(?)");valid.text(1,raw);if(!valid.row()||valid.number(0)!=1)throw std::runtime_error("Invalid workflow JSON");
 Statement unique(db.db,"SELECT 1 FROM json_tree(?) WHERE key IS NOT NULL GROUP BY parent,key HAVING COUNT(*)>1 LIMIT 1");unique.text(1,raw);if(unique.row())throw std::runtime_error("Duplicate JSON key");
 Statement q(db.db,R"SQL(WITH c(j) AS (VALUES(?)) SELECT json_type(j),json_extract(j,'$.op'),
 json_type(j,'$.ts'),json_extract(j,'$.ts'),json_type(j,'$.at'),json_extract(j,'$.at'),
 json_type(j,'$.expected'),json_extract(j,'$.expected'),json_type(j,'$.instance'),json_extract(j,'$.instance'),
 json_type(j,'$.event'),json_extract(j,'$.event'),json_type(j,'$.definition'),json_extract(j,'$.definition') FROM c)SQL");
 q.text(1,raw);if(!q.row()||q.str(0)!="object"||q.str(1)!="workflow"||q.str(2)!="integer"||q.str(4)!="integer"||q.str(6)!="integer"||q.str(8)!="text"||q.str(10)!="text")throw std::runtime_error("Invalid workflow envelope");
 Command c{q.number(3),q.number(5),q.number(7),q.str(9),q.str(11),{}};
 if(c.recorded<-TIME||c.recorded>TIME||c.effective<-TIME||c.effective>TIME||c.expected<0||c.expected>=SAFE)throw std::runtime_error("Invalid workflow time or revision");
 name(c.instance);
 if(c.event.empty()){
   if(c.expected!=0||q.str(12)!="object")throw std::runtime_error("Start requires definition and revision zero");
   c.graph=q.str(13);definition(db,c.graph);
 }else{
   name(c.event);
   if(c.expected==0||!q.null(12))throw std::runtime_error("Signal requires positive revision and no definition");
 }
 Statement extra(db.db,R"SQL(WITH c(j) AS (VALUES(?)) SELECT
 json_type(j,'$.timer'),json_type(j,'$.timer.id'),json_extract(j,'$.timer.id'),
 json_type(j,'$.timer.event'),json_extract(j,'$.timer.event'),
 json_type(j,'$.timer.due'),json_extract(j,'$.timer.due'),
 json_type(j,'$.fire'),json_extract(j,'$.fire') FROM c)SQL");
 extra.text(1,raw);if(!extra.row())throw std::runtime_error("Invalid timer fields");
 if(!extra.null(0)){
   if(extra.str(0)!="object"||extra.str(1)!="text"||extra.str(3)!="text"||extra.str(5)!="integer")throw std::runtime_error("Invalid timer");
   TimerSpec t{extra.str(2),extra.str(4),extra.number(6)};name(t.id);name(t.event);
   if(t.due<c.effective||t.due>TIME)throw std::runtime_error("Invalid timer due time");
   c.timer=std::move(t);
 }
 if(!extra.null(7)){
   if(extra.str(7)!="text"||c.event.empty()||c.timer)throw std::runtime_error("Invalid timer fire");
   c.fire=extra.str(8);name(c.fire);
 }
 Statement a(db.db,R"SQL(WITH c(j) AS (VALUES(?)) SELECT
 json_type(j,'$.activity'),json_type(j,'$.activity.id'),json_extract(j,'$.activity.id'),
 json_type(j,'$.activity.kind'),json_extract(j,'$.activity.kind'),
 json_type(j,'$.activity.success'),json_extract(j,'$.activity.success'),
 json_type(j,'$.activity.failure'),json_extract(j,'$.activity.failure'),
 json_type(j,'$.activity.attempts'),json_extract(j,'$.activity.attempts'),
 json_type(j,'$.activity.backoff'),json_extract(j,'$.activity.backoff') FROM c)SQL");
 a.text(1,raw);if(!a.row())throw std::runtime_error("Invalid activity fields");
 if(!a.null(0)){
   if(a.str(0)!="object"||a.str(1)!="text"||a.str(3)!="text"||a.str(5)!="text"||a.str(7)!="text"||a.str(9)!="integer"||a.str(11)!="integer"||c.timer||!c.fire.empty())throw std::runtime_error("Invalid activity specification");
   Activity v; c.activity_id=a.str(2);v.kind=a.str(4);v.success=a.str(6);v.failure=a.str(8);
   name(c.activity_id);name(v.kind);name(v.success);name(v.failure);
   v.max_attempts=a.number(10);v.backoff=a.number(12);v.available=v.changed=c.effective;
   if(v.max_attempts<1||v.max_attempts>20||v.backoff<0||v.backoff>86400000)throw std::runtime_error("Invalid retry policy");
   c.activity=std::move(v);
 }
 return c;
}
static std::optional<Activity> load_activity(Db& db,const std::string& instance,const std::string& id){
 Statement q(db.db,R"SQL(SELECT json_extract(value_json,'$.kind'),json_extract(value_json,'$.success'),
 json_extract(value_json,'$.failure'),json_extract(value_json,'$.worker'),json_extract(value_json,'$.status'),
 json_extract(value_json,'$.expected'),json_extract(value_json,'$.attempt'),json_extract(value_json,'$.maxAttempts'),
 json_extract(value_json,'$.backoff'),json_extract(value_json,'$.available'),json_extract(value_json,'$.expires'),
 json_extract(value_json,'$.fence'),json_extract(value_json,'$.changed') FROM temporal_versions
 WHERE relation='@operator/workflow_activities' AND tx_to IS NULL AND json_extract(value_json,'$.instance')=? AND json_extract(value_json,'$.id')=? ORDER BY tx_from DESC LIMIT 1)SQL");
 q.text(1,instance);q.text(2,id);if(!q.row())return {};
 return Activity{q.str(0),q.str(1),q.str(2),q.str(3),q.str(4),q.number(5),q.number(6),q.number(7),q.number(8),q.number(9),q.number(10),q.number(11),q.number(12)};
}
static void record_activity(Db& db,const std::string& instance,const std::string& id,I index,const Activity& a){
 Statement q(db.db,R"SQL(INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)
 VALUES('@operator/workflow_activities',?,?,NULL,?,NULL,json_object('instance',?,'id',?,'kind',?,'success',?,'failure',?,'worker',?,'status',?,'expected',?,'attempt',?,'maxAttempts',?,'backoff',?,'available',?,'expires',?,'fence',?,'changed',?)))SQL");
 q.text(1,instance+":"+id+":"+std::to_string(index));q.integer(2,a.changed);q.integer(3,index);
 q.text(4,instance);q.text(5,id);q.text(6,a.kind);q.text(7,a.success);q.text(8,a.failure);q.text(9,a.worker);q.text(10,a.status);
 q.integer(11,a.expected);q.integer(12,a.attempt);q.integer(13,a.max_attempts);q.integer(14,a.backoff);
 q.integer(15,a.available);q.integer(16,a.expires);q.integer(17,a.fence);q.integer(18,a.changed);q.done();
}
struct TimerState { std::string event; I due, revision; };
static std::string timer_key(const std::string& instance,const std::string& id,int n){
 return instance+":"+id+":"+std::to_string(n);
}
static bool timer_exists(Db& db,const std::string& key){
 Statement q(db.db,"SELECT 1 FROM temporal_versions WHERE relation='@operator/workflow_timers' AND entity_key=? AND tx_to IS NULL");
 q.text(1,key);return q.row();
}
static std::optional<TimerState> pending_timer(Db& db,const Command& c){
 if(timer_exists(db,timer_key(c.instance,c.fire,2)))return {};
 Statement q(db.db,"SELECT json_extract(value_json,'$.event'),json_extract(value_json,'$.due'),json_extract(value_json,'$.expected') FROM temporal_versions WHERE relation='@operator/workflow_timers' AND entity_key=? AND tx_to IS NULL");
 q.text(1,timer_key(c.instance,c.fire,1));
 if(!q.row())return {};
 return TimerState{q.str(0),q.number(1),q.number(2)};
}
static void timer_record(Db& db,const Command& c,I index,const std::string& id,const TimerState& t,const std::string& status){
 Statement q(db.db,R"SQL(INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)
 VALUES('@operator/workflow_timers',?,?,NULL,?,NULL,json_object('instance',?,'id',?,'event',?,'due',?,'expected',?,'status',?)))SQL");
 q.text(1,timer_key(c.instance,id,status=="pending"?1:2));q.integer(2,c.effective);q.integer(3,index);
 q.text(4,c.instance);q.text(5,id);q.text(6,t.event);q.integer(7,t.due);q.integer(8,t.revision);q.text(9,status);q.done();
}
// Diagnostic only: a scheduler must submit a fire command and check its receipt.
// Duplicate or stale observations cannot bypass committed state validation.
static void due_timers(Db& db,I now,I limit){
 Statement q(db.db,R"SQL(SELECT p.value_json FROM temporal_versions p
 WHERE p.relation='@operator/workflow_timers' AND p.tx_to IS NULL
 AND json_extract(p.value_json,'$.status')='pending' AND json_extract(p.value_json,'$.due')<=?
 AND NOT EXISTS(SELECT 1 FROM temporal_versions f WHERE f.relation=p.relation AND f.tx_to IS NULL
 AND f.entity_key=substr(p.entity_key,1,length(p.entity_key)-1)||'2')
 ORDER BY CAST(json_extract(p.value_json,'$.due') AS INTEGER),p.entity_key LIMIT ?)SQL");
 q.integer(1,now);q.integer(2,limit);
 std::cout<<"[";bool first=true;while(q.row()){if(!first)std::cout<<",";first=false;std::cout<<q.str(0);}std::cout<<"]\n";
}
struct Journal : Store {
 Db& db;const Command& cmd;I index;std::string graph;
 const char* relation;std::string actor;
 Journal(Db& d,const Command& c,I rev,const char* table="@operator/workflow_events",std::string writer={}):
  db(d),cmd(c),index(rev),relation(table),actor(std::move(writer)){}
 std::vector<Record> load(const std::string& id) override {
   Statement s(db.db,R"SQL(SELECT json_extract(value_json,'$.instance'),json_extract(value_json,'$.definition'),
 json_extract(value_json,'$.version'),json_extract(value_json,'$.command'),json_extract(value_json,'$.event'),
 json_extract(value_json,'$.from'),json_extract(value_json,'$.to'),json_extract(value_json,'$.revision'),
 json_extract(value_json,'$.terminal') FROM temporal_versions
 WHERE relation=? AND tx_to IS NULL AND json_extract(value_json,'$.instance')=?
 ORDER BY CAST(json_extract(value_json,'$.revision') AS INTEGER))SQL");
   s.text(1,relation);s.text(2,id);std::vector<Record> out;
   while(s.row()){
     if(s.number(7)!=static_cast<I>(out.size()+1))throw std::runtime_error("Corrupt workflow history");
     out.push_back({s.str(0),s.str(1),s.str(2),s.str(3),s.str(4),s.str(5),s.str(6),
       static_cast<std::uint64_t>(s.number(7)),s.number(8)!=0});
   }return out;
 }
 std::string pinned(){
   Statement s(db.db,"SELECT json_extract(value_json,'$.graph') FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL");
   s.text(1,relation);s.text(2,cmd.instance+":1");return s.row()?s.str(0):"";
 }
 Status commit(const Record& r,std::uint64_t expected) override {
   // Outer BEGIN IMMEDIATE and Raft serialization protect this check.
   auto old=load(r.instance);
   for(const auto& row:old)if(row.command==r.command)return Status::duplicate;
   if(old.size()!=expected)return Status::conflict;
   if(!old.empty()){
     Statement s(db.db,"SELECT valid_from FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL");
     s.text(1,relation);s.text(2,r.instance+":"+std::to_string(expected));
     if(!s.row())throw std::runtime_error("Missing workflow revision");
     if(cmd.effective<s.number(0))return Status::conflict;
   }
   Statement s(db.db,R"SQL(INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)
 VALUES(?,?,?,NULL,?,NULL,json_patch(json_object('instance',?,'definition',?,'version',?,'command',?,'event',?,
 'from',?,'to',?,'revision',?,'terminal',?,'graph',json(?)),?)))SQL");
   s.text(1,relation);s.text(2,r.instance+":"+std::to_string(r.revision));s.integer(3,cmd.effective);s.integer(4,index);
   s.text(5,r.instance);s.text(6,r.definition);s.text(7,r.version);s.text(8,r.command);s.text(9,r.event);
   s.text(10,r.from);s.text(11,r.to);s.integer(12,static_cast<I>(r.revision));s.integer(13,r.terminal?1:0);
   s.text(14,r.revision==1?graph:"null");s.text(15,actor.empty()?"{}":native_query::J{{"actor",actor}}.dump());s.done();
   return Status::applied;
 }
};
static std::string outcome(Status s){
 switch(s){
  case Status::applied:return "applied";
  case Status::duplicate:return "workflow-duplicate";
  case Status::conflict:return "workflow-conflict";
  case Status::invalid:return "workflow-invalid";
  case Status::missing:return "workflow-missing";
  case Status::finished:return "workflow-finished";
 }
 throw std::runtime_error("Unknown workflow outcome");
}
#include "replicated_activity.inc"
static void apply(Db& db,int request,int index,const std::string& raw){
 auto c=parse(db,raw);
 db.exec("BEGIN IMMEDIATE");
 try{
   {Statement p(db.db,"SELECT command FROM local_receipts WHERE request_id=?");p.integer(1,request);
    if(p.row()){if(p.str(0)!=raw)throw std::runtime_error("Replicated request conflict");db.exec("ROLLBACK");return;}}
   I last=0,physical=c.recorded,logical=0;
   {Statement t(db.db,"SELECT tx,recorded_at,logical FROM temporal_transactions ORDER BY tx DESC LIMIT 1");
    if(t.row()){last=t.number(0);if(t.number(1)>=physical){physical=t.number(1);if(t.number(2)>=SAFE)throw std::runtime_error("Clock overflow");logical=t.number(2)+1;}}}
   if(index<=last)throw std::runtime_error("Non-monotonic replicated workflow revision");
   {Statement t(db.db,"INSERT INTO temporal_transactions VALUES(?,?,?,?)");t.integer(1,index);t.integer(2,request);t.integer(3,physical);t.integer(4,logical);t.done();}
   Journal journal(db,c,index);
   auto pinned=journal.pinned();Status status;
   std::optional<TimerState> firing;
   bool fire_allowed=true;
   if(!c.fire.empty()){
     firing=pending_timer(db,c);
     fire_allowed=firing&&firing->event==c.event&&firing->revision==c.expected
       &&c.effective>=firing->due&&c.recorded>=firing->due;
   }
   db.exec("SAVEPOINT workflow_effect");
   if(!fire_allowed)status=Status::invalid;
   else if(c.event.empty()){
     if(!pinned.empty())status=Status::conflict;
     else{
       journal.graph=c.graph;
       // Global immutable definition versions: identical normalized structure is required.
       auto d=definition(db,c.graph);bool conflict=false;
       Statement versions(db.db,"SELECT json_extract(value_json,'$.graph') FROM temporal_versions WHERE relation='@operator/workflow_events' AND tx_to IS NULL AND json_extract(value_json,'$.revision')=1 AND json_extract(value_json,'$.definition')=? AND json_extract(value_json,'$.version')=?");
       versions.text(1,d.id);versions.text(2,d.version);
       while(versions.row()){
         auto prior=definition(db,versions.str(0));
         if(prior.initial!=d.initial||prior.steps.size()!=d.steps.size()){conflict=true;break;}
         for(const auto& [id,step]:d.steps){
           auto i=prior.steps.find(id);if(i==prior.steps.end()||i->second.terminal!=step.terminal||i->second.transitions!=step.transitions){conflict=true;break;}
         }
         if(conflict)break;
       }
       if(conflict)status=Status::conflict;
       else {Engine engine(std::move(d),journal);status=engine.start(c.instance,std::to_string(request)).status;}
     }
   }else if(pinned.empty())status=Status::missing;
   else{
     Engine engine(definition(db,pinned),journal);
     status=engine.signal({c.instance,std::to_string(request),c.event,static_cast<std::uint64_t>(c.expected)}).status;
   }
   if(status==Status::applied&&c.timer){
     const auto history=journal.load(c.instance);
     auto d=definition(db,c.event.empty()?c.graph:pinned);
     const auto& step=d.steps.at(history.back().to);
     const auto& t=*c.timer;
     if(!step.transitions.count(t.event)||timer_exists(db,timer_key(c.instance,t.id,1))){
       db.exec("ROLLBACK TO workflow_effect");status=Status::invalid;
     }else timer_record(db,c,index,t.id,{t.event,t.due,static_cast<I>(history.back().revision)},"pending");
   }
   if(status==Status::applied&&c.activity){
     const auto history=journal.load(c.instance);
     auto d=definition(db,c.event.empty()?c.graph:pinned);
     const auto& step=d.steps.at(history.back().to);
     auto& a=*c.activity;
     if(!step.transitions.count(a.success)||!step.transitions.count(a.failure)||load_activity(db,c.instance,c.activity_id)){
       db.exec("ROLLBACK TO workflow_effect");status=Status::invalid;
     }else{
       a.expected=static_cast<I>(history.back().revision);
       record_activity(db,c.instance,c.activity_id,index,a);
     }
   }
   if(fire_allowed&&firing){
     if(status==Status::applied)timer_record(db,c,index,c.fire,*firing,"fired");
     else if(status==Status::conflict||status==Status::finished){
       // A timer is bound to the workflow revision which created it.
       // Only a superseded revision is permanently stale, not an early/malformed fire.
       auto current=journal.load(c.instance);
       if(!current.empty()&&current.back().revision!=static_cast<std::uint64_t>(firing->revision)){
         // Do not record staleness at an effective time preceding its cause.
         Statement v(db.db,"SELECT valid_from FROM temporal_versions WHERE relation='@operator/workflow_events' AND entity_key=? AND tx_to IS NULL");
         v.text(1,c.instance+":"+std::to_string(current.back().revision));
         if(!v.row())throw std::runtime_error("Missing superseding workflow event");
         if(c.effective>=v.number(0))timer_record(db,c,index,c.fire,*firing,"stale");
       }
     }
   }
   db.exec("RELEASE workflow_effect");
   {Statement r(db.db,"INSERT INTO local_receipts VALUES(?,?,?,?)");r.integer(1,request);r.integer(2,index);r.text(3,raw);r.text(4,outcome(status));r.done();}
   db.exec("COMMIT");
 }catch(...){try{db.exec("ROLLBACK");}catch(...){}throw;}
}
} // namespace workflow_replication
