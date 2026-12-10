#pragma once
#include "engine.hpp"
#include <set>
#include <functional>
namespace raftdb::workflow {
// Exact-match decision tables with explicit hit policy (unique or first).
// No implicit coercion and no arbitrary expression execution.
struct Rule {std::map<std::string,std::string> when;std::string result;};
inline std::optional<std::string> decide(const std::vector<Rule>& rules,
 const std::map<std::string,std::string>& facts,bool first=false){
 std::optional<std::string> out;
 for(const auto& r:rules){
  bool match=true;
  for(const auto& [key,value]:r.when){auto i=facts.find(key);if(i==facts.end()||i->second!=value){match=false;break;}}
  if(!match)continue;
  if(out)throw std::invalid_argument("non-unique decision");
  out=r.result;if(first)break;
 }
 return out;
}
struct Principal {std::string subject;std::set<std::string> roles;};
struct TaskPolicy {std::set<std::string> allow_roles,deny_roles;std::string assigned_subject;};
inline bool authorized(const Principal& p,const TaskPolicy& policy){
 if(p.subject.empty()||(!policy.assigned_subject.empty()&&policy.assigned_subject!=p.subject))return false;
 for(const auto& r:p.roles)if(policy.deny_roles.count(r))return false;
 for(const auto& r:p.roles)if(policy.allow_roles.count(r))return true;
 return false;
}
// Adapter contract: claims must be quorum confirmed before external handlers
// run. The handler receives a stable idempotency key and the committed fence.
// Result publication must validate the same fence; no effect runs during replay.
struct Work {std::string instance,id,kind;};
struct Lease {std::int64_t fence;};
class WorkerTransport {
public:
 virtual ~WorkerTransport()=default;
 virtual std::optional<Lease> claim_committed(const Work&)=0;
 virtual bool finish_committed(const Work&,Lease,bool success)=0;
};
using Handler=std::function<bool(const Work&,const std::string&,std::int64_t)>;
inline bool dispatch(WorkerTransport& transport,const Work& work,const Handler& handler){
 auto lease=transport.claim_committed(work);
 if(!lease||lease->fence<=0)return false;
 bool success=false;
 try{success=handler(work,work.instance+":"+work.id,lease->fence);}
 catch(...){success=false;}
 return transport.finish_committed(work,*lease,success);
}
}
