#include <sqlite3.h>
#include <cassert>
#include <cstdio>
#include <vector>
#include <string>
#include <limits>
#include "state-machine.cpp"
struct Row{sqlite3_int64 id,tx;double from,to;std::string json;};
static sqlite3* db=nullptr;static std::vector<Row> rows;
static double from=0,to=0,tx=0;static const char* json=nullptr;
static double inf=std::numeric_limits<double>::infinity();
static void exec(const char* sql){assert(sqlite3_exec(db,sql,nullptr,nullptr,nullptr)==SQLITE_OK);}
static sqlite3_stmt* prep(const char* sql){sqlite3_stmt* s=nullptr;assert(sqlite3_prepare_v2(db,sql,-1,&s,nullptr)==SQLITE_OK);return s;}
static void bind_end(sqlite3_stmt* s,int at,double end){if(end==inf)assert(sqlite3_bind_null(s,at)==SQLITE_OK);else assert(sqlite3_bind_double(s,at,end)==SQLITE_OK);}
static int done(sqlite3_stmt* s){int r=sqlite3_step(s);sqlite3_finalize(s);return r==SQLITE_DONE?0:-1;}
extern "C" i32 host_scan(){
 rows.clear();auto* s=prep("SELECT id,vf,vt,j,tf FROM v WHERE tt IS NULL AND (vt IS NULL OR vt>?) AND (? IS NULL OR vf<?) ORDER BY vf");
 sqlite3_bind_double(s,1,from);bind_end(s,2,to);bind_end(s,3,to);
 int rc;while((rc=sqlite3_step(s))==SQLITE_ROW)rows.push_back({sqlite3_column_int64(s,0),sqlite3_column_int64(s,4),sqlite3_column_double(s,1),sqlite3_column_type(s,2)==SQLITE_NULL?inf:sqlite3_column_double(s,2),reinterpret_cast<const char*>(sqlite3_column_text(s,3))});
 sqlite3_finalize(s);return rc==SQLITE_DONE?static_cast<i32>(rows.size()):-1;
}
extern "C" double host_row_from(i32 i){return rows.at(i).from;}
extern "C" double host_row_to(i32 i){return rows.at(i).to;}
extern "C" double host_row_tx(i32 i){return double(rows.at(i).tx);}
extern "C" i32 host_close_version(i32 i,i32 discard){
 auto* s=prep(discard?"DELETE FROM v WHERE id=?":"UPDATE v SET tt=? WHERE id=?");
 if(!discard)sqlite3_bind_double(s,1,tx);sqlite3_bind_int64(s,discard?1:2,rows.at(i).id);return done(s);
}
static i32 insert(double a,double b,const char* j){
 auto* s=prep("INSERT INTO v(vf,vt,tf,tt,j) VALUES(?,?,?,NULL,?)");sqlite3_bind_double(s,1,a);bind_end(s,2,b);sqlite3_bind_double(s,3,tx);sqlite3_bind_text(s,4,j,-1,SQLITE_TRANSIENT);return done(s);
}
extern "C" i32 host_insert_fragment(i32 i,double a,double b){return insert(a,b,rows.at(i).json.c_str());}
extern "C" i32 host_insert_replacement(){return insert(from,to,json);}
static void apply(double revision,double a,double b,const char* value){
 tx=revision;from=a;to=b;json=value;assert(state_replace(tx,from,to,value?1:0)==0);
}
static std::string read(double revision,double at){
 auto* s=prep("SELECT j FROM v WHERE tf<=? AND (tt IS NULL OR tt>?) AND vf<=? AND (vt IS NULL OR vt>?)");
 sqlite3_bind_double(s,1,revision);sqlite3_bind_double(s,2,revision);sqlite3_bind_double(s,3,at);sqlite3_bind_double(s,4,at);
 std::string value;if(sqlite3_step(s)==SQLITE_ROW){value=reinterpret_cast<const char*>(sqlite3_column_text(s,0));assert(sqlite3_step(s)==SQLITE_DONE);}sqlite3_finalize(s);return value;
}
static int outcome=0,prior=0,replay=0,integrityFail=0,receipts=0,clientReceipts=0;
static double quantities[2]={-1,-1};
extern "C" i32 host_tx_begin(){exec("BEGIN");return 0;}
extern "C" i32 host_tx_finish(i32 commit){exec(commit?"COMMIT":"ROLLBACK");return 0;}
extern "C" i32 host_tx_prior(){return prior;}
extern "C" i32 host_tx_record(){exec("INSERT INTO journal VALUES(1)");return 0;}
extern "C" i32 host_tx_replay(){return replay;}
extern "C" i32 host_tx_savepoint(i32 action){exec(action==0?"SAVEPOINT integrity_guard":action==1?"RELEASE integrity_guard":"ROLLBACK TO integrity_guard");return 0;}
extern "C" i32 host_tx_execute(i32){exec("INSERT INTO effects VALUES(1)");return outcome;}
extern "C" i32 host_tx_integrity(){return integrityFail;}
extern "C" i32 host_tx_receipt(i32 client){++receipts;if(client)++clientReceipts;exec("INSERT INTO receipts VALUES(1)");return 0;}
extern "C" i32 host_tx_reject_integrity(){outcome=1;return 0;}
extern "C" double host_tx_inventory_get(i32 i){return quantities[i];}
extern "C" i32 host_tx_inventory_write(i32 i,i32 action,double q){if(action==0)quantities[i]=q;else if(action==1)quantities[i]=-1;else quantities[i]+=q;return 0;}
extern "C" i32 host_tx_inventory_history(i32){return 0;}
extern "C" i32 host_tx_inventory_reject(i32){outcome=1;return 1;}
static int count(const char* table){std::string q="SELECT COUNT(*) FROM ";q+=table;auto* s=prep(q.c_str());assert(sqlite3_step(s)==SQLITE_ROW);int n=sqlite3_column_int(s,0);sqlite3_finalize(s);return n;}
static int secMode=0,secAllowed=1,secApplied=0,batchApplied=0;
extern "C" i32 host_sec_bootstrapped(){return secMode;}
extern "C" i32 host_sec_identity(){return 1;}
extern "C" i32 host_sec_admin(){return secAllowed;}
extern "C" i32 host_sec_metadata(i32){++secApplied;return 0;}
extern "C" i32 host_sec_count(){return 2;}
extern "C" i32 host_sec_managed(i32 i){return secMode==2?i:0;}
extern "C" i32 host_sec_before(i32){return 1;}
extern "C" i32 host_sec_before_allowed(i32){return secAllowed;}
extern "C" i32 host_sec_kind(i32){return 1;}
extern "C" i32 host_sec_after_allowed(i32){return secAllowed;}
extern "C" i32 host_sec_apply(i32){++secApplied;return 0;}
extern "C" i32 host_sec_reject(i32){return 1;}
extern "C" i32 host_batch_count(){return 2;}
extern "C" i32 host_batch_apply(i32){++batchApplied;return 0;}
static i32 decode(const std::string& text){for(size_t i=0;i<text.size();++i)state_command_buffer()[i]=text[i];return state_decode(static_cast<i32>(text.size()));}
static int cascadeRemaining=2,cascadeDeleted=0,sqlFail=0,sqlChecks=0;
extern "C" i32 host_cascade_rules(){return 1;}
extern "C" i32 host_cascade_prepare(i32){return 1;}
extern "C" i32 host_cascade_child(i32){return cascadeRemaining?1:0;}
extern "C" i32 host_cascade_delete(i32){--cascadeRemaining;++cascadeDeleted;return 0;}
extern "C" i32 host_sql_savepoint(i32 action){exec(action==0?"SAVEPOINT temporal_sql":action==1?"RELEASE temporal_sql":"ROLLBACK TO temporal_sql");return 0;}
extern "C" i32 host_sql_mutate(){exec("INSERT INTO effects VALUES(2)");return 0;}
extern "C" i32 host_sql_boundaries(){return 3;}
extern "C" i32 host_sql_validate(i32 i){++sqlChecks;return sqlFail&&i==1?1:0;}
static i32 body(const std::string& text,double qty=0){i32 op=decode(text);return state_validate_body(static_cast<i32>(text.size()),op,qty);}
int main(){
 assert(state_abi()==4&&sqlite3_open(":memory:",&db)==SQLITE_OK);
 exec("CREATE TABLE v(id INTEGER PRIMARY KEY,vf INTEGER NOT NULL,vt INTEGER,tf INTEGER NOT NULL,tt INTEGER,j TEXT NOT NULL,CHECK(vt IS NULL OR vf<vt),CHECK(tt IS NULL OR tf<tt))");
 exec("BEGIN");apply(1,0,inf,"old");exec("COMMIT");
 exec("BEGIN");apply(2,100,200,"new");exec("COMMIT");
 assert(read(1,150)=="old"&&read(2,50)=="old"&&read(2,150)=="new"&&read(2,250)=="old");
 exec("BEGIN");apply(3,120,180,nullptr);apply(3,130,140,"same");exec("COMMIT");
 assert(read(2,150)=="new"&&read(3,125).empty()&&read(3,135)=="same"&&read(3,190)=="new");
 exec("BEGIN");apply(4,0,inf,nullptr);exec("ROLLBACK");assert(read(3,135)=="same");
 exec("CREATE TABLE journal(x);CREATE TABLE effects(x);CREATE TABLE receipts(x)");
 assert(state_apply(2,0)==0&&count("journal")==1&&count("effects")==1&&count("receipts")==1);
 prior=1;assert(state_apply(2,0)==0&&count("journal")==1&&count("receipts")==1);prior=0;
 replay=1;assert(state_apply(0,0)==0&&count("journal")==2&&count("effects")==1&&count("receipts")==2);replay=0;
 integrityFail=1;assert(state_apply(2,0)==0&&outcome==1&&count("journal")==3&&count("effects")==1&&count("receipts")==3);integrityFail=0;outcome=0;
 assert(state_apply(3,10)==0&&quantities[0]==10);quantities[1]=5;assert(state_apply(6,4)==0&&quantities[0]==6&&quantities[1]==9);
 assert(state_apply(6,99)==0&&outcome==1&&quantities[0]==6&&quantities[1]==9);
 assert(decode("{\"op\":\"secWrite\",\"changes\":[{\"op\":\"set\",\"v\":{\"op\":\"delete\"}}]}")==5);
 assert(decode("{\"nested\":{\"op\":\"delete\"},\"\\u006fp\":\"tr\\u0061nsfer\"}")==12);
 assert(decode("{\"op\":\"temporal\",\"x\":[1e-2,true,false,null]}")==8);
 assert(decode("{\"op\":\"put\",\"x\":01}")==-1&&decode("{\"op\":\"unknown\"}")==-1);
 assert(state_security(0)==0&&secApplied==1);secMode=1;assert(state_security(0)==1&&secApplied==1);
 secMode=2;assert(state_security(5)==1&&secApplied==1);secMode=0;secAllowed=0;assert(state_security(5)==1&&secApplied==1);secAllowed=1;
 assert(state_security(5)==0&&secApplied==2);assert(state_batch()==0&&batchApplied==2);
 assert(body("{\"op\":\"put\",\"sku\":\"ABC\",\"label\":\"X\",\"qty\":2}",2)==0);
 assert(body("{\"op\":\"transfer\",\"sku\":\"ABC\",\"to\":\"ABC\",\"qty\":2}",2)==-1);
 assert(body("{\"op\":\"temporal\",\"changes\":[{\"op\":\"set\",\"table\":\"r\",\"key\":\"a\",\"value\":{}}]}")==0);
 assert(body("{\"op\":\"temporal\",\"changes\":[{\"op\":\"set\",\"table\":\"r\",\"key\":\"a\",\"value\":3}]}")==-1);
 assert(state_cascade()==0&&cascadeDeleted==2);
 int effects=count("effects");assert(state_sql(1,2)==2&&count("effects")==effects);
 assert(state_sql(2,2)==0&&sqlChecks==3&&count("effects")==effects+1);
 sqlFail=1;assert(state_sql(2,2)==1&&sqlChecks==5&&count("effects")==effects+1);
 assert(sqlite3_close(db)==SQLITE_OK);
 puts("PASS: native C++ temporal state sequencer with real SQLite, historical correction, same-revision changes, transaction receipts, replay, integrity rollback and inventory");
}
