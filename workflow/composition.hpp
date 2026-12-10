#pragma once
#include "engine.hpp"
#include <queue>
#include <set>
#include <utility>
namespace raftdb::workflow {
// Compile independent token branches to a bounded reachable product of states.
// Events are scoped by branch index, so interleavings are deterministic.
// The all-terminal product is the AND join. Result uses existing durable Engine.
inline Definition parallel(std::string id,std::string version,const std::vector<Definition>& branches,
                           std::size_t limit=24){
 if(branches.empty()||branches.size()>8||limit==0||limit>4096)throw std::invalid_argument("parallel bounds");
 using Tuple=std::vector<std::string>;
 Tuple initial;for(const auto& b:branches){b.validate();initial.push_back(b.initial);}
 Definition d{std::move(id),std::move(version),"p0",{}};
 std::map<Tuple,std::string> ids{{initial,"p0"}};std::queue<Tuple> pending;pending.push(initial);
 while(!pending.empty()){
  auto t=pending.front();pending.pop();Step step;
  for(std::size_t i=0;i<branches.size();++i)
   for(const auto& [event,target]:branches[i].steps.at(t[i]).transitions){
    auto n=t;n[i]=target;
    auto it=ids.find(n);
    if(it==ids.end()){
     if(ids.size()>=limit)throw std::invalid_argument("parallel product exceeds bound");
     it=ids.emplace(n,"p"+std::to_string(ids.size())).first;pending.push(n);
    }
    step.transitions.emplace("b"+std::to_string(i)+"_"+event,it->second);
   }
  step.terminal=step.transitions.empty();d.steps.emplace(ids.at(t),std::move(step));
 }
 d.validate();return d;
}
// Inline a sequential subflow at a terminal call-site. No separate child instance.
inline Definition inline_subflow(Definition parent,const std::string& call,const Definition& child,
                                  const std::string& prefix){
 parent.validate();child.validate();
 if(!parent.steps.count(call)||!parent.steps.at(call).terminal||prefix.empty())throw std::invalid_argument("invalid call site");
 for(const auto& [id,step]:child.steps){
  Step copy{step.terminal,{}};
  for(const auto& [event,target]:step.transitions)copy.transitions.emplace(event,prefix+target);
  if(!parent.steps.emplace(prefix+id,std::move(copy)).second)throw std::invalid_argument("subflow collision");
 }
 parent.steps.at(call)={false,{{"enter",prefix+child.initial}}};parent.validate();return parent;
}
// Explicit reverse-order saga path. Completion signals must be emitted by the
// compensation worker after its idempotent external effect succeeds.
inline Definition compensation_path(const std::vector<std::string>& completed){
 Definition d{"compensation","1","c0",{}};std::set<std::string> ids;
 for(const auto& id:completed)if(id.empty()||!ids.insert(id).second)throw std::invalid_argument("invalid compensation id");
 for(std::size_t i=0;i<completed.size();++i)
  d.steps.emplace("c"+std::to_string(i),Step{false,{{"undo_"+completed[completed.size()-1-i],"c"+std::to_string(i+1)}}});
 d.steps.emplace("c"+std::to_string(completed.size()),Step{true,{}});d.validate();return d;
}
}
