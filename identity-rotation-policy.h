#pragma once
// Deterministic transport view for controlled rotation with retained journal.
// A local staged key may only catch up as an excluded learner. Other slots
// always use the single committed active credential.
#include "identity-lifecycle.h"
namespace raft_identity {
struct RotationView {
 std::array<Pin,slots> certificates{},keys{};
 unsigned allowed=0;
 bool localEnabled=false,catchupOnly=false;
};
inline unsigned active_mask(const Registry& registry){
 unsigned mask=0;
 for(unsigned i=0;i<slots;++i){
  const auto& r=registry.records()[i];
  if(r.epoch&&!r.revoked&&r.active!=Pin{}&&registry.public_key(r.active)!=Pin{})mask|=1u<<i;
 }
 return mask;
}
inline RotationView rotation_view(const Registry& registry,unsigned self,const Pin& localCert,const Pin& localKey,
 unsigned committed,unsigned committedJoint,unsigned latest,unsigned latestJoint){
 RotationView v{};
 if(self>=slots||localCert==Pin{}||localKey==Pin{}||committed>=128||committedJoint>=128||latest>=128||latestJoint>=128)return v;
 v.allowed=active_mask(registry);
 for(unsigned i=0;i<slots;++i){
  if(v.allowed&(1u<<i)){v.certificates[i]=registry.records()[i].active;v.keys[i]=registry.public_key(v.certificates[i]);}
 }
 if(!(v.allowed&(1u<<self)))return v;
 if(v.certificates[self]==localCert&&v.keys[self]==localKey){v.localEnabled=true;return v;}
 const auto& record=registry.records()[self];
 // No local voting membership in either the latest or committed config.
 if(committedJoint||latestJoint||((committed|latest)&(1u<<self))||
    record.staged!=localCert||registry.public_key(localCert)!=localKey)return v;
 v.certificates[self]=localCert;v.keys[self]=localKey;v.localEnabled=true;v.catchupOnly=true;
 return v;
}
// A newly admitted credential can acknowledge replication while excluded.
 // An excluded learner does not advance another node's term.
inline bool admitted_learner_frame(unsigned emptyGenesisSlots,unsigned voters,int kind,int from,int term,int currentTerm){
 if(from<0||from>=static_cast<int>(slots))return false;
 if(!(emptyGenesisSlots&~voters&(1u<<from)))return true;
 return (kind==4||kind==6)&&term==currentTerm;
}
inline bool catchup_inbound(bool enabled,bool catchup,int kind,int from,unsigned voters){
 return enabled&&(!catchup||((kind==3||kind==5)&&from>=0&&from<7&&(voters&(1u<<from))));
}
inline bool catchup_outbound(bool enabled,bool catchup,int kind,int to,unsigned voters){
 return enabled&&(!catchup||((kind==4||kind==6)&&to>=0&&to<7&&(voters&(1u<<to))));
}
}
