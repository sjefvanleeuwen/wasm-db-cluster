#pragma once
#include <cstdint>
#include <string>
namespace raftdb::workflow {
struct Activity {
    std::string kind, success, failure, worker, status="ready";
    std::int64_t expected=0, attempt=0, max_attempts=1, backoff=0;
    std::int64_t available=0, expires=0, fence=0, changed=0;
};
// Pure deterministic lease decisions. All times are explicitly supplied.
inline bool claim(Activity& a,const std::string& worker,std::int64_t now,
                  std::int64_t duration,std::int64_t fence,std::int64_t limit) {
    if(now<a.changed||duration<=0||now>limit-duration||a.attempt>=a.max_attempts||
       !((a.status=="ready"&&now>=a.available)||(a.status=="leased"&&now>=a.expires)))return false;
    a.status="leased";a.worker=worker;a.fence=fence;a.expires=now+duration;
    ++a.attempt;a.changed=now;return true;
}
inline bool owns(const Activity& a,const std::string& worker,std::int64_t fence,std::int64_t now) {
    return a.status=="leased"&&a.worker==worker&&a.fence==fence&&now>=a.changed&&now<a.expires;
}
inline bool retry(Activity& a,std::int64_t now,std::int64_t limit) {
    if(a.attempt>=a.max_attempts||now>limit-a.backoff)return false;
    a.status="ready";a.available=now+a.backoff;a.changed=now;a.worker.clear();a.expires=0;
    return true;
}
}
