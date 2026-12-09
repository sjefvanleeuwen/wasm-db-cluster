#include "identity-lifecycle.h"
#include <cassert>
using namespace raft_identity;
int main(){
 Registry r;Pin a{},b{};a[0]=1;b[0]=2;
 assert(!r.apply({0,0,Action::enroll,a},7));
 assert(r.apply({3,0,Action::enroll,a},7));
 assert(!r.apply({4,0,Action::enroll,a},7));
 assert(!r.apply({3,0,Action::stage,b},7));
 assert(r.apply({3,1,Action::stage,b},15));
 assert(!r.apply({3,2,Action::activate,b},15));
 assert(r.apply({3,2,Action::activate,b},7));
 assert(r.records()[3].active==b);
 assert(!r.apply({3,3,Action::revoke,{}},15));
 assert(r.apply({3,3,Action::revoke,{}},7));
 assert(!r.apply({3,4,Action::stage,a},7));
 assert(r.records()[3].epoch==4&&r.records()[3].revoked);
 assert(!r.apply({7,0,Action::enroll,a},7));
 auto bytes=r.snapshot();Registry restored;
 assert(restored.restore(bytes)&&restored.snapshot()==bytes);
 assert(!restored.apply({3,3,Action::stage,a},7));
 auto bad=bytes;bad[3]=2;
 assert(!restored.restore(bad)&&restored.snapshot()==bytes);
 bad=bytes;bad[4+3*73+72]=2;
 assert(!restored.restore(bad)&&restored.snapshot()==bytes);
 bad=bytes;bad[4+8]=1;
 assert(!restored.restore(bad)&&restored.snapshot()==bytes);
 Registry staged;assert(staged.apply({3,0,Action::enroll,a},7));
 assert(staged.apply({3,1,Action::stage,b},7));
 auto stagedBytes=staged.snapshot();assert(restored.restore(stagedBytes));
 assert(restored.apply({3,2,Action::activate,b},7));
 assert(staged.apply({3,2,Action::activate,b},7));
 assert(restored.snapshot()==staged.snapshot());
 bad=stagedBytes;bad[4+4*73+7]=1;bad[4+4*73+8]=1;
 assert(!restored.restore(bad)&&restored.snapshot()==staged.snapshot());
 Registry replayed;Command command{};
 assert(encode({3,0,Action::enroll,a},command));
 assert(replayed.apply_committed(command,7));
 auto original=replayed.snapshot();
 assert(!replayed.apply_committed(command,7));
 for(unsigned pos: {0u,3u,4u,5u}){
  auto invalid=command;invalid[pos]=255;
  assert(!replayed.apply_committed(invalid,7));
  assert(replayed.snapshot()==original);
 }
 assert(!encode({3,1,Action::revoke,b},command));
 assert(encode({3,1,Action::stage,b},command));
 assert(replayed.apply_committed(command,7));
 assert(encode({3,2,Action::activate,b},command));
 assert(!replayed.apply_committed(command,15));
 assert(replayed.apply_committed(command,7));
 assert(replayed.snapshot()==staged.snapshot());
 Change wide{6,0xfedcba9876543210ULL,Action::stage,b},decoded{};
 assert(encode(wide,command)&&decode(command,decoded));
 assert(decoded.expected==wide.expected&&decoded.slot==6&&decoded.pin==b);
}
