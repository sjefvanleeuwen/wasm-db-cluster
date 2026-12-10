#include "composition.hpp"
#include "analytics.hpp"
#include "governance.hpp"
#include "worker_transport.hpp"
#include "activity.hpp"
#include <iostream>
#include <cstdlib>
using namespace raftdb::workflow;
void check(bool v){if(!v)std::abort();}
struct MemoryJournal : Store {
 std::vector<Record> rows;
 std::vector<Record> load(const std::string& id) override {
  std::vector<Record> out;for(const auto& r:rows)if(r.instance==id)out.push_back(r);return out;
 }
 Status commit(const Record& r,std::uint64_t expected) override {
  auto old=load(r.instance);
  for(const auto& v:old)if(v.command==r.command)return Status::duplicate;
  if(old.size()!=expected)return Status::conflict;
  rows.push_back(r);return Status::applied;
 }
};
struct Mock : WorkerTransport {
 bool accepted=false,finished=false;std::int64_t fence=17;
 std::optional<Lease> claim_committed(const Work&) override {return accepted?std::optional<Lease>{{fence}}:std::nullopt;}
 bool finish_committed(const Work&,Lease l,bool success) override {finished=success&&l.fence==fence;return finished;}
};
int main(){
 Definition branch{"branch","1","wait",{{"wait",{false,{{"done","end"}}}},{"end",{true,{}}}}};
 auto p=parallel("parallel","1",{branch,branch});
 check(p.steps.size()==4);
 MemoryJournal journal;Engine engine(p,journal);
 check(engine.start("a","start").status==Status::applied);
 check(engine.signal({"a","first","b1_done",1}).status==Status::applied);
 check(engine.signal({"a","first","b1_done",1}).status==Status::duplicate);
 Engine recovered(p,journal);
 check(recovered.signal({"a","second","b0_done",2}).record->terminal);
 check(journal.rows.size()==3);
 auto a=simulate(p,p.initial,{"b0_done","b1_done"}),b=simulate(p,p.initial,{"b1_done","b0_done"});
 check(a.terminal&&b.terminal&&a.state==b.state&&a.applied==2);
 check(!simulate(p,p.initial,{"b0_done"}).terminal);
 check(simulate(p,p.initial,{"b0_done","b0_done"}).applied==1);
 bool rejected=false;try{parallel("p","1",{branch,branch},3);}catch(const std::invalid_argument&){rejected=true;}check(rejected);
 auto sub=inline_subflow(branch,"end",branch,"sub_");
 check(simulate(sub,sub.initial,{"done","enter","done"}).terminal);
 auto saga=compensation_path({"payment","shipment"});
 check(simulate(saga,saga.initial,{"undo_shipment","undo_payment"}).terminal);
 check(simulate(saga,saga.initial,{"undo_payment"}).applied==0);
 std::vector<Rule> rules={{{{"risk","high"}},"manual"},{{{"risk","low"}},"automatic"}};
 check(decide(rules,{{"risk","high"}})=="manual");
 check(!decide(rules,{{"risk","unknown"}}));
 rules.push_back({{},"fallback"});rejected=false;try{decide(rules,{{"risk","high"}});}catch(const std::invalid_argument&){rejected=true;}check(rejected);
 check(decide(rules,{{"risk","high"}},true)=="manual");
 check(authorized({"alice",{"approver"}},{{"approver"},{},"alice"}));
 check(!authorized({"alice",{"approver","blocked"}},{{"approver"},{"blocked"},"alice"}));
 check(!authorized({"bob",{"approver"}},{{"approver"},{},"alice"}));
 Mock m;int calls=0;Work work{"order","send","email"};
 Handler h=[&](const Work&,const std::string& id,std::int64_t fence){++calls;return id=="order:send"&&fence==17;};
 check(!dispatch(m,work,h)&&calls==0);m.accepted=true;check(dispatch(m,work,h)&&calls==1&&m.finished);
 std::vector<std::string> submitted;
 OperatorTransport adapter([&](const std::string& raw)->std::optional<CommandReceipt>{
  submitted.push_back(raw);return CommandReceipt{true,17};
 },[]{return 123;}, "worker",100);
 check(dispatch(adapter,work,h));
 check(submitted.size()==2&&submitted[0].find("\"duration\":100")!=std::string::npos&&submitted[1].find("\"fence\":17")!=std::string::npos);
 std::vector<Observation> rows={{"a","","wait",1,100,1,false},{"a","wait","end",2,150,3,true},{"b","","wait",1,110,2,false},{"b","wait","end",2,200,4,true}};
 auto old=mine(rows,2,1000);check(old.instances==2&&old.completed==0);
 auto latest=mine(rows,4,1000);check(latest.completed==2&&latest.transitions==2&&latest.edges.at({"wait","end"}).total_dwell_ms==140);
 check(mine(rows,4,160).completed==1);
 Activity task;task.max_attempts=2;check(claim(task,"a",1,5,10,100));check(!owns(task,"a",10,6));check(claim(task,"b",6,5,11,100));check(!owns(task,"a",10,7));check(owns(task,"b",11,7));
 std::cout<<"workflow portable extension tests passed\n";
}
