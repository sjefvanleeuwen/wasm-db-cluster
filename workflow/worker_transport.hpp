#pragma once
#include "governance.hpp"
#include <cstdint>
namespace raftdb::workflow {
// A host supplies transport, durable unique request IDs, receipt waiting and
// an authenticated clock. No native OS or browser dependencies in this layer.
struct CommandReceipt {bool applied=false;std::int64_t revision=0;};
using CommittedSubmit=std::function<std::optional<CommandReceipt>(const std::string&)>;
using Clock=std::function<std::int64_t()>;
inline std::string wire_id(const std::string& value){
 if(value.empty()||value.size()>48)throw std::invalid_argument("invalid identifier");
 for(char c:value)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'))throw std::invalid_argument("invalid identifier");
 return "\""+value+"\"";
}
class OperatorTransport final:public WorkerTransport{
 CommittedSubmit submit_;Clock clock_;std::string worker_;std::int64_t duration_;
 std::string envelope(const Work& w,const std::string& action){
  return "{\"op\":\"activity\",\"action\":"+wire_id(action)+",\"instance\":"+wire_id(w.instance)+",\"id\":"+wire_id(w.id)+",\"worker\":"+wire_id(worker_)+",\"now\":"+std::to_string(clock_());
 }
public:
 OperatorTransport(CommittedSubmit submit,Clock clock,std::string worker,std::int64_t duration)
  :submit_(std::move(submit)),clock_(std::move(clock)),worker_(std::move(worker)),duration_(duration){
   wire_id(worker_);if(duration_<1||duration_>86400000)throw std::invalid_argument("lease duration");
 }
 std::optional<Lease> claim_committed(const Work& w) override {
  auto r=submit_(envelope(w,"claim")+",\"duration\":"+std::to_string(duration_)+"}");
  if(!r||!r->applied||r->revision<=0)return {};return Lease{r->revision};
 }
 bool finish_committed(const Work& w,Lease lease,bool success) override {
  if(lease.fence<=0)return false;
  auto r=submit_(envelope(w,success?"complete":"fail")+",\"fence\":"+std::to_string(lease.fence)+"}");
  return r&&r->applied;
 }
};
}
