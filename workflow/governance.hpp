#pragma once
#include "engine.hpp"
#include <algorithm>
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
struct FeelDecimal {bool negative=false;std::string whole="0",fraction;};
inline std::string feel_trim(std::string value){
 auto space=[](char c){return c==' '||c=='\t'||c=='\r'||c=='\n';};
 while(!value.empty()&&space(value.front()))value.erase(value.begin());
 while(!value.empty()&&space(value.back()))value.pop_back();
 return value;
}
inline FeelDecimal feel_decimal(const std::string& raw){
 if(raw.empty()||raw.size()>128)throw std::invalid_argument("invalid FEEL decimal");
 const auto text=feel_trim(raw);
 if(text.empty()||text.size()>128)throw std::invalid_argument("invalid FEEL decimal");
 FeelDecimal value;std::size_t pos=0;
 if(text[pos]=='-'||text[pos]=='+'){value.negative=text[pos]=='-';if(++pos==text.size())throw std::invalid_argument("invalid FEEL decimal");}
 const auto dot=text.find('.',pos);
 const auto whole_end=dot==std::string::npos?text.size():dot;
 if(whole_end==pos||(dot!=std::string::npos&&dot+1==text.size()))
  throw std::invalid_argument("invalid FEEL decimal");
 for(std::size_t i=pos;i<text.size();++i)
  if(i!=dot&&(text[i]<'0'||text[i]>'9'))throw std::invalid_argument("invalid FEEL decimal");
 value.whole=text.substr(pos,whole_end-pos);
 if(dot!=std::string::npos)value.fraction=text.substr(dot+1);
 const auto first=value.whole.find_first_not_of('0');
 value.whole=first==std::string::npos?"0":value.whole.substr(first);
 while(!value.fraction.empty()&&value.fraction.back()=='0')value.fraction.pop_back();
 if(value.whole=="0"&&value.fraction.empty())value.negative=false;
 return value;
}
inline int feel_decimal_magnitude(const FeelDecimal& left,const FeelDecimal& right){
 if(left.whole.size()!=right.whole.size())return left.whole.size()<right.whole.size()?-1:1;
 if(left.whole!=right.whole)return left.whole<right.whole?-1:1;
 const auto length=std::max(left.fraction.size(),right.fraction.size());
 for(std::size_t i=0;i<length;++i){
  const char a=i<left.fraction.size()?left.fraction[i]:'0';
  const char b=i<right.fraction.size()?right.fraction[i]:'0';
  if(a!=b)return a<b?-1:1;
 }
 return 0;
}
inline int feel_decimal_compare(const FeelDecimal& left,const FeelDecimal& right){
 if(left.negative!=right.negative)return left.negative?-1:1;
 const auto magnitude=feel_decimal_magnitude(left,right);
 return left.negative?-magnitude:magnitude;
}
struct FeelDecimalTest {
 enum Kind {less,less_equal,greater,greater_equal,equal,not_equal,interval} kind;
 FeelDecimal low,high;bool include_low=false,include_high=false;
};
inline FeelDecimalTest feel_decimal_test(const std::string& raw){
 const auto text=feel_trim(raw);
 if(text.empty())throw std::invalid_argument("empty FEEL unary test");
 std::string op;
 if(text.rfind("<=",0)==0)op="<=";
 else if(text.rfind(">=",0)==0)op=">=";
 else if(text.rfind("!=",0)==0)op="!=";
 else if(text[0]=='<')op="<";
 else if(text[0]=='>')op=">";
 else if(text[0]=='=')op="=";
 if(!op.empty()){
  const auto endpoint=feel_decimal(feel_trim(text.substr(op.size())));
  FeelDecimalTest result{};result.low=endpoint;
  if(op=="<")result.kind=FeelDecimalTest::less;
  else if(op=="<="){result.kind=FeelDecimalTest::less_equal;result.include_high=true;}
  else if(op==">")result.kind=FeelDecimalTest::greater;
  else if(op==">="){result.kind=FeelDecimalTest::greater_equal;result.include_low=true;}
  else if(op=="=")result.kind=FeelDecimalTest::equal;
  else result.kind=FeelDecimalTest::not_equal;
  return result;
 }
 if((text.front()!='['&&text.front()!='(')||(text.back()!=']'&&text.back()!=')'))
  throw std::invalid_argument("unsupported FEEL decimal unary test");
 const auto separator=text.find("..",1);
 if(separator==std::string::npos||text.find("..",separator+2)!=std::string::npos)
  throw std::invalid_argument("invalid FEEL decimal interval");
 FeelDecimalTest result{};result.kind=FeelDecimalTest::interval;
 result.low=feel_decimal(feel_trim(text.substr(1,separator-1)));
 result.high=feel_decimal(feel_trim(text.substr(separator+2,text.size()-separator-3)));
 result.include_low=text.front()=='[';result.include_high=text.back()==']';
 if(feel_decimal_compare(result.low,result.high)>0)
  throw std::invalid_argument("reversed FEEL decimal interval");
 return result;
}
inline bool feel_decimal_test_matches(const std::string& raw,const std::string& fact){
 const auto value=feel_decimal(fact);const auto test=feel_decimal_test(raw);
 const auto comparison=feel_decimal_compare(value,test.low);
 switch(test.kind){
  case FeelDecimalTest::less:return comparison<0;
  case FeelDecimalTest::less_equal:return comparison<=0;
  case FeelDecimalTest::greater:return comparison>0;
  case FeelDecimalTest::greater_equal:return comparison>=0;
  case FeelDecimalTest::equal:return comparison==0;
  case FeelDecimalTest::not_equal:return comparison!=0;
  case FeelDecimalTest::interval:{
   const auto low=feel_decimal_compare(value,test.low),high=feel_decimal_compare(value,test.high);
   return (low>0||(low==0&&test.include_low))&&(high<0||(high==0&&test.include_high));
  }
 }
 return false;
}
inline std::optional<std::string> decide_feel_decimal(const std::vector<Rule>& rules,
 const std::map<std::string,std::string>& facts,bool first=false){
 std::optional<std::string> out;
 for(const auto& rule:rules){
  bool match=true;
  for(const auto& [key,test]:rule.when){
   const auto fact=facts.find(key);
   if(fact==facts.end()||!feel_decimal_test_matches(test,fact->second)){match=false;break;}
  }
  if(!match)continue;
  if(out)throw std::invalid_argument("non-unique FEEL decision");
  out=rule.result;if(first)break;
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
