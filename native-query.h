#pragma once
// Shared C++ materialized algebra over a pinned SQLite revision. This file is
// included by native-runtime.cpp after the provider and validation definitions.
// Operator-only until a trusted authorization gateway is connected.
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <functional>
#include <cmath>
#include <numeric>
#include <tuple>
#include <variant>
#include "query-aggregate.h"
#include "typed-values.h"
#include "typed-zone-rules.h"
extern "C" {
 int qk_capacity(); int qk_abi();
 double* qk_lhs(); double* qk_rhs(); int* qk_kinds(); int* qk_index();
 int qk_truth_reset(); int qk_truth_push(int,int); int qk_truth_combine(int,int); int qk_truth_finish(int);
 int* qk_left_keys();int* qk_right_keys();double* qk_left_from();double* qk_left_to();double* qk_right_from();double* qk_right_to();
 int* qk_out_left();int* qk_out_right();double* qk_out_from();double* qk_out_to();
 int qk_join(int,int);int qk_coverage_join(int,int,int);int qk_coalesce(int);
 int* qk_sort_ranks();int* qk_sort_directions();int qk_sort(int,int);
 int* qk_group_fns();double* qk_group_values();int* qk_group_present();double* qk_group_results();int* qk_group_result_present();int qk_group(int,int,int);int qk_group_work();
 double* qk_acc_input();int* qk_acc_present();double* qk_acc_output();int* qk_acc_output_present();
 int qk_acc_reset(int);int qk_acc_add();int qk_acc_finish();
 int qk_traverse(int,int,int,double,double);int* qk_path_nodes();int* qk_path_length();
 double qk_estimate_pairs(int,int);
 double* qk_plan_counts();double* qk_plan_rates();int* qk_plan_x();int* qk_plan_y();int* qk_plan_order();int qk_plan(int,int);
}
namespace native_query {
using J=nlohmann::json;
static constexpr int CAP=10000;
struct Row {J values;double from,to;};
using Rows=std::vector<Row>;
using ScanFilter=std::function<J(const std::string&,const J&)>;
static void require(bool b,const char* s){if(!b)throw std::runtime_error(s);}
static void cap(const Rows& r){require(r.size()<=CAP,"Temporal query row limit exceeded");}
static void check(int rc){require(rc>=0,"C++ query kernel rejected input or exceeded resource limit");}
static std::string name(const J& j,bool field=false){
 require(j.is_string(),"Expected identifier");auto s=j.get<std::string>();require(!s.empty()&&s.size()<=256,"Invalid identifier");
 std::size_t p=0;do{
  auto e=s.find('.',p);if(e==std::string::npos)e=s.size();auto part=s.substr(p,e-p);
  require(!part.empty()&&part.size()<=48&&letter(part[0])&&part!="constructor"&&part!="prototype"&&part!="__proto__","Invalid identifier");
  for(char c:part)require(letter(c)||(c>='0'&&c<='9')||c=='_',"Invalid identifier");
  if(e==s.size())break;require(field,"Unexpected dotted identifier");p=e+1;
 }while(true);return s;
}
static const J& get(const Row& r,const std::string& k){auto it=r.values.find(k);require(it!=r.values.end(),"Unavailable query field");return *it;}
static double num(const J& v){
 require(!typed_values::scalar(v),"This operator does not support exact typed arithmetic");
 require(v.is_number(),"Expected number");double d=v.get<double>();require(std::isfinite(d),"Nonfinite number");return d;
}
static bool scalar(const J& v){return v.is_null()||v.is_boolean()||v.is_number()||v.is_string()||bool(typed_values::scalar(v));}
static J normalized(const J& v,int depth=0,bool semantic=false){
 require(depth<=32,"JSON depth exceeded");if(v.is_number()){double d=num(v);return d==0?J(0.0):J(d);}
 if(v.is_array()){J a=J::array();for(const auto& x:v)a.push_back(normalized(x,depth+1,semantic));return a;}
 if(v.is_object()){
  if(semantic)if(auto scalar=typed_values::scalar(v))return typed_values::equality_key(scalar);
  J a=J::object();for(auto it=v.begin();it!=v.end();++it)a[it.key()]=normalized(it.value(),depth+1,semantic);return a;
 }
 return v;
}
static std::string key(const J& v){return normalized(v).dump();}
static std::string semantic_key(const J& v){return normalized(v,0,true).dump();}
static std::u16string utf16(const std::string& s){
 std::u16string out;
 for(std::size_t i=0;i<s.size();){unsigned c=static_cast<unsigned char>(s[i++]);unsigned v=c;int n=0;
  if(c>=0xf0){v=c&7;n=3;}else if(c>=0xe0){v=c&15;n=2;}else if(c>=0xc0){v=c&31;n=1;}
  for(int j=0;j<n;++j){require(i<s.size(),"Invalid UTF8");v=(v<<6)|(static_cast<unsigned char>(s[i++])&63);}
  if(v>0xffff){v-=0x10000;out.push_back(char16_t(0xd800+(v>>10)));out.push_back(char16_t(0xdc00+(v&1023)));}else out.push_back(char16_t(v));
 }return out;
}
static int type(const J& j){return j.is_boolean()?0:j.is_number()?1:j.is_string()?2:j.is_null()?3:4+static_cast<int>(typed_values::scalar(j).kind);}
static int cmp(const J& a,const J& b){
 int t=type(a),u=type(b);if(t!=u)return t<u?-1:1;
 if(t==0){bool x=a.get<bool>(),y=b.get<bool>();return int(x)-int(y);}
 if(t==1){double x=num(a),y=num(b);return x==y?0:x<y?-1:1;}
 if(t==2){auto x=utf16(a.get<std::string>()),y=utf16(b.get<std::string>());return x==y?0:x<y?-1:1;}
 if(t>4)return typed_values::compare(typed_values::scalar(a),typed_values::scalar(b));
 require(t==3,"Scalar comparison required");return 0;
}
static int count(const J& j,int lo,int hi){require(j.is_number_integer(),"Expected integer");auto n=j.get<double>();require(n>=lo&&n<=hi,"Integer out of range");return static_cast<int>(n);}
static I instant(const J& j){require(j.is_number_integer(),"Expected UTC milliseconds");double n=j.get<double>();require(n>=-TIME&&n<=TIME,"Timestamp out of range");return static_cast<I>(n);}
static J parse(const std::string& text,std::size_t limit=65536){
 require(text.size()<=limit,"JSON input exceeds limit");
 // Reject duplicate keys rather than silently accepting ambiguous plans.
 std::vector<std::set<std::string>> stack;
 auto result=J::parse(text,[&](int depth,J::parse_event_t event,J& parsed){
  require(depth<=40,"JSON depth exceeded");
  if(event==J::parse_event_t::object_start)stack.emplace_back();
  if(event==J::parse_event_t::key){require(!stack.empty()&&stack.back().insert(parsed.get<std::string>()).second,"Duplicate JSON key");}
  if(event==J::parse_event_t::object_end)stack.pop_back();return true;
 });return result;
}
struct Dict {
 std::map<std::string,int> ids;std::vector<J> vals{J()};
 int id(const J& v,bool semantic=false){auto k=semantic?semantic_key(v):key(v);auto it=ids.find(k);if(it!=ids.end())return it->second;int n=static_cast<int>(vals.size());ids.emplace(std::move(k),n);vals.push_back(v);return n;}
};
static Rows coalesce(const Rows& rows){
 cap(rows);Dict d;for(int i=0;i<int(rows.size());++i){qk_left_keys()[i]=d.id(rows[i].values);qk_left_from()[i]=rows[i].from;qk_left_to()[i]=rows[i].to;}
 int n=qk_coalesce(rows.size());check(n);Rows out;for(int i=0;i<n;++i)out.push_back({rows[qk_out_left()[i]].values,qk_out_from()[i],qk_out_to()[i]});return out;
}
struct Context {I revision;double from,to;bool snapshot;};

// Apply subclass or subproperty rules only where both the assertion and
// every rule in the derivation are valid. Both inputs are ordinary plans
// and have already passed the caller's scan policy.
static Rows ontology_closure(const Rows& assertions,const Rows& hierarchy,bool relationships){
 Dict terms;
 auto term=[&](const Row& row,const std::string& field){
  const auto& value=get(row,field);
  require(value.is_string(),"Expected an ontology term");
  const auto& text=value.get_ref<const std::string&>();
  require(!text.empty()&&text.size()<=256,"Invalid ontology term length");
  return terms.id(value);
 };

 struct Edge {int parent;double from,to;};
 std::map<int,std::vector<Edge>> parents;
 for(const auto& row:hierarchy){
  auto child=term(row,"child");
  auto parent=term(row,"parent");
  parents[child].push_back({parent,row.from,row.to});
 }

 struct Fact {int source,predicate,target;double from,to;};
 std::vector<Fact> closure;
 std::set<std::tuple<int,int,int,double,double>> seen;
 auto accept=[&](Fact fact){
  if(seen.emplace(fact.source,fact.predicate,fact.target,fact.from,fact.to).second){
   require(closure.size()<CAP,"Ontology result limit exceeded");
   closure.push_back(fact);
  }
 };
 for(const auto& row:assertions){
  if(relationships)accept({term(row,"source"),term(row,"predicate"),term(row,"target"),row.from,row.to});
  else accept({term(row,"entity"),term(row,"type"),0,row.from,row.to});
 }

 int work=0;
 for(std::size_t next=0;next<closure.size();++next){
  const auto fact=closure[next];
  auto edges=parents.find(fact.predicate);
  if(edges==parents.end())continue;
  for(const auto& edge:edges->second){
   require(++work<=1000000,"Ontology inference work limit exceeded");
   auto from=std::max(fact.from,edge.from),to=std::min(fact.to,edge.to);
   if(from<to)accept({fact.source,edge.parent,fact.target,from,to});
  }
 }

 Rows result;
 result.reserve(closure.size());
 for(const auto& fact:closure){
  const auto& source=terms.vals[fact.source];
  const auto& predicate=terms.vals[fact.predicate];
  J values=relationships?J{{"source",source},{"predicate",predicate},{"target",terms.vals[fact.target]}}
                        :J{{"entity",source},{"type",predicate}};
  result.push_back({std::move(values),fact.from,fact.to});
 }
 return coalesce(result);
}

struct Measure {std::string as,field;int fn;};
static Measure aggregate_measure(const J& measure,std::string alias){
 static const std::array<std::string,5> functions={"count","sum","avg","min","max"};
 auto fn=std::find(functions.begin(),functions.end(),measure.at("fn").get<std::string>());
 require(fn!=functions.end(),"Invalid aggregate");
 auto field=fn==functions.begin()&&!measure.contains("field")?std::string{}:name(measure.at("field"),true);
 return {std::move(alias),std::move(field),static_cast<int>(fn-functions.begin())};
}
static std::vector<Measure> group_measures(const J& measures,std::set<std::string>& names){
 require(measures.is_array()&&!measures.empty()&&measures.size()<=16,"Invalid grouping");
 std::vector<Measure> result;
 for(const auto& m:measures){
  auto alias=name(m.at("as"),true);
  require(names.insert(alias).second,"Invalid aggregate");
  result.push_back(aggregate_measure(m,std::move(alias)));
 }
 return result;
}
static J aggregate_output(const raftdb_aggregate::Acc& accumulator,int fn){
 if(fn!=0&&accumulator.count==0)return nullptr;
 auto value=raftdb_aggregate::acc_value(accumulator,fn);
 require(std::isfinite(value),"Nonfinite aggregate");
 return value;
}
static void append_interval_aggregates(Rows& result,const J& group,const std::vector<Measure>& measures,int count){
 for(int i=0;i<count;++i){
  auto values=group;
  for(std::size_t m=0;m<measures.size();++m){
   auto offset=m*CAP+i;
   values[measures[m].as]=qk_group_result_present()[offset]?J(qk_group_results()[offset]):J();
  }
  result.push_back({std::move(values),qk_out_from()[i],qk_out_to()[i]});
  cap(result);
 }
}

class ColumnarGroups {
 static constexpr std::size_t batchSize=256,inputLimit=50000,keyBudget=4*1024*1024;
 struct Series {
  std::vector<double> values;
  std::vector<unsigned char> present;
 };
 struct Column {
  std::array<double,batchSize> values{};
  std::array<bool,batchSize> present{};
  std::vector<raftdb_aggregate::Acc> accumulators;
  std::vector<Series> series;
 };
 struct Group {
  J values;
  std::vector<std::pair<double,double>> intervals;
 };
 Context context;
 std::vector<std::string> fields;
 std::vector<Measure> measures;
 std::vector<Column> columns;
 std::map<std::string,std::size_t> groupIds;
 std::vector<Group> groups;
 std::array<std::size_t,batchSize> batchGroups{};
 std::size_t pending=0,consumed=0,keyBytes=0;

 std::size_t group_id(J values){
  auto keyText=semantic_key(values);
  auto existing=groupIds.find(keyText);
  if(existing!=groupIds.end())return existing->second;
  require(groups.size()<CAP&&keyText.size()<=keyBudget-keyBytes,"Columnar group budget exceeded");
  auto id=groups.size();
  keyBytes+=keyText.size();
  groupIds.emplace(std::move(keyText),id);
  groups.push_back({std::move(values),{}});
  for(auto& column:columns){
   if(context.snapshot)column.accumulators.emplace_back();
   else column.series.emplace_back();
  }
  return id;
 }
 void flush(){
  for(std::size_t m=0;m<columns.size();++m){
   auto& column=columns[m];
   for(std::size_t i=0;i<pending;++i){
    if(column.present[i]){
     raftdb_aggregate::acc_add(column.accumulators[batchGroups[i]],column.values[i],measures[m].fn);
    }
   }
  }
  pending=0;
 }
 Rows finish_intervals(){
  Rows result;
  int work=0;
  for(std::size_t id=0;id<groups.size();++id){
   const auto& group=groups[id];
   for(std::size_t i=0;i<group.intervals.size();++i){
    qk_left_from()[i]=group.intervals[i].first;
    qk_left_to()[i]=group.intervals[i].second;
   }
   for(std::size_t m=0;m<columns.size();++m){
    const auto& series=columns[m].series[id];
    qk_group_fns()[m]=measures[m].fn;
    std::copy(series.values.begin(),series.values.end(),qk_group_values()+m*CAP);
    std::copy(series.present.begin(),series.present.end(),qk_group_present()+m*CAP);
   }
   int n=qk_group(group.intervals.size(),columns.size(),1000000-work);
   check(n);
   work+=qk_group_work();
   append_interval_aggregates(result,group.values,measures,n);
  }
  return coalesce(result);
 }
public:
 ColumnarGroups(const J& by,const J& specification,Context queryContext):context(queryContext){
  require(by.is_array()&&by.size()<=16,"Invalid grouping");
  std::set<std::string> names;
  for(const auto& field:by){
   auto fieldName=name(field,true);
   require(names.insert(fieldName).second,"Duplicate group field");
   fields.push_back(std::move(fieldName));
  }
  measures=group_measures(specification,names);
  columns.resize(measures.size());
  if(fields.empty()&&context.snapshot)group_id(J::object());
 }
 void add(const Row& row){
  require(++consumed<=inputLimit,"Columnar group input budget exceeded");
  J groupValues=J::object();
  for(const auto& field:fields){
   const auto& value=get(row,field);
   require(scalar(value),"Columnar group field must be scalar");
   groupValues[field]=value;
  }
  auto id=group_id(std::move(groupValues));
  if(context.snapshot)batchGroups[pending]=id;
  else{
   auto& intervals=groups[id].intervals;
   require(intervals.size()<CAP,"Columnar interval group row limit exceeded");
   intervals.emplace_back(row.from,row.to);
  }
  for(std::size_t m=0;m<columns.size();++m){
   auto& column=columns[m];
   const auto& measure=measures[m];
   const auto* value=measure.field.empty()?nullptr:&get(row,measure.field);
   bool present=!value||!value->is_null();
   double numeric=present?(measure.fn==0?1:num(*value)):0;
   if(context.snapshot){
    column.present[pending]=present;
    column.values[pending]=numeric;
   }else{
    auto& series=column.series[id];
    series.present.push_back(present);
    series.values.push_back(numeric);
   }
  }
  if(context.snapshot&&++pending==batchSize)flush();
 }
 Rows finish(){
  if(!context.snapshot)return finish_intervals();
  flush();
  Rows result;
  result.reserve(groups.size());
  for(std::size_t id=0;id<groups.size();++id){
   auto values=std::move(groups[id].values);
   for(std::size_t m=0;m<columns.size();++m){
    values[measures[m].as]=aggregate_output(columns[m].accumulators[id],measures[m].fn);
   }
   result.push_back({std::move(values),context.from,context.to});
  }
  return result;
 }
};

class Engine {
 Db& db;Context context;ScanFilter filter;bool external=false;int nodes=0,scans=0,predicates=0;long long planning=0;
 std::size_t exactWork=0;
 std::map<std::string,Rows> cache;
 using Yield=std::function<bool(Row)>;
 bool scan_each(const J& p,const Yield& yield){
  auto table=name(p.at("table"));validate_read_names(table,"_");
  std::string alias=p.contains("alias")?name(p.at("alias")):"",entity;
  if(p.contains("key")){require(p["key"].is_string(),"Invalid entity key");entity=p["key"].get<std::string>();validate_read_names(table,entity);}
  std::string attr;J expected;
  if(p.contains("attribute")){attr=name(p.at("attribute").at("field"));expected=p.at("attribute").at("equals");require(scalar(expected),"Invalid attribute selector");}
  Statement s(db.db,context.snapshot?
   "SELECT value_json,valid_from,valid_to FROM temporal_versions WHERE relation=? AND (?='' OR entity_key=?) AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) ORDER BY entity_key,valid_from":
   "SELECT value_json,valid_from,valid_to FROM temporal_versions WHERE relation=? AND (?='' OR entity_key=?) AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND (? IS NULL OR valid_from<?) AND (valid_to IS NULL OR valid_to>?) ORDER BY entity_key,valid_from");
  s.text(1,table);s.text(2,entity);s.text(3,entity);s.integer(4,context.revision);s.integer(5,context.revision);
  if(context.snapshot){s.integer(6,static_cast<I>(context.from));s.integer(7,static_cast<I>(context.from));}
  else {s.end(6,context.to);s.end(7,context.to);s.integer(8,static_cast<I>(context.from));}
  while(s.row()){
   require(++scans<=50000,"Raw temporal scan budget exceeded");
   J values=J::parse(s.str(0));require(values.is_object(),"Invalid stored row");
   if(filter){values=filter(table,values);if(values.is_null())continue;require(values.is_object(),"Invalid authorized row");}
   if(!attr.empty()){auto it=values.find(attr);if(it==values.end()||!scalar(*it)||semantic_key(*it)!=semantic_key(expected))continue;}
   if(!alias.empty()){J a=J::object();for(auto it=values.begin();it!=values.end();++it)a[alias+"."+it.key()]=it.value();values=std::move(a);}
   double from=context.snapshot?context.from:std::max(context.from,double(s.number(1))),to=context.snapshot?context.to:std::min(context.to,s.null(2)?INF:double(s.number(2)));
   if(from<to&&!yield({std::move(values),from,to}))return false;
  }return true;
 }
 Rows scan(const J& p){auto cacheKey=key(p);auto cached=cache.find(cacheKey);if(cached!=cache.end())return cached->second;Rows out;scan_each(p,[&](Row r){out.push_back(std::move(r));cap(out);return true;});cache.emplace(cacheKey,out);return out;}
 void predicate(const J& p,const Rows& rows,int depth){
  require(p.is_object()&&depth<=32&&++predicates<=1024,"Invalid predicate");
  auto op=p.at("op").get<std::string>();
  if(op=="and"||op=="or"){
   const auto& args=p.at("args");require(args.is_array()&&!args.empty()&&args.size()<=32,"Invalid predicate operands");
   for(std::size_t i=0;i<args.size();++i){predicate(args[i],rows,depth+1);if(i)check(qk_truth_combine(rows.size(),op=="and"?0:1));}return;
  }
  if(op=="not"){predicate(p.at("arg"),rows,depth+1);check(qk_truth_combine(rows.size(),2));return;}
  std::vector<std::string> ops={"eq","ne","lt","le","gt","ge","isNull"};auto at=std::find(ops.begin(),ops.end(),op);require(at!=ops.end(),"Unknown predicate");
  int code=static_cast<int>(at-ops.begin());auto field=name(p.at("field"),true);std::string other;
  if(code!=6&&p.contains("other"))other=name(p.at("other"),true);
  for(int i=0;i<int(rows.size());++i){
   const auto& a=get(rows[i],field);qk_kinds()[i]=a.is_null()?2:0;qk_lhs()[i]=qk_rhs()[i]=0;
   if(code!=6){const auto& b=other.empty()?p.at("value"):get(rows[i],other);
    if(!a.is_null()&&!b.is_null()&&scalar(a)&&scalar(b)&&type(a)==type(b)){qk_kinds()[i]=1;qk_lhs()[i]=cmp(a,b);}
   }
  }check(qk_truth_push(rows.size(),code));
 }
 static J tuple(const Row& r,const J& on,const char* side){
  J vals=J::array();for(const auto& x:on){auto field=name(x.at(side),true);const auto& v=get(r,field);if(!scalar(v)||v.is_null())return nullptr;vals.push_back(v);}return vals;
 }
 static void joinKeys(const Rows& a,const Rows& b,const J& on,bool whole=false){
  if(!whole){require(on.is_array()&&!on.empty()&&on.size()<=16,"Invalid join keys");for(const auto& x:on){name(x.at("left"),true);name(x.at("right"),true);}}
  Dict d;
  auto write=[&](const Rows& rows,bool left){auto* ids=left?qk_left_keys():qk_right_keys();auto* f=left?qk_left_from():qk_right_from();auto* t=left?qk_left_to():qk_right_to();
   for(int i=0;i<int(rows.size());++i){J v=whole?rows[i].values:tuple(rows[i],on,left?"left":"right");ids[i]=v.is_null()?0:d.id(v,!whole);f[i]=rows[i].from;t[i]=rows[i].to;}
  };write(a,true);write(b,false);
 }
 static Rows join(Rows a,Rows b,J on,const std::string& op,const J& fields=J::array()){
  bool whole=op=="intersect"||op=="difference";
  if(op=="join"&&b.size()>a.size()){std::swap(a,b);for(auto& x:on)std::swap(x["left"],x["right"]);}
  joinKeys(a,b,on,whole);
  int mode=op=="leftJoin"?0:op=="semiJoin"?2:1;
  int n=(op=="join"||op=="intersect")?qk_join(a.size(),b.size()):qk_coverage_join(a.size(),b.size(),mode);check(n);
  std::set<std::string> names;
  if(op=="leftJoin"){require(fields.is_array()&&fields.size()<=64,"Invalid right fields");for(const auto& f:fields)require(names.insert(name(f,true)).second,"Duplicate right field");}
  Rows out;for(int i=0;i<n;++i){
   const auto& l=a[qk_out_left()[i]];int ri=qk_out_right()[i];J values=l.values;
   if(op=="join"){for(auto it=b.at(ri).values.begin();it!=b.at(ri).values.end();++it){require(!values.contains(it.key()),"Use distinct scan aliases");values[it.key()]=it.value();}}
   if(op=="leftJoin")for(const auto& f:names){require(!values.contains(f),"Use distinct scan aliases");values[f]=ri<0?J():get(b[ri],f);}
   out.push_back({std::move(values),qk_out_from()[i],qk_out_to()[i]});
  }
  return whole?coalesce(out):out;
 }
 static std::vector<int> sort_order(const Rows& rows,const J& by){
  require(by.is_array()&&!by.empty()&&by.size()<=16,"Invalid sort keys");
  for(int j=0;j<int(by.size());++j){
   auto f=name(by[j].at("field"),true),direction=by[j].value("direction","asc"),nulls=by[j].value("nulls","last");
   require((direction=="asc"||direction=="desc")&&(nulls=="first"||nulls=="last"),"Invalid sort key");
   std::vector<int> order(rows.size());std::iota(order.begin(),order.end(),0);
   for(const auto& r:rows)require(scalar(get(r,f)),"Sort key must be scalar");
   auto compare=[&](int a,int b){const auto& x=get(rows[a],f);const auto& y=get(rows[b],f);
    if(x.is_null()||y.is_null()){if(x.is_null()&&y.is_null())return 0;return (x.is_null()?-1:1)*(nulls=="first"?1:-1);}int c=cmp(x,y);return direction=="desc"?-c:c;
   };std::stable_sort(order.begin(),order.end(),[&](int a,int b){return compare(a,b)<0;});
   int rank=0;for(int i=0;i<int(order.size());++i){if(i&&compare(order[i-1],order[i]))++rank;qk_sort_ranks()[j*CAP+order[i]]=rank;}qk_sort_directions()[j]=1;
  }int n=qk_sort(rows.size(),by.size());check(n);return {qk_index(),qk_index()+n};
 }
 static Rows sort(const Rows& rows,const J& by){
  Rows result;
  for(auto index:sort_order(rows,by))result.push_back(rows[index]);
  return result;
 }
 struct WindowFrame {
  enum class Unit {rows,groups,range};
  Unit unit=Unit::rows;
  double start=-INF,end=0;

  bool running()const{return unit==Unit::rows&&start==-INF&&end==0;}
  bool numeric_range()const{
   return unit==Unit::range&&((std::isfinite(start)&&start!=0)||(std::isfinite(end)&&end!=0));
  }
  static WindowFrame parse(const J& plan){
   WindowFrame frame;
   if(!plan.contains("frame"))return frame;
   const auto& spec=plan.at("frame");
   require(spec.is_object()&&spec.size()==3,"Invalid window frame");
   const auto unit=spec.at("unit").get<std::string>();
   require(unit=="rows"||unit=="groups"||unit=="range","Invalid window frame unit");
   frame.unit=unit=="rows"?Unit::rows:unit=="groups"?Unit::groups:Unit::range;
   auto bound=[&](const J& value,bool start)->double{
    if(value=="unboundedPreceding"&&start)return -INF;
    if(value=="unboundedFollowing"&&!start)return INF;
    return frame.unit==Unit::range?num(value):count(value,-CAP,CAP);
   };
   frame.start=bound(spec.at("start"),true);
   frame.end=bound(spec.at("end"),false);
   require(frame.start<=frame.end,"Reversed window frame");
   return frame;
  }
 };
 static std::vector<std::pair<int,int>> window_bounds(
  const WindowFrame& frame,const Rows& rows,const std::vector<int>& partition,
  const std::vector<int>& peers,const J& orderBy){
  const int size=static_cast<int>(partition.size()),groups=static_cast<int>(peers.size())-1;
  std::vector<double> numbers;
  int numericStart=0,numericEnd=0;
  if(frame.numeric_range()){
   const auto field=name(orderBy[0].at("field"),true);
   const bool descending=orderBy[0].value("direction","asc")=="desc";
   numbers.reserve(size);
   for(int i=0;i<size;++i){
    const auto& value=get(rows[partition[i]],field);
    if(value.is_null())continue;
    if(numbers.empty())numericStart=i;
    const auto number=num(value);
    numbers.push_back(descending?-number:number);
   }
   numericEnd=numericStart+static_cast<int>(numbers.size());
  }
  std::vector<std::pair<int,int>> bounds;
  bounds.reserve(size);
  for(int group=0;group<groups;++group)for(int row=peers[group];row<peers[group+1];++row){
   auto index=[&](double offset,bool end){
    if(offset==-INF)return 0;
    if(offset==INF)return size;
    if(frame.unit==WindowFrame::Unit::rows)return std::clamp(row+static_cast<int>(offset)+end,0,size);
    if(frame.unit==WindowFrame::Unit::groups){
     const auto peer=group+static_cast<int>(offset);
     if(peer<0)return 0;
     if(peer>=groups)return size;
     return peers[peer+end];
    }
    if(offset==0||row<numericStart||row>=numericEnd)return peers[group+end];
    const auto threshold=numbers[row-numericStart]+offset;
    const auto match=end?std::upper_bound(numbers.begin(),numbers.end(),threshold):
                         std::lower_bound(numbers.begin(),numbers.end(),threshold);
    return numericStart+static_cast<int>(match-numbers.begin());
   };
   bounds.emplace_back(index(frame.start,false),index(frame.end,true));
  }
  return bounds;
 }
 static raftdb_aggregate::Acc merge_window(raftdb_aggregate::Acc left,const raftdb_aggregate::Acc& right){
  if(!right.count)return left;
  if(!left.count)return right;
  return {left.sum+right.sum,std::min(left.min,right.min),std::max(left.max,right.max),left.count+right.count};
 }
 static void window_aggregate(Rows& rows,const std::vector<int>& partition,const Measure& measure,
                             const std::vector<std::pair<int,int>>& bounds){
  using raftdb_aggregate::Acc;
  auto add=[&](Acc& accumulator,const Row& row){
   if(measure.field.empty())raftdb_aggregate::acc_add(accumulator,1,measure.fn);
   else{
    const auto& value=get(row,measure.field);
    if(!value.is_null())raftdb_aggregate::acc_add(accumulator,measure.fn==0?1:num(value),measure.fn);
   }
  };
  if(bounds.empty()){
   // Preserve the original left-to-right arithmetic for running aggregates.
   Acc accumulator;
   for(int index:partition){
    add(accumulator,rows[index]);
    rows[index].values[measure.as]=aggregate_output(accumulator,measure.fn);
   }
   return;
  }
  // Aggregate disjoint ordered blocks so wide or overlapping frames don't
  // rescan inputs or subtract large prefixes from small frame totals.
  int base=1;
  while(base<static_cast<int>(partition.size()))base*=2;
  std::vector<Acc> tree(2*base);
  for(int i=0;i<static_cast<int>(partition.size());++i)add(tree[base+i],rows[partition[i]]);
  for(int i=base-1;i>0;--i)tree[i]=merge_window(tree[2*i],tree[2*i+1]);
  for(int i=0;i<static_cast<int>(partition.size());++i){
   auto [first,last]=bounds[i];
   Acc left,right;
   for(first+=base,last+=base;first<last;first/=2,last/=2){
    if(first%2)left=merge_window(left,tree[first++]);
    if(last%2)right=merge_window(tree[--last],right);
   }
   rows[partition[i]].values[measure.as]=aggregate_output(merge_window(left,right),measure.fn);
  }
 }
 static Rows window(Rows rows,const J& plan){
  const auto& partitionBy=plan.at("partitionBy");
  const auto& orderBy=plan.at("orderBy");
  const auto& measures=plan.at("measures");
  require(partitionBy.is_array()&&partitionBy.size()<=16&&measures.is_array()&&
          !measures.empty()&&measures.size()<=16,"Invalid window specification");
  const auto frame=WindowFrame::parse(plan);
  require(!frame.numeric_range()||orderBy.size()==1,"Range offsets require one numeric order key");

  std::set<std::string> partitionNames,outputNames;
  std::vector<std::string> partitionFields,orderFields;
  for(const auto& field:partitionBy){
   auto fieldName=name(field,true);
   require(partitionNames.insert(fieldName).second,"Duplicate window partition field");
   partitionFields.push_back(std::move(fieldName));
  }
  const auto order=sort_order(rows,orderBy);
  for(const auto& rule:orderBy)orderFields.push_back(name(rule.at("field"),true));

  enum class Kind {rowNumber,rank,denseRank,aggregate};
  struct WindowMeasure {Kind kind;Measure measure;};
  std::vector<WindowMeasure> operations;
  for(const auto& measure:measures){
   auto alias=name(measure.at("as"),true);
   require(outputNames.insert(alias).second,"Duplicate window output");
   auto fn=measure.at("fn").get<std::string>();
   if(fn=="row_number"||fn=="rank"||fn=="dense_rank"){
    require(!measure.contains("field"),"Ranking function does not take a field");
    auto kind=fn=="row_number"?Kind::rowNumber:fn=="rank"?Kind::rank:Kind::denseRank;
    operations.push_back({kind,{std::move(alias),{},0}});
   }else{
    operations.push_back({Kind::aggregate,aggregate_measure(measure,std::move(alias))});
   }
  }
  for(const auto& operation:operations)
   require(!outputNames.count(operation.measure.field),"Window measures require input fields");
  std::map<std::string,std::vector<int>> partitions;
  std::size_t partitionBytes=0;
  for(int index:order){
   const auto& row=rows[index];
   for(const auto& alias:outputNames)
    require(!row.values.contains(alias),"Window output overlaps an input field");
   J partitionTuple=J::array();
   for(const auto& field:partitionFields){
    const auto& value=get(row,field);
    require(scalar(value),"Window partition field must be scalar");
    partitionTuple.push_back(value);
   }
   auto [it,inserted]=partitions.try_emplace(semantic_key(partitionTuple));
   if(inserted){
    partitionBytes+=it->first.size();
    require(partitionBytes<=4*1024*1024,"Window partition key budget exceeded");
   }
   it->second.push_back(index);
  }
  for(const auto& entry:partitions){
   const auto& partition=entry.second;
   const int size=static_cast<int>(partition.size());
   std::vector<int> peers{0};
   for(int i=1;i<size;++i){
    if(std::any_of(orderFields.begin(),orderFields.end(),[&](const auto& field){
     return cmp(get(rows[partition[i]],field),get(rows[partition[i-1]],field))!=0;
    }))peers.push_back(i);
   }
   peers.push_back(size);
   const auto bounds=frame.running()?std::vector<std::pair<int,int>>{}:window_bounds(frame,rows,partition,peers,orderBy);
   for(const auto& [kind,measure]:operations){
    if(kind==Kind::aggregate){
     window_aggregate(rows,partition,measure,bounds);
     continue;
    }
    for(int group=0;group+1<static_cast<int>(peers.size());++group)
     for(int row=peers[group];row<peers[group+1];++row)
      rows[partition[row]].values[measure.as]=kind==Kind::rowNumber?row+1:kind==Kind::rank?peers[group]+1:group+1;
   }
  }
  return rows;
 }
 Rows group(const Rows& rows,const J& by,const J& measures){
  require(by.is_array()&&by.size()<=16,"Invalid grouping");
  std::set<std::string> names;std::vector<std::string> fields;for(const auto& x:by){auto f=name(x,true);names.insert(f);fields.push_back(f);}
  auto ms=group_measures(measures,names);
  struct Group{J values;Rows rows;};std::vector<Group> groups;std::map<std::string,int> idx;
  for(const auto& r:rows){J v=J::object();for(const auto& f:fields)v[f]=get(r,f);auto k=semantic_key(v);auto it=idx.find(k);if(it==idx.end()){int n=groups.size();idx[k]=n;groups.push_back({v,{}});it=idx.find(k);}groups[it->second].rows.push_back(r);}
  if(groups.empty()&&fields.empty()&&context.snapshot)groups.push_back({J::object(),{}});
  Rows out;int work=0;
  auto value=[&](const Row& r,const Measure& m){return m.field.empty()?J(1):get(r,m.field);};
  for(auto& g:groups){
   for(int m=0;m<int(ms.size());++m)qk_group_fns()[m]=ms[m].fn;
   if(context.snapshot){
    check(qk_acc_reset(ms.size()));for(const auto& r:g.rows){
     for(int m=0;m<int(ms.size());++m){auto v=value(r,ms[m]);qk_acc_present()[m]=!v.is_null();qk_acc_input()[m]=v.is_null()?0:ms[m].fn==0?1:num(v);}check(qk_acc_add());
    }check(qk_acc_finish());J values=g.values;for(int m=0;m<int(ms.size());++m)values[ms[m].as]=qk_acc_output_present()[m]?J(qk_acc_output()[m]):J();out.push_back({values,context.from,context.to});
   }else{
    for(int i=0;i<int(g.rows.size());++i){const auto& r=g.rows[i];qk_left_from()[i]=r.from;qk_left_to()[i]=r.to;
     for(int m=0;m<int(ms.size());++m){auto v=value(r,ms[m]);int x=m*CAP+i;qk_group_present()[x]=!v.is_null();qk_group_values()[x]=v.is_null()?0:ms[m].fn==0?1:num(v);}
    }int n=qk_group(g.rows.size(),ms.size(),1000000-work);check(n);work+=qk_group_work();
    append_interval_aggregates(out,g.values,ms,n);
   }cap(out);
  }return coalesce(out);
 }
 Rows traverse(const Rows& rows,const J& p){
  auto from=name(p.at("fromField"),true),to=name(p.at("toField"),true);auto start=p.at("start");require(start.is_number()||start.is_string(),"Invalid graph root");
  int depth=p.contains("maxDepth")?count(p["maxDepth"],1,8):4;Dict d;int root=d.id(start);
  for(int i=0;i<int(rows.size());++i){const auto& a=get(rows[i],from);const auto& b=get(rows[i],to);require((a.is_string()||a.is_number())&&(b.is_string()||b.is_number()),"Invalid graph endpoint");qk_left_keys()[i]=d.id(a);qk_right_keys()[i]=d.id(b);qk_left_from()[i]=rows[i].from;qk_left_to()[i]=rows[i].to;}
  int n=qk_traverse(rows.size(),root,depth,context.from,context.to);check(n);Rows out;
  for(int i=0;i<n;++i){int len=qk_path_length()[i];J path=J::array();for(int j=0;j<len;++j)path.push_back(d.vals.at(qk_path_nodes()[i*9+j]));out.push_back({J{{"start",start},{"end",path.back()},{"depth",len-1},{"path",path}},qk_out_from()[i],qk_out_to()[i]});}
  return coalesce(out);
 }
 Rows graph(const J& p,int depth){
  const auto& inputs=p.at("inputs");const auto& edges=p.at("edges");
  require(inputs.is_array()&&inputs.size()>=2&&inputs.size()<=8&&edges.is_array()&&!edges.empty()&&edges.size()<=32,"Invalid join graph");
  std::vector<Rows> parts;std::vector<std::string> aliases;std::set<std::string> unique;
  for(const auto& x:inputs){require(x.at("op")=="scan","Join graph requires scans");auto alias=name(x.at("alias"));require(unique.insert(alias).second,"Duplicate alias");aliases.push_back(alias);parts.push_back(eval(x,depth+1));}
  auto owner=[&](const J& f){auto s=name(f,true);auto pos=s.find('.');require(pos!=std::string::npos&&s.find('.',pos+1)==std::string::npos&&unique.count(s.substr(0,pos)),"Unknown graph field");return s.substr(0,pos);};
  for(const auto& e:edges){auto a=owner(e.at("left")),b=owner(e.at("right"));require(a!=b,"Invalid join edge");for(int i=0;i<int(parts.size());++i)for(const auto& r:parts[i]){if(aliases[i]==a)get(r,name(e["left"],true));if(aliases[i]==b)get(r,name(e["right"],true));}}
  auto onFor=[&](const std::set<std::string>& used,const std::string& next){J on=J::array();for(const auto& e:edges){auto a=owner(e["left"]),b=owner(e["right"]);if(used.count(a)&&b==next)on.push_back(e);else if(used.count(b)&&a==next)on.push_back({{"left",e["right"]},{"right",e["left"]}});}return on;};
  auto estimate=[&](const Rows& a,const Rows& b,const J& on){planning+=a.size()+b.size();require(planning<=1000000,"Join planning work limit");joinKeys(a,b,on);double pairs=qk_estimate_pairs(a.size(),b.size());require(pairs>=0,"Join estimation failed");return pairs;};
  std::set<std::string> used;Rows result;int bi=-1,bj=-1;J best;double cost=0,priorPairs=0;
  for(int i=0;i<int(parts.size());++i)for(int j=i+1;j<int(parts.size());++j){auto on=onFor({aliases[i]},aliases[j]);if(on.empty())continue;double pairs=estimate(parts[i],parts[j],on),c=parts[i].size()+parts[j].size()+pairs;if(bi<0||c<cost||(c==cost&&pairs<priorPairs)){bi=i;bj=j;best=on;cost=c;priorPairs=pairs;}}
  require(bi>=0,"Disconnected join graph");result=join(parts[bi],parts[bj],best,"join");used.insert(aliases[bi]);used.insert(aliases[bj]);
  while(used.size()<parts.size()){bj=-1;for(int j=0;j<int(parts.size());++j){if(used.count(aliases[j]))continue;auto on=onFor(used,aliases[j]);if(on.empty())continue;double pairs=estimate(result,parts[j],on),c=result.size()+parts[j].size()+pairs;if(bj<0||c<cost||(c==cost&&pairs<priorPairs)){bj=j;best=on;cost=c;priorPairs=pairs;}}require(bj>=0,"Disconnected join graph");result=join(std::move(result),parts[bj],best,"join");used.insert(aliases[bj]);}return result;
 }
 struct Operand {
  std::string field;
  J value;
  const J& read(const Row& row) const { return field.empty()?value:get(row,field); }
 };
 struct Calculation { typed_values::Arithmetic op; Operand left,right; };
 struct ZoneConversion {
  Operand date,time,zone;
  typed_values::ZoneRules rules;
  typed_values::Fold fold;
 };
 struct ProjectionField {
  std::string alias,field;
  std::variant<std::monostate,Calculation,ZoneConversion> expression;
 };
 static Operand projection_operand(const J& input){
  require(input.is_object()&&input.size()==1,"Invalid typed projection operand");
  if(input.contains("field"))return {name(input.at("field"),true),{}};
  const auto& literal=input.at("value");
  require(literal.is_null()||bool(typed_values::scalar(literal)),"Expected an exact typed literal");
  return {{},literal};
 }
 static std::vector<ProjectionField> projection(const J& f){
  require(f.is_array()&&!f.empty()&&f.size()<=64,"Invalid projection");
  std::vector<ProjectionField> fields;
  std::set<std::string> aliases;
  for(const auto& x:f){
   auto alias=x.is_string()?name(x,true):name(x.at("as"),true);
   require(aliases.insert(alias).second,"Duplicate projection alias");
   if(x.is_string()||x.contains("field")){
    fields.push_back({std::move(alias),name(x.is_string()?x:x.at("field"),true),{}});
    continue;
   }
   const auto& calculation=x.at("compute");
   require(calculation.is_object(),"Invalid typed projection expression");
   const auto op=calculation.at("op").get<std::string>();
   if(op=="resolveZone"){
    const auto rules=calculation.find("rules");
    require(rules!=calculation.end(),"Named time zone requires pinned rules");
    require(calculation.size()==5+calculation.contains("fold"),"Invalid time-zone projection expression");
    const auto fold=calculation.value("fold","reject");
    require(fold=="reject"||fold=="earlier"||fold=="later","Invalid time-zone fold policy");
    using typed_values::Fold;
    fields.push_back({std::move(alias),{},ZoneConversion{
     projection_operand(calculation.at("date")),projection_operand(calculation.at("time")),
     projection_operand(calculation.at("zone")),typed_values::ZoneRules(*rules),
     fold=="earlier"?Fold::earlier:fold=="later"?Fold::later:Fold::reject}});
    continue;
   }
   require(calculation.size()==3,"Invalid exact arithmetic expression");
   using typed_values::Arithmetic;
   require(op=="add"||op=="subtract"||op=="multiply","Unsupported exact arithmetic operation");
   const auto kind=op=="add"?Arithmetic::add:op=="subtract"?Arithmetic::subtract:Arithmetic::multiply;
   fields.push_back({std::move(alias),{},Calculation{kind,
     projection_operand(calculation.at("left")),projection_operand(calculation.at("right"))}});
  }
  return fields;
 }
 void charge_exact_work(std::size_t amount){
  exactWork+=amount;
  require(exactWork<=4000000,"Typed projection work limit exceeded");
 }
 Row projected(Row row,const std::vector<ProjectionField>& fields){
  J values=J::object();
  for(const auto& field:fields){
   if(const auto* calculation=std::get_if<Calculation>(&field.expression)){
    const auto& left=calculation->left.read(row);
    const auto& right=calculation->right.read(row);
    if(left.is_null()||right.is_null()){values[field.alias]=nullptr;continue;}
    const auto a=typed_values::scalar(left),b=typed_values::scalar(right);
    charge_exact_work(calculation->op==typed_values::Arithmetic::multiply?a.text.size()*b.text.size():
                      a.text.size()+b.text.size()+typed_values::max_scale);
    values[field.alias]=typed_values::calculate(calculation->op,a,b);
   }else if(const auto* conversion=std::get_if<ZoneConversion>(&field.expression)){
    const auto& date=conversion->date.read(row);
    const auto& time=conversion->time.read(row);
    const auto& zone=conversion->zone.read(row);
    if(date.is_null()||time.is_null()||zone.is_null()){values[field.alias]=nullptr;continue;}
    charge_exact_work(conversion->rules.work());
    values[field.alias]=conversion->rules.resolve(typed_values::scalar(date),typed_values::scalar(time),
                                                typed_values::scalar(zone),conversion->fold);
   }else values[field.alias]=get(row,field.field);
  }
  row.values=std::move(values);
  return row;
 }
 bool streamable(const J& p,int depth)const{
  if(depth>32||!p.is_object())return false;auto op=p.value("op","");
  if(op=="scan")return true;
  if(external&&(op=="sort"||op=="group"||op=="join"||op=="joinGraph"))return true;
  if(op=="filter"||op=="project"||op=="limit")return p.contains("input")&&streamable(p["input"],depth+1);
  if(op=="join")return p.contains("left")&&streamable(p["left"],depth+1);
  return false;
 }
 // External mode is explicitly trusted-operator-only. Temporary SQLite
 // databases have bounded cache/page budgets, are deleted on normal close,
 // and contain plaintext. No secure gateway can enable this path.
 struct Scratch {
  Db db{""};I seq=0;std::size_t bytes=0;
  Scratch(){db.exec("PRAGMA journal_mode=OFF;PRAGMA synchronous=OFF;PRAGMA temp_store=FILE;PRAGMA cache_size=-512;PRAGMA max_page_count=8192;CREATE TABLE rows(seq INTEGER PRIMARY KEY,k TEXT NOT NULL,v TEXT NOT NULL,f REAL NOT NULL,t REAL)");}
  void add(const std::string& k,const Row& row){
   auto v=row.values.dump();bytes+=v.size()+k.size()+64;require(++seq<=50000&&bytes<=24*1024*1024,"External scratch budget exceeded");
   Statement s(db.db,"INSERT INTO rows VALUES(?,?,?,?,?)");s.integer(1,seq);s.text(2,k);s.text(3,v);s.check(sqlite3_bind_double(s.s,4,row.from));if(row.to==INF)s.check(sqlite3_bind_null(s.s,5));else s.check(sqlite3_bind_double(s.s,5,row.to));s.done();
  }
  static Row read(Statement& s,int offset=0){return {J::parse(s.str(offset)),sqlite3_column_double(s.s,offset+1),s.null(offset+2)?INF:sqlite3_column_double(s.s,offset+2)};}
 };
 bool input_each(const J& p,int depth,const Yield& yield){
  if(streamable(p,depth))return stream(p,depth,yield);
  auto rows=eval(p,depth);for(auto& r:rows)if(!yield(std::move(r)))return false;return true;
 }
 struct SortRule {std::string field;bool desc,first;};
 struct SortCollation {
  std::vector<SortRule> rules;bool error=false;
  static int compare(void* ptr,int an,const void* a,int bn,const void* b)noexcept{
   auto& c=*static_cast<SortCollation*>(ptr);
   try{
    auto x=J::parse(static_cast<const char*>(a),static_cast<const char*>(a)+an),y=J::parse(static_cast<const char*>(b),static_cast<const char*>(b)+bn);
    for(size_t i=0;i<c.rules.size();++i){auto& u=x[i];auto& v=y[i];auto& rule=c.rules[i];int n=0;
     if(u.is_null()||v.is_null()){if(u.is_null()!=v.is_null())n=(u.is_null()?-1:1)*(rule.first?1:-1);}
     else {n=cmp(u,v);if(rule.desc)n=-n;}if(n)return n;
    }return 0;
   }catch(...){c.error=true;return 0;}
  }
 };
 bool spill_sort(const J& p,int depth,const Yield& yield){
  SortCollation c;Scratch scratch;const auto& by=p.at("by");require(by.is_array()&&!by.empty()&&by.size()<=16,"Invalid sort keys");
  for(auto& x:by){auto f=name(x.at("field"),true),d=x.value("direction","asc"),n=x.value("nulls","last");require((d=="asc"||d=="desc")&&(n=="first"||n=="last"),"Invalid sort key");c.rules.push_back({f,d=="desc",n=="first"});}
  require(sqlite3_create_collation_v2(scratch.db.db,"temporal_sort",SQLITE_UTF8,&c,&SortCollation::compare,nullptr)==SQLITE_OK,"Scratch collation failed");
  scratch.db.exec("BEGIN");input_each(p.at("input"),depth+1,[&](Row r){J keys=J::array();for(auto& rule:c.rules){auto v=get(r,rule.field);require(scalar(v),"Sort key must be scalar");keys.push_back(v);}scratch.add(keys.dump(),r);return true;});
  scratch.db.exec("COMMIT;CREATE INDEX order_rows ON rows(k COLLATE temporal_sort,seq)");
  require(!c.error,"Scratch comparison failed");
  Statement s(scratch.db.db,"SELECT v,f,t FROM rows ORDER BY k COLLATE temporal_sort,seq");
  while(s.row()){require(!c.error,"Scratch comparison failed");if(!yield(Scratch::read(s)))return false;}return true;
 }
 bool spill_join(const J& p,int depth,const Yield& yield){
  const auto& on=p.at("on");require(on.is_array()&&!on.empty()&&on.size()<=16,"Invalid join keys");for(const auto& k:on){name(k.at("left"),true);name(k.at("right"),true);}
  Scratch scratch;scratch.db.exec("BEGIN");input_each(p.at("right"),depth+1,[&](Row r){auto k=tuple(r,on,"right");if(!k.is_null())scratch.add(semantic_key(k),r);return true;});scratch.db.exec("COMMIT;CREATE INDEX lookup_rows ON rows(k,seq)");
  int work=0;
  return input_each(p.at("left"),depth+1,[&](Row l){
   auto k=tuple(l,on,"left");if(k.is_null())return true;Statement s(scratch.db.db,"SELECT v,f,t FROM rows WHERE k=? ORDER BY seq");s.text(1,semantic_key(k));
   while(s.row()){require(++work<=1000000,"Join work limit exceeded");auto r=Scratch::read(s);double from=std::max(l.from,r.from),to=std::min(l.to,r.to);if(from>=to)continue;
    auto values=l.values;for(auto v=r.values.begin();v!=r.values.end();++v){require(!values.contains(v.key()),"Use distinct scan aliases");values[v.key()]=v.value();}
    if(!yield({std::move(values),from,to}))return false;
   }return true;
  });
 }
 bool spill_group(const J& p,int depth,const Yield& yield){
  const auto& by=p.at("by");require(by.is_array()&&by.size()<=16,"Invalid grouping");
  std::set<std::string> names;std::vector<std::string> fields;for(const auto& x:by){auto f=name(x,true);require(names.insert(f).second,"Duplicate group field");fields.push_back(f);}
  auto ms=group_measures(p.at("measures"),names);
  Scratch scratch;scratch.db.exec("BEGIN");input_each(p.at("input"),depth+1,[&](Row r){
   J v=J::object();for(auto& f:fields)v[f]=get(r,f);
   for(auto& m:ms)if(!m.field.empty()){const auto& a=get(r,m.field);if(m.fn!=0&&!a.is_null())num(a);}
   scratch.add(semantic_key(v),r);return true;
  });scratch.db.exec("COMMIT;CREATE INDEX group_rows ON rows(k,seq)");
  auto snapshot_group=[&](const std::string& k){
   J values=J::parse(k);for(int m=0;m<int(ms.size());++m)qk_group_fns()[m]=ms[m].fn;check(qk_acc_reset(ms.size()));
   Statement s(scratch.db.db,"SELECT v,f,t FROM rows WHERE k=? ORDER BY seq");s.text(1,k);
   while(s.row()){auto row=Scratch::read(s);for(int m=0;m<int(ms.size());++m){auto v=ms[m].field.empty()?J(1):get(row,ms[m].field);qk_acc_present()[m]=!v.is_null();qk_acc_input()[m]=v.is_null()?0:ms[m].fn==0?1:num(v);}check(qk_acc_add());}
   check(qk_acc_finish());for(int m=0;m<int(ms.size());++m)values[ms[m].as]=qk_acc_output_present()[m]?J(qk_acc_output()[m]):J();return yield({std::move(values),context.from,context.to});
  };
  if(!scratch.seq&&fields.empty()&&context.snapshot)return snapshot_group("{}");
  if(context.snapshot){
   Statement groups(scratch.db.db,"SELECT DISTINCT k FROM rows ORDER BY k");while(groups.row())if(!snapshot_group(groups.str(0)))return false;return true;
  }
  // Disk-backed boundary stream, with ends before starts at each instant.
  // Active rows retain original sequence to preserve floating sum order.
  scratch.db.exec("CREATE TABLE events(k TEXT NOT NULL,inf INTEGER NOT NULL,at REAL NOT NULL,kind INTEGER NOT NULL,seq INTEGER NOT NULL);"
   "INSERT INTO events SELECT k,0,f,1,seq FROM rows;"
   "INSERT INTO events SELECT k,t IS NULL,COALESCE(t,0),0,seq FROM rows;"
   "CREATE INDEX event_order ON events(k,inf,at,kind,seq)");
  Statement events(scratch.db.db,"SELECT k,inf,at,kind,seq FROM events ORDER BY k,inf,at,kind,seq");
  std::map<I,Row> active;std::string groupKey;bool seen=false,hasPending=false;double at=0;Row pending{};int work=0;
  auto flush=[&](){if(!hasPending)return true;hasPending=false;return yield(std::move(pending));};
  auto segment=[&](double to){
   if(active.empty()||!(at<to))return true;
   work+=int(active.size())*int(ms.size());require(work<=1000000,"External group work limit exceeded");
   for(int m=0;m<int(ms.size());++m)qk_group_fns()[m]=ms[m].fn;check(qk_acc_reset(ms.size()));
   for(auto& p:active){for(int m=0;m<int(ms.size());++m){auto v=ms[m].field.empty()?J(1):get(p.second,ms[m].field);qk_acc_present()[m]=!v.is_null();qk_acc_input()[m]=v.is_null()?0:ms[m].fn==0?1:num(v);}check(qk_acc_add());}
   check(qk_acc_finish());J values=J::parse(groupKey);for(int m=0;m<int(ms.size());++m)values[ms[m].as]=qk_acc_output_present()[m]?J(qk_acc_output()[m]):J();
   if(hasPending&&pending.to==at&&key(pending.values)==key(values)){pending.to=to;return true;}
   if(!flush())return false;pending={std::move(values),at,to};hasPending=true;return true;
  };
  while(events.row()){
   auto k=events.str(0);double next=events.number(1)?INF:sqlite3_column_double(events.s,2);
   if(!seen||k!=groupKey){require(active.empty(),"Unbalanced group events");if(!flush())return false;seen=true;groupKey=k;at=next;}
   else if(at!=next){if(!segment(next))return false;at=next;}
   I seq=events.number(4);if(events.number(3)==0){require(active.erase(seq)==1,"Unbalanced group end");}
   else{
    require(active.size()<4096,"External group overlap limit exceeded");
    Statement row(scratch.db.db,"SELECT v,f,t FROM rows WHERE seq=?");row.integer(1,seq);require(row.row(),"Missing group row");require(active.emplace(seq,Scratch::read(row)).second,"Duplicate group start");
   }
  }
  require(active.empty(),"Unbalanced group events");return flush();
 }
 bool spill_graph(const J& p,int depth,const Yield& yield){
  const auto& inputs=p.at("inputs");const auto& edges=p.at("edges");
  require(inputs.is_array()&&inputs.size()>=2&&inputs.size()<=8&&edges.is_array()&&!edges.empty()&&edges.size()<=32,"Invalid join graph");
  std::map<std::string,int> aliases;std::vector<std::string> ordered;std::vector<Rows> samples(inputs.size());std::vector<int> counts(inputs.size(),0);
  for(int i=0;i<int(inputs.size());++i){const auto& x=inputs[i];require(x.at("op")=="scan","Join graph requires scans");auto alias=name(x.at("alias"));require(aliases.emplace(alias,i).second,"Duplicate alias");ordered.push_back(alias);}
  auto owner=[&](const J& f){auto s=name(f,true);auto pos=s.find('.');require(pos!=std::string::npos&&s.find('.',pos+1)==std::string::npos&&aliases.count(s.substr(0,pos)),"Unknown graph field");return aliases.at(s.substr(0,pos));};
  struct Edge{int x,y;std::string l,r;};std::vector<Edge> graph;std::vector<std::set<std::string>> fields(inputs.size());
  for(const auto& e:edges){int x=owner(e.at("left")),y=owner(e.at("right"));require(x!=y,"Invalid join edge");auto l=name(e["left"],true),r=name(e["right"],true);graph.push_back({x,y,l,r});fields[x].insert(l);fields[y].insert(r);}
  for(int i=0;i<int(inputs.size());++i)input_each(inputs[i],depth+1,[&](Row row){for(auto& f:fields[i])get(row,f);require(++counts[i]<=50000,"Graph input limit");if(samples[i].size()<64)samples[i].push_back(std::move(row));return true;});
  for(int i=0;i<int(inputs.size());++i)qk_plan_counts()[i]=counts[i];
  for(int j=0;j<int(graph.size());++j){auto& e=graph[j];int matches=0;for(auto& a:samples[e.x])for(auto& b:samples[e.y]){
   const auto& x=get(a,e.l);const auto& y=get(b,e.r);if(!x.is_null()&&!y.is_null()&&scalar(x)&&scalar(y)&&type(x)==type(y)&&cmp(x,y)==0)++matches;
  }double pairs=double(samples[e.x].size())*samples[e.y].size();qk_plan_x()[j]=e.x;qk_plan_y()[j]=e.y;qk_plan_rates()[j]=pairs?std::max(matches/pairs,1.0/std::max(1.0,double(counts[e.x])*counts[e.y])):0;}
  int n=qk_plan(inputs.size(),graph.size());check(n);std::vector<int> order(qk_plan_order(),qk_plan_order()+n);
  std::set<int> used{order[0]};J plan=inputs[order[0]];
  for(int i=1;i<n;++i){int next=order[i];J on=J::array();for(auto& e:graph){if(used.count(e.x)&&e.y==next)on.push_back({{"left",e.l},{"right",e.r}});else if(used.count(e.y)&&e.x==next)on.push_back({{"left",e.r},{"right",e.l}});}require(!on.empty(),"Disconnected join graph");plan={{"op","join"},{"left",std::move(plan)},{"right",inputs[next]},{"on",on}};used.insert(next);}
  return input_each(plan,depth+1,yield);
 }
 // Pull only as many rows as the consumer needs. Keep predicate and join
 // state outside the shared kernel buffers across callbacks.
 bool stream(const J& p,int depth,const Yield& yield){
  require(p.is_object()&&depth<=32&&++nodes<=128,"Invalid or oversized query plan");auto op=p.at("op").get<std::string>();
  if(op=="scan")return scan_each(p,yield);
  if(external&&op=="sort")return spill_sort(p,depth,yield);
  if(external&&op=="group")return spill_group(p,depth,yield);
  if(external&&op=="join")return spill_join(p,depth,yield);
  if(external&&op=="joinGraph")return spill_graph(p,depth,yield);
  if(op=="filter"){
   return stream(p.at("input"),depth+1,[&](Row r){Rows one{r};predicates=0;check(qk_truth_reset());predicate(p.at("where"),one,0);int n=qk_truth_finish(1);check(n);return n==0||yield(std::move(r));});
  }
  if(op=="project"){auto fields=projection(p.at("fields"));return stream(p.at("input"),depth+1,[&](Row r){return yield(projected(std::move(r),fields));});}
  if(op=="limit"){
   int n=count(p.at("count"),0,CAP);if(!n)return true;bool accepted=true;
   stream(p.at("input"),depth+1,[&](Row r){accepted=yield(std::move(r));return accepted&&--n>0;});return accepted;
  }
  if(op=="join"){
   const auto& on=p.at("on");require(on.is_array()&&!on.empty()&&on.size()<=16,"Invalid join keys");for(const auto& k:on){name(k.at("left"),true);name(k.at("right"),true);}
   auto right=eval(p.at("right"),depth+1);std::map<std::string,std::vector<size_t>> index;int work=0;
   for(size_t i=0;i<right.size();++i){auto k=tuple(right[i],on,"right");if(!k.is_null())index[semantic_key(k)].push_back(i);}
   return stream(p.at("left"),depth+1,[&](Row l){
    auto k=tuple(l,on,"left");if(k.is_null())return true;auto it=index.find(semantic_key(k));if(it==index.end())return true;
    for(auto i:it->second){require(++work<=1000000,"Join work limit exceeded");auto& r=right[i];double from=std::max(l.from,r.from),to=std::min(l.to,r.to);if(from>=to)continue;
     auto values=l.values;for(auto v=r.values.begin();v!=r.values.end();++v){require(!values.contains(v.key()),"Use distinct scan aliases");values[v.key()]=v.value();}
     if(!yield({std::move(values),from,to}))return false;
    }return true;
   });
  }
  throw std::runtime_error("Unsupported streaming operator");
 }
 Rows eval(const J& p,int depth){
  require(p.is_object()&&depth<=32&&++nodes<=128,"Invalid or oversized query plan");auto op=p.at("op").get<std::string>();
  if(op=="scan")return scan(p);if(op=="joinGraph"&&!external)return graph(p,depth);
  if(op=="columnarGroup"){
   ColumnarGroups groups(p.at("by"),p.at("measures"),context);
   input_each(p.at("input"),depth+1,[&](Row row){groups.add(row);return true;});
   return groups.finish();
  }
  if(op=="window"){
   require(context.snapshot,"Window functions require a snapshot query");
   return window(eval(p.at("input"),depth+1),p);
  }
  if(op=="ontologyClosure"){
   const auto& kind=p.at("kind");
   require(p.size()==4&&(kind=="type"||kind=="relationship"),"Invalid ontology query");
   auto assertions=eval(p.at("input"),depth+1);
   auto hierarchy=eval(p.at("hierarchy"),depth+1);
   return ontology_closure(assertions,hierarchy,kind=="relationship");
  }
  if(external&&(op=="sort"||op=="group"||op=="join"||op=="joinGraph")){Rows out;auto yield=[&](Row r){out.push_back(std::move(r));cap(out);return true;};if(op=="sort")spill_sort(p,depth,yield);else if(op=="group")spill_group(p,depth,yield);else if(op=="join")spill_join(p,depth,yield);else spill_graph(p,depth,yield);return out;}
  if(op=="join"||op=="leftJoin"||op=="antiJoin"||op=="semiJoin"||op=="intersect"||op=="difference"||op=="union"){
   auto a=eval(p.at("left"),depth+1),b=eval(p.at("right"),depth+1);
   if(op=="union"){a.insert(a.end(),b.begin(),b.end());return coalesce(a);}
   return join(std::move(a),std::move(b),p.value("on",J::array()),op,p.value("rightFields",J::array()));
  }
  if(op=="limit"){int n=count(p.at("count"),0,CAP);if(!n)return {};if(streamable(p.at("input"),depth+1)){Rows out;stream(p.at("input"),depth+1,[&](Row r){out.push_back(std::move(r));return out.size()<std::size_t(n);});return out;}auto r=eval(p.at("input"),depth+1);if(r.size()>std::size_t(n))r.resize(n);return r;}
  auto r=eval(p.at("input"),depth+1);
  if(op=="filter"){predicates=0;check(qk_truth_reset());predicate(p.at("where"),r,0);int n=qk_truth_finish(r.size());check(n);Rows out;for(int i=0;i<n;++i)out.push_back(r[qk_index()[i]]);return out;}
  if(op=="project"){auto fields=projection(p.at("fields"));for(auto& x:r)x=projected(std::move(x),fields);return r;}
  if(op=="sort")return sort(r,p.at("by"));if(op=="coalesce")return coalesce(r);if(op=="group")return group(r,p.at("by"),p.at("measures"));if(op=="traverse")return traverse(r,p);
  throw std::runtime_error("Unsupported native query operator");
 }
public:
 Engine(Db& d,Context c,ScanFilter f={},bool e=false):db(d),context(c),filter(std::move(f)),external(e){require(!external||!filter,"External scratch is trusted operator only");require(qk_abi()==6&&qk_capacity()==CAP,"Native kernel ABI mismatch");require(c.revision>=0&&c.revision<=db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")&&c.from<c.to,"Invalid query context");}
 J run(const J& p){auto rows=eval(p,0);J out=J::array();for(const auto& r:rows)out.push_back({{"values",r.values},{"validFrom",r.from},{"validTo",r.to==INF?J():J(r.to)}});return {{"mode",context.snapshot?"snapshot":"interval"},{"revision",context.revision},{"rows",out}};}
};
static J query(Db& db,I revision,double from,double to,bool snapshot,const std::string& plan,ScanFilter filter={},bool external=false){
 Engine e(db,{revision,from,to,snapshot},std::move(filter),external);return e.run(parse(plan));
}
}
