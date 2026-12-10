#pragma once
// Isolated managed SQL: deterministic patch replication and validation.
#include <cctype>
namespace native_sql {
using namespace native_query;
using namespace native_domain;
static constexpr const char* SCHEMAS="SqlSchema";
static std::string lower(std::string s){for(char& c:s)if(c>='A'&&c<='Z')c=char(c+32);return s;}
static std::string upper(std::string s){for(char& c:s)if(c>='a'&&c<='z')c=char(c-32);return s;}
static std::string ident(const std::string& s){name(J(s));return "\""+s+"\"";}
static bool plan_value_function(const std::string& function){
 static const std::set<std::string> names={
  "random","randomblob","date","time","datetime","julianday","strftime","unixepoch","timediff",
  "current_date","current_time","current_timestamp"
 };
 return names.count(function)!=0;
}
struct Sql {std::string text;std::vector<std::string> tokens;std::vector<std::size_t> planValueCalls;};
static Sql statement(const std::string& input){
 require(!input.empty()&&input.size()<=8192&&input.find('\0')==std::string::npos,"Invalid SQL statement");
 Sql result{input,{},{}};char quote=0;std::size_t quoteStart=0;std::string word;bool ended=false;
 auto recordCall=[&](const std::string& identifier,std::size_t next){
  if(!plan_value_function(lower(identifier)))return;
  while(next<input.size()&&std::isspace(static_cast<unsigned char>(input[next])))++next;
  if(next<input.size()&&input[next]=='(')result.planValueCalls.push_back(next);
 };
 auto flush=[&](std::size_t next){if(!word.empty()){recordCall(word,next);result.tokens.push_back(upper(word));word.clear();}};
 for(std::size_t i=0;i<input.size();++i){char c=input[i],n=i+1<input.size()?input[i+1]:0;
  if(quote){
   if(c==quote){
    if(n==quote&&quote!=']'){++i;continue;}
    if(quote!='\'')recordCall(input.substr(quoteStart,i-quoteStart),i+1);
    quote=0;
   }
   continue;
  }
  if(ended){require(std::isspace(static_cast<unsigned char>(c)),"Multiple SQL statements not supported");continue;}
  require(!(c=='-'&&n=='-')&&!(c=='/'&&n=='*'),"SQL comments not supported");
  if(c==';'){flush(i);ended=true;result.text=input.substr(0,i);continue;}
  if(c=='\''||c=='"'||c=='['||c==96){flush(i);quote=c=='['?']':c;quoteStart=i+1;continue;}
  if(letter(c)||(c>='0'&&c<='9')||c=='_')word+=c;else flush(i);
 }
 flush(input.size());require(!quote&&!result.tokens.empty(),"Invalid SQL syntax");
 const std::set<std::string> banned={"ATTACH","DETACH","PRAGMA","VACUUM","LOAD_EXTENSION","WRITEFILE","READFILE"};
 for(auto& t:result.tokens)require(!banned.count(t),"Unsupported SQL operation");
 return result;
}
static std::string create_name(const std::string& ddl,bool planning=false){
 auto s=statement(ddl);require(s.tokens.size()>=3&&s.tokens[0]=="CREATE"&&s.tokens[1]=="TABLE","Use CREATE TABLE with explicit primary key");
 std::size_t i=0;auto ws=[&]{while(i<s.text.size()&&std::isspace(static_cast<unsigned char>(s.text[i])))++i;};
 auto token=[&]{ws();auto start=i;while(i<s.text.size()&&(letter(s.text[i])||(s.text[i]>='0'&&s.text[i]<='9')||s.text[i]=='_'))++i;return s.text.substr(start,i-start);};
 require(upper(token())=="CREATE"&&upper(token())=="TABLE","Invalid CREATE TABLE syntax");auto table=lower(token());ws();require(i<s.text.size()&&s.text[i]=='(',"Expected table column list");validate_names(table,"_");require(table.rfind("sqlite_",0)!=0,"Reserved table name");
 const std::set<std::string> banned={"AUTOINCREMENT","REFERENCES","GENERATED","RANDOM","RANDOMBLOB","CURRENT_TIMESTAMP","CURRENT_DATE","CURRENT_TIME","DATETIME","DATE","TIME","JULIANDAY","STRFTIME","UNIXEPOCH","VIRTUAL","TRIGGER","SELECT"};
 for(auto& t:s.tokens)require(!banned.count(t),"Unsupported or nondeterministic DDL feature");
 // SQLite does not run the function authorizer for stored DEFAULT expressions.
 // Check new plans without changing how saved schemas are reopened or replayed.
 if(planning)for(auto call:s.planValueCalls)require(call<=i,"Unsupported or nondeterministic DDL feature");
 return table;
}
// Managed schema checks and reads use the existing function allowlist.
// Clock and random values are permitted only in the isolated DML step.
static int authorize(void* context,int action,const char*,const char* b,const char*,const char*){
 if(action==SQLITE_ATTACH||action==SQLITE_DETACH||action==SQLITE_CREATE_VTABLE||action==SQLITE_CREATE_TRIGGER||action==SQLITE_CREATE_TEMP_TRIGGER)return SQLITE_DENY;
 if(action==SQLITE_FUNCTION){
  static const std::set<std::string> allowed={"abs","coalesce","ifnull","nullif","length","lower","upper","trim","ltrim","rtrim","round","substr","substring","replace","typeof","hex","unhex","unicode","char","instr","like","glob","min","max","sum","total","avg","count","cast","quote","printf","format","iif","concat","concat_ws","json","json_valid","json_type","json_extract","json_array","json_object","json_group_array","json_group_object","json_array_length"};
  if(!b)return SQLITE_DENY;
  auto function=lower(b);
  if(!allowed.count(function)&&!(*static_cast<const bool*>(context)&&plan_value_function(function)))return SQLITE_DENY;
 }return SQLITE_OK;
}
struct Info {std::string table;std::vector<std::string> fields,pk;};
static Info info(Db& db,const std::string& table){
 Statement s(db.db,("PRAGMA table_xinfo("+ident(table)+")").c_str());Info out{table};std::map<int,std::string> pk;
 while(s.row()){require(s.number(6)==0,"Regular stored columns required");auto col=s.str(1);ident(col);out.fields.push_back(col);if(s.number(5)>0)pk[int(s.number(5))]=col;}
 require(!out.fields.empty()&&!pk.empty(),"Explicit primary key required");for(auto& x:pk)out.pk.push_back(x.second);return out;
}
static std::string b64(const unsigned char* p,std::size_t n){
 const char* abc="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";std::string out;
 for(std::size_t i=0;i<n;i+=3){unsigned v=(unsigned(p[i])<<16)|(i+1<n?unsigned(p[i+1])<<8:0)|(i+2<n?unsigned(p[i+2]):0);out+=abc[(v>>18)&63];out+=abc[(v>>12)&63];out+=i+1<n?abc[(v>>6)&63]:'=';out+=i+2<n?abc[v&63]:'=';}return out;
}
static std::vector<unsigned char> unb64(const std::string& s){
 const std::string abc="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
 require(s.size()%4==0,"Invalid BLOB base64");std::vector<unsigned char> out;
 for(std::size_t i=0;i<s.size();i+=4){
  auto a=abc.find(s[i]),b=abc.find(s[i+1]);require(a!=std::string::npos&&b!=std::string::npos,"Invalid BLOB base64");
  bool p=s[i+2]=='=',q=s[i+3]=='=';auto c=p?0:abc.find(s[i+2]),d=q?0:abc.find(s[i+3]);
  require(c!=std::string::npos&&d!=std::string::npos&&(!p||q)&&(!(p||q)||i+4==s.size()),"Invalid BLOB base64");
  unsigned v=(a<<18)|(b<<12)|(c<<6)|d;out.push_back(v>>16);if(!p)out.push_back(v>>8);if(!q)out.push_back(v);
 }require(b64(out.data(),out.size())==s,"Noncanonical BLOB base64");return out;
}
static J sqlvalue(sqlite3_stmt* s,int i){
 switch(sqlite3_column_type(s,i)){
  case SQLITE_NULL:return nullptr;
  case SQLITE_INTEGER:{I n=sqlite3_column_int64(s,i);require(n>=-SAFE&&n<=SAFE,"Unsafe SQLite integer");return n;}
  case SQLITE_FLOAT:{double n=sqlite3_column_double(s,i);require(std::isfinite(n),"Nonfinite SQLite value");return n;}
  case SQLITE_TEXT:{const auto* p=sqlite3_column_text(s,i);return std::string(reinterpret_cast<const char*>(p),sqlite3_column_bytes(s,i));}
  case SQLITE_BLOB:return {{"$blob",b64(static_cast<const unsigned char*>(sqlite3_column_blob(s,i)),sqlite3_column_bytes(s,i))}};
 }throw std::runtime_error("Unknown SQLite type");
}
static void bind(Statement& s,int i,const J& v){
 if(v.is_null())s.check(sqlite3_bind_null(s.s,i));
 else if(v.is_boolean())s.integer(i,v.get<bool>()?1:0);
 else if(v.is_number()){
  double n=num(v);if(std::floor(n)==n){require(n>=-SAFE&&n<=SAFE,"Unsafe SQLite integer");s.integer(i,static_cast<I>(n));}
  else s.check(sqlite3_bind_double(s.s,i,n));
 }else if(v.is_string())s.text(i,v.get<std::string>());
 else if(v.is_object()&&v.size()==1&&v.contains("$blob")&&v["$blob"].is_string()){
  auto bytes=unb64(v["$blob"].get<std::string>());
  if(bytes.empty())s.check(sqlite3_bind_zeroblob(s.s,i,0));else s.check(sqlite3_bind_blob(s.s,i,bytes.data(),bytes.size(),SQLITE_TRANSIENT));
 }else throw std::runtime_error("Unsupported SQL value");
}
static std::string rowkey(const Info& info,const J& row){
 J pk=J::array();for(const auto& k:info.pk){require(row.contains(k)&&!row[k].is_null(),"Temporal primary key cannot be NULL");auto v=row[k];if(v.is_number()){double n=num(v);if(std::floor(n)==n&&n>=-SAFE&&n<=SAFE)v=static_cast<I>(n);}pk.push_back(v);}
 auto out=pk.dump();require(out.size()<=100,"Temporal primary key exceeds limit");return out;
}
using RowMap=std::map<std::string,J>;
static RowMap rows(Db& db,const Info& info){
 Statement s(db.db,("SELECT * FROM "+ident(info.table)).c_str());RowMap out;
 while(s.row()){require(out.size()<10000,"Managed SQL row limit");J row=J::object();for(int i=0;i<int(info.fields.size());++i)row[info.fields[i]]=sqlvalue(s.s,i);require(out.emplace(rowkey(info,row),row).second,"Duplicate primary key");}return out;
}
static std::map<std::string,std::string> schemas(Db& db,I rev,I at){
 std::map<std::string,std::string> out;
 for(auto& r:facts(db,SCHEMAS,rev,at,double(at)+1)){
  auto ddl=r.value.at("ddl").get<std::string>();require(create_name(ddl)==r.entity&&out.emplace(r.entity,ddl).second,"Invalid stored schema");
 }return out;
}
static void insert_fact(Db& db,const Info& info,const J& row){
 require(row.is_object()&&row.size()==info.fields.size(),"Row does not match schema");
 std::string cols,marks;for(const auto& f:info.fields){require(row.contains(f),"Missing SQL column");if(!cols.empty()){cols+=",";marks+=",";}cols+=ident(f);marks+="?";}
 Statement s(db.db,("INSERT INTO "+ident(info.table)+"("+cols+") VALUES("+marks+")").c_str());
 for(int i=0;i<int(info.fields.size());++i)bind(s,i+1,row[info.fields[i]]);s.done();
}
struct Scratch {bool planningDml=false;Db db{":memory:"};std::vector<Info> infos;};
static std::unique_ptr<Scratch> materialize(Db& source,I revision,I at){
 auto out=std::make_unique<Scratch>();auto& db=out->db;db.exec("PRAGMA trusted_schema=OFF");
 sqlite3_db_config(db.db,SQLITE_DBCONFIG_DEFENSIVE,1,nullptr);
 require(sqlite3_set_authorizer(db.db,authorize,&out->planningDml)==SQLITE_OK,"Unable to authorize managed SQLite");
 db.exec("CREATE TABLE inventory(sku TEXT PRIMARY KEY,label TEXT NOT NULL,quantity INTEGER NOT NULL)");
 auto inventory=info(db,"inventory");for(auto& r:facts(source,"inventory",revision,at,double(at)+1))insert_fact(db,inventory,r.value);out->infos.push_back(std::move(inventory));
 for(const auto& p:schemas(source,revision,at)){
  db.exec(p.second.c_str());auto i=info(db,p.first);
  auto expected=facts(source,p.first,revision,at,double(at)+1);
  for(auto& row:expected)insert_fact(db,i,row.value);
  auto actual=rows(db,i);require(actual.size()==expected.size(),"SQL row count mismatch");
  for(auto& row:expected){auto it=actual.find(row.entity);require(it!=actual.end()&&key(it->second)==key(row.value),"Temporal SQL row identity or type mismatch");}
  out->infos.push_back(std::move(i));
 }return out;
}
static J execute(Db& db,const Sql& sql,const J& params,bool readOnly){
 require(params.is_array()&&params.size()<=256,"Invalid SQL parameters");
 Statement s(db.db,sql.text.c_str());
 require(!readOnly||sqlite3_stmt_readonly(s.s),"Read interface requires read-only SQL");
 require(sqlite3_bind_parameter_count(s.s)==int(params.size()),"SQL parameter count mismatch");
 for(int i=0;i<int(params.size());++i)bind(s,i+1,params[i]);
 J out=J::array();while(s.row()){
  require(out.size()<10000,"SQL row limit");J row=J::object();for(int i=0;i<sqlite3_column_count(s.s);++i){auto n=sqlite3_column_name(s.s,i);require(!row.contains(n),"Duplicate SQL result column");row[n]=sqlvalue(s.s,i);}out.push_back(row);
 }return out;
}
static J query(Db& db,I revision,I at,const std::string& text,const J& params){
 require(revision>=0&&revision<=latest(db),"Revision unavailable");auto sql=statement(text);require(sql.tokens[0]=="SELECT"||sql.tokens[0]=="WITH","Read SQL only");
 auto scratch=materialize(db,revision,at);scratch->db.exec("PRAGMA query_only=ON");return execute(scratch->db,sql,params,true);
}
static J plan(Db& db,I revision,I at,double to,I recorded,const std::string& text,const J& params){
 require(revision>=0&&revision<=latest(db)&&at<to,"Invalid SQL write context");
 auto sql=statement(text);auto scratch=materialize(db,revision,at);auto verb=sql.tokens[0];
 if(verb=="CREATE"){
  require(params.is_array()&&params.empty()&&to==INF,"Invalid schema creation options");auto table=create_name(text,true);
  scratch->db.exec(sql.text.c_str());info(scratch->db,table);
  return {{"op","sqlSchema"},{"ts",recorded},{"base",revision},{"schema",{{"name",table},{"ddl",sql.text}}}};
 }
 require(verb=="INSERT"||verb=="UPDATE"||verb=="DELETE"||verb=="REPLACE","Unsupported SQL write");
 std::vector<RowMap> before;for(auto& i:scratch->infos)before.push_back(rows(scratch->db,i));
 scratch->planningDml=true;
 execute(scratch->db,sql,params,false);
 scratch->planningDml=false;
 J changes=J::array();
 for(int i=0;i<int(scratch->infos.size());++i){
  auto& info=scratch->infos[i];auto after=rows(scratch->db,info);std::set<std::string> keys;
  for(auto& p:before[i])keys.insert(p.first);for(auto& p:after)keys.insert(p.first);
  for(auto& k:keys){auto a=before[i].find(k),b=after.find(k);if(a!=before[i].end()&&b!=after.end()&&key(a->second)==key(b->second))continue;
   require(info.table!="inventory","Use inventory API for legacy inventory mutations");J c={{"op",b==after.end()?"delete":"set"},{"table",info.table},{"key",k},{"from",at}};if(to!=INF)c["to"]=static_cast<I>(to);if(b!=after.end())c["value"]=b->second;changes.push_back(c);require(changes.size()<=8,"SQL patch exceeds 8 changes");
  }
 }
 if(changes.empty())return nullptr;return {{"op","sqlPatch"},{"ts",recorded},{"base",revision},{"changes",changes}};
}
struct Context {Host& host;bool secured;std::vector<I> points;};
static Context* activeSql=nullptr;
}
static bool sql_is_managed(Db& db,I revision,I at,const std::string& relation){
 return native_sql::schemas(db,revision,at).count(native_sql::lower(relation))!=0;
}
static int sql_managed(Host& c,const std::string& relation){
 auto lower=native_sql::lower(relation);
 if(!sql_is_managed(c.db,c.previous,c.at,relation))return 0;return relation==lower?1:2;
}
static i32 sql_generic_guard(Host& c){
 auto check=[&](const Change& ch){return sql_is_managed(c.db,c.revision,c.at,ch.relation);};
 bool managed=c.changes.empty()?check(c.change):std::any_of(c.changes.begin(),c.changes.end(),check);
 if(managed){c.outcome="rejected: use temporal SQL for managed relations";return 1;}return 0;
}
static Host parse_sql_command(Db& db,I request,const std::string& raw,bool replicated,const native_query::J& j){
 using namespace native_query;using namespace native_sql;
 require(j.at("base").is_number_integer()&&j["base"].get<double>()>=0&&j["base"].get<double>()<=SAFE,"Invalid SQL base");
 Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
 if(j.contains("lc")){require(j["lc"].is_number_integer()&&j["lc"].get<double>()>=0&&j["lc"].get<double>()<=SAFE,"Invalid logical clock");c.proposedLogical=j["lc"].get<I>();}
 if(j["op"]=="sqlSchema"){const auto& schema=j.at("schema");require(create_name(schema.at("ddl").get<std::string>())==schema.at("name"),"Invalid managed schema");}
 else {auto temp=j;temp["op"]="temporal";auto parsed=parse_temporal(db,request,temp.dump(),false);c.changes=std::move(parsed.changes);}
 c.body=j;c.operation=1;return c;
}
static i32 sql_execute(Host& c,bool secured){
 using namespace native_sql;native_sql::Context context{c,secured};if(activeSql)return -1;activeSql=&context;
 int rc;try{rc=state_sql(secured?c.previous:c.body["base"].get<I>(),c.previous);activeSql=nullptr;}catch(...){activeSql=nullptr;throw;}
 if(rc==0)return 0;if(rc<0)return -1;c.outcome=rc==2?"rejected: stale SQL snapshot":"rejected: temporal SQL schema or constraint violation";return 1;
}
extern "C" i32 host_sql_savepoint(i32 action){return guard([&]{if(action<0||action>2)return -1;h().db.exec(action==0?"SAVEPOINT temporal_sql":action==1?"RELEASE temporal_sql":"ROLLBACK TO temporal_sql");return 0;});}
extern "C" i32 host_sql_mutate(){
 using namespace native_sql;auto& context=*activeSql;auto& c=context.host;
 try{
  if(!context.secured&&c.body["op"]=="sqlSchema"){
   auto s=c.body["schema"];auto table=s["name"].get<std::string>();
   require(native_ontology::record(c.db,native_ontology_schema::generated,table,c.previous).is_null(),"Ontology relation already exists");
   Statement exists(c.db.db,"SELECT 1 FROM temporal_versions WHERE lower(relation)=? OR (relation='SqlSchema' AND entity_key=?) LIMIT 1");exists.text(1,table);exists.text(2,table);require(!exists.row(),"Relation already exists");
   c.change={SCHEMAS,table,J{{"ddl",s["ddl"]}}.dump(),-TIME,INF,true};return state_replace(c.revision,-TIME,INF,1);
  }
  auto schemasNow=schemas(c.db,c.revision,c.at);for(const auto& ch:c.changes)require(schemasNow.count(ch.relation),"Unmanaged SQL table");return state_batch();
 }catch(...){return 1;}
}
extern "C" i32 host_sql_boundaries(){
 using namespace native_sql;auto& x=*activeSql;
 try{
  Statement s(x.host.db.db,"SELECT valid_from AS t FROM temporal_versions WHERE tx_to IS NULL UNION SELECT valid_to AS t FROM temporal_versions WHERE tx_to IS NULL AND valid_to IS NOT NULL");
  x.points={x.host.at};std::set<I> seen{x.host.at};int n=0;while(s.row()){if(++n>512)return -1;I t=s.number(0);if(seen.insert(t).second)x.points.push_back(t);}return static_cast<i32>(x.points.size());
 }catch(...){return -1;}
}
extern "C" i32 host_sql_validate(i32 index){
 using namespace native_sql;auto& c=*activeSql;try{materialize(c.host.db,c.host.revision,c.points.at(index));return 0;}catch(...){return 1;}
}
