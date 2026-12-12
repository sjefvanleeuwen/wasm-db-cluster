#pragma once
#include "engine.hpp"
#include <set>
#include <functional>
#include <algorithm>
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

// Bounded FEEL unary tests for decimal-only decision inputs. This deliberately
// implements only numeric literals, comparisons and closed/open intervals from
// DMN 1.5 grammar rules 7-12, including `not(...)` over positive tests;
// expressions, names, exponent notation, and arbitrary FEEL evaluation are
// rejected. Numeric literals that cannot be
// represented exactly within FEEL's Decimal128 precision/range are rejected;
// this profile never silently rounds.
namespace feel_decimal {
struct Decimal { bool negative=false; std::string integer="0",fraction; };
struct Test {
 enum class Kind { any, equal, not_equal, less, less_equal, greater, greater_equal, interval, negated };
 Kind kind=Kind::any;
 Decimal first,second;
 bool include_first=false,include_second=false;
 std::vector<Test> alternatives;
};

inline std::string trim(std::string text){
 auto space=[](unsigned char c){return c==' '||c=='\t'||c=='\r'||c=='\n';};
 while(!text.empty()&&space(static_cast<unsigned char>(text.front())))text.erase(text.begin());
 while(!text.empty()&&space(static_cast<unsigned char>(text.back())))text.pop_back();
 return text;
}
inline Decimal parse(const std::string& text){
 if(text.empty()||text.size()>128)throw std::invalid_argument("invalid FEEL decimal");
 Decimal out;std::size_t i=0;
 if(text[i]=='-'){out.negative=true;if(++i==text.size())throw std::invalid_argument("invalid FEEL decimal");}
 const auto dot=text.find('.',i);
 const auto integer_end=dot==std::string::npos?text.size():dot;
 if(integer_end==i&&dot==std::string::npos)throw std::invalid_argument("invalid FEEL decimal");
 for(std::size_t n=i;n<integer_end;++n)if(text[n]<'0'||text[n]>'9')throw std::invalid_argument("invalid FEEL decimal");
 if(dot!=std::string::npos){
  if(dot+1==text.size())throw std::invalid_argument("invalid FEEL decimal");
  for(std::size_t n=dot+1;n<text.size();++n)if(text[n]<'0'||text[n]>'9')throw std::invalid_argument("invalid FEEL decimal");
 }
 out.integer=integer_end==i?"0":text.substr(i,integer_end-i);
 if(dot!=std::string::npos)out.fraction=text.substr(dot+1);
 const auto nonzero=out.integer.find_first_not_of('0');
 out.integer=nonzero==std::string::npos?"0":out.integer.substr(nonzero);
 while(!out.fraction.empty()&&out.fraction.back()=='0')out.fraction.pop_back();
 const bool zero=out.integer=="0"&&out.fraction.empty();
 if(zero)out.negative=false;
 else{
  std::string significand=out.integer+out.fraction;
  const auto first=significand.find_first_not_of('0');
  if(first==std::string::npos)throw std::invalid_argument("invalid FEEL decimal");
  significand.erase(0,first);
  long long scale=static_cast<long long>(out.fraction.size());
  while(significand.size()>1&&significand.back()=='0'){
   significand.pop_back();--scale;
  }
  if(significand.size()>34)throw std::invalid_argument("FEEL decimal needs Decimal128 rounding");
  const auto adjusted=static_cast<long long>(significand.size())-1-scale;
  if(adjusted>6144||adjusted< -6176)
   throw std::invalid_argument("FEEL decimal outside Decimal128 range");
 }
 return out;
}
inline int compare_abs(const Decimal& a,const Decimal& b){
 if(a.integer.size()!=b.integer.size())return a.integer.size()<b.integer.size()?-1:1;
 if(a.integer!=b.integer)return a.integer<b.integer?-1:1;
 const auto size=std::max(a.fraction.size(),b.fraction.size());
 for(std::size_t i=0;i<size;++i){
  const char x=i<a.fraction.size()?a.fraction[i]:'0';
  const char y=i<b.fraction.size()?b.fraction[i]:'0';
  if(x!=y)return x<y?-1:1;
 }
 return 0;
}
inline int compare(const Decimal& a,const Decimal& b){
 if(a.negative!=b.negative)return a.negative?-1:1;
 const auto magnitude=compare_abs(a,b);return a.negative?-magnitude:magnitude;
}
inline std::vector<Test> parse_positive_tests(const std::string& text);
inline Test parse_one(std::string text,bool allow_negation=true){
 text=trim(std::move(text));if(text.empty())throw std::invalid_argument("empty FEEL unary test");
 Test out;
 if(text=="-")return out;
 if(allow_negation&&text.rfind("not",0)==0){
  const auto expression=trim(text.substr(3));
  if(expression.size()<2||expression.front()!='('||expression.back()!=')')
   throw std::invalid_argument("invalid FEEL unary-test negation");
  out.kind=Test::Kind::negated;
  out.alternatives=parse_positive_tests(expression.substr(1,expression.size()-2));
  return out;
 }
 auto comparison=[&](const std::string& token,Test::Kind kind){
  if(text.rfind(token,0)!=0)return false;
  const auto endpoint=trim(text.substr(token.size()));
  if(endpoint.empty())throw std::invalid_argument("missing FEEL unary-test endpoint");
  out.kind=kind;out.first=parse(endpoint);return true;
 };
 if(comparison("<=",Test::Kind::less_equal)||comparison(">=",Test::Kind::greater_equal)||
    comparison("!=",Test::Kind::not_equal)||comparison("<",Test::Kind::less)||
    comparison(">",Test::Kind::greater)||comparison("=",Test::Kind::equal))return out;
 const char start=text.front(),end=text.back();
 const bool interval_start=start=='['||start=='('||start==']';
 const bool interval_end=end==']'||end==')'||end=='[';
 const auto split=text.find("..");
 if(interval_start&&interval_end&&split!=std::string::npos&&split>1&&split+2<text.size()-1&&
    text.find("..",split+2)==std::string::npos){
  out.kind=Test::Kind::interval;
  out.include_first=start=='[';out.include_second=end==']';
  out.first=parse(trim(text.substr(1,split-1)));
  out.second=parse(trim(text.substr(split+2,text.size()-split-3)));
  if(compare(out.first,out.second)>0)throw std::invalid_argument("reversed FEEL decimal interval");
  return out;
 }
 out.kind=Test::Kind::equal;out.first=parse(text);return out;
}
inline std::vector<Test> parse_positive_tests(const std::string& text){
 std::vector<Test> tests;std::size_t start=0;
 for(std::size_t i=0;i<=text.size();++i){
  if(i==text.size()||text[i]==','){
   if(tests.size()>=16)throw std::invalid_argument("too many FEEL unary-test alternatives");
   auto test=parse_one(text.substr(start,i-start),false);
   if(test.kind==Test::Kind::any)throw std::invalid_argument("wildcard is not a positive FEEL unary test");
   tests.push_back(std::move(test));start=i+1;
  }
 }
 return tests;
}
inline std::vector<Test> parse_tests(const std::string& text){
 if(text.size()>256)throw std::invalid_argument("FEEL unary test too large");
 std::vector<Test> tests;std::size_t start=0;
 while(start<text.size()){
  auto first=start;while(first<text.size()&&(text[first]==' '||text[first]=='\t'||text[first]=='\r'||text[first]=='\n'))++first;
  std::size_t end=text.find(',',start);
  if(text.compare(first,3,"not")==0){
   auto open=first+3;while(open<text.size()&&(text[open]==' '||text[open]=='\t'||text[open]=='\r'||text[open]=='\n'))++open;
   if(open<text.size()&&text[open]=='('){
    std::size_t depth=1,close=open+1;
    for(;close<text.size()&&depth;){
     // FEEL intervals may themselves start with '(' and end with any of ')',
     // ']' or '['. Skip that delimiter pair before balancing the outer not().
     if(text[close]=='('||text[close]=='['||text[close]==']'){
      const auto split=text.find("..",close+1);
      const auto comma=text.find(',',close+1);
      if(split!=std::string::npos&&(comma==std::string::npos||split<comma)){
       const auto interval_end=text.find_first_of(")][",split+2);
       if(interval_end!=std::string::npos&&(comma==std::string::npos||interval_end<comma)){
        close=interval_end+1;continue;
       }
      }
     }
     if(text[close]=='(')++depth;else if(text[close]==')')--depth;
     ++close;
    }
    if(depth)throw std::invalid_argument("unterminated FEEL unary-test negation");
    end=close;
    while(end<text.size()&&(text[end]==' '||text[end]=='\t'||text[end]=='\r'||text[end]=='\n'))++end;
    if(end<text.size()&&text[end]!=',')throw std::invalid_argument("invalid FEEL unary-test negation");
   }
  }
  if(end==std::string::npos)end=text.size();
  if(tests.size()>=16)throw std::invalid_argument("too many FEEL unary-test alternatives");
  tests.push_back(parse_one(text.substr(start,end-start)));
  if(end==text.size())break;
  start=end+1;
  if(start==text.size())throw std::invalid_argument("empty FEEL unary test");
 }
 if(tests.empty())throw std::invalid_argument("empty FEEL unary test");
 return tests;
}
inline bool matches(const Test& test,const Decimal& value){
  const auto first=compare(value,test.first);
  switch(test.kind){
   case Test::Kind::any:return true;
   case Test::Kind::equal:return first==0;
   case Test::Kind::not_equal:return first!=0;
   case Test::Kind::less:return first<0;
   case Test::Kind::less_equal:return first<=0;
   case Test::Kind::greater:return first>0;
   case Test::Kind::greater_equal:return first>=0;
   case Test::Kind::interval:{const auto second=compare(value,test.second);
    return (test.include_first?first>=0:first>0)&&(test.include_second?second<=0:second<0);}
   case Test::Kind::negated:
    return std::none_of(test.alternatives.begin(),test.alternatives.end(),
                        [&](const Test& alternative){return matches(alternative,value);});
  }
  return false;
}
inline bool matches(const std::string& unary_test,const std::string& value){
 const auto number=parse(value);const auto tests=parse_tests(unary_test);
 return std::any_of(tests.begin(),tests.end(),[&](const Test& test){return matches(test,number);});
}
inline std::optional<std::string> decide(const std::vector<Rule>& rules,
 const std::map<std::string,std::string>& facts,bool first=false){
 // Validate every declared decimal source before row evaluation. A wildcard
 // condition or an earlier failed predicate must not hide an invalid value.
 for(const auto& [name,value]:facts){(void)name;(void)parse(value);}
 std::optional<std::string> out;
 for(const auto& rule:rules){
  bool match=true;
  for(const auto& [name,test]:rule.when){
   const auto value=facts.find(name);
   if(value==facts.end()||!matches(test,value->second)){match=false;break;}
  }
  if(!match)continue;
  if(out)throw std::invalid_argument("non-unique FEEL decimal decision");
  out=rule.result;if(first)break;
 }
 return out;
}
} // namespace feel_decimal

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

