// Deterministic rotation authorization and message-type gating.
#include "identity-rotation-policy.h"
#include <cassert>
using namespace raft_identity;
static Pin pin(unsigned value){Pin p{};p[0]=static_cast<unsigned char>(value);return p;}
int main(){
 Registry registry;std::array<Pin,slots> certificates{},keys{};
 for(unsigned i=0;i<slots;++i){certificates[i]=pin(i+1);keys[i]=pin(i+20);}
 assert(registry.bootstrap(pin(90),certificates,keys,15));
 auto candidate=pin(100),candidateKey=pin(101);
 assert(registry.apply({3,1,Action::stage,candidate,candidateKey},15));
 auto view=[&](const Pin& cert,const Pin& key,unsigned committed,unsigned cj,unsigned latest,unsigned lj){
  return rotation_view(registry,3,cert,key,committed,cj,latest,lj);
 };
 assert(!view(candidate,candidateKey,15,0,15,0).localEnabled);
 assert(!view(candidate,candidateKey,7,0,15,0).localEnabled);
 assert(!view(candidate,candidateKey,15,7,15,7).localEnabled);
 assert(!view(candidate,candidateKey,7,0,7,15).localEnabled);
 assert(!view(candidate,pin(102),7,0,7,0).localEnabled);
 auto c=view(candidate,candidateKey,7,0,7,0);
 assert(c.localEnabled&&c.catchupOnly&&c.certificates[3]==candidate&&c.allowed==127);
 auto peer=rotation_view(registry,0,certificates[0],keys[0],7,0,7,0);
 assert(peer.certificates[3]==certificates[3]&&!peer.catchupOnly);
 for(int kind=1;kind<=6;++kind){
  assert(catchup_inbound(true,true,kind,0,7)==(kind==3||kind==5));
  assert(catchup_outbound(true,true,kind,0,7)==(kind==4||kind==6));
  assert(!catchup_inbound(true,true,kind,4,7));
  assert(!catchup_outbound(true,true,kind,4,7));
  assert(!catchup_inbound(false,false,kind,0,7));
  assert(!catchup_outbound(false,false,kind,0,7));
  assert(admitted_learner_frame(24,7,kind,3,5,5)==(kind==4||kind==6));
  assert(!admitted_learner_frame(24,7,kind,3,6,5));
  assert(admitted_learner_frame(24,15,kind,3,6,5));
  assert(admitted_learner_frame(24,7,kind,0,6,5));
 }
 assert(!registry.apply({3,2,Action::activate,candidate},15));
 assert(registry.apply({3,2,Action::activate,candidate},7));
 assert(!view(certificates[3],keys[3],7,0,7,0).localEnabled);
 c=view(candidate,candidateKey,7,0,7,0);
 assert(c.localEnabled&&!c.catchupOnly&&c.certificates[3]==candidate);
 assert(registry.apply({3,3,Action::revoke,{}},7));
 assert(!view(candidate,candidateKey,7,0,7,0).localEnabled);
 assert(active_mask(registry)==119);
}
