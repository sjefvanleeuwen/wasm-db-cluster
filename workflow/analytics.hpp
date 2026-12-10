#pragma once
#include "engine.hpp"
#include <algorithm>
#include <cmath>
namespace raftdb::workflow {
struct Observation {std::string instance,from,to;std::uint64_t revision;std::int64_t effective,tx;bool terminal;};
struct EdgeMetric {std::uint64_t count=0;long double total_dwell_ms=0;};
struct Metrics {
 std::uint64_t instances=0,completed=0,transitions=0;
 std::map<std::pair<std::string,std::string>,EdgeMetric> edges;
};
inline Metrics mine(std::vector<Observation> rows,std::int64_t tx,std::int64_t valid){
 rows.erase(std::remove_if(rows.begin(),rows.end(),[&](const auto& r){return r.tx>tx||r.effective>valid;}),rows.end());
 std::sort(rows.begin(),rows.end(),[](const auto& a,const auto& b){return a.instance!=b.instance?a.instance<b.instance:a.revision<b.revision;});
 Metrics result;const Observation* prior=nullptr;
 for(const auto& r:rows){
  if(!prior||prior->instance!=r.instance){
   if(r.revision!=1)throw std::invalid_argument("incomplete instance history");
   ++result.instances;
  }else{
   if(r.revision!=prior->revision+1||r.from!=prior->to||r.effective<prior->effective||prior->terminal)throw std::invalid_argument("invalid event history");
   auto& m=result.edges[{r.from,r.to}];++m.count;m.total_dwell_ms+=static_cast<long double>(r.effective)-prior->effective;++result.transitions;
  }
  if(r.terminal)++result.completed;
  prior=&r;
 }
 return result;
}
struct Simulation {std::string state;std::size_t applied=0;bool terminal=false;};
inline Simulation simulate(const Definition& d,const std::string& start,const std::vector<std::string>& events){
 d.validate();if(!d.steps.count(start))throw std::invalid_argument("unknown start");
 Simulation s{start,0,d.steps.at(start).terminal};
 for(const auto& e:events){
  const auto& edges=d.steps.at(s.state).transitions;auto i=edges.find(e);
  if(i==edges.end())break;
  s.state=i->second;++s.applied;s.terminal=d.steps.at(s.state).terminal;
 }
 return s;
}
}
