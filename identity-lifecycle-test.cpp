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
}
