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
int main(){
 assert(state_abi()==1&&sqlite3_open(":memory:",&db)==SQLITE_OK);
 exec("CREATE TABLE v(id INTEGER PRIMARY KEY,vf INTEGER NOT NULL,vt INTEGER,tf INTEGER NOT NULL,tt INTEGER,j TEXT NOT NULL,CHECK(vt IS NULL OR vf<vt),CHECK(tt IS NULL OR tf<tt))");
 exec("BEGIN");apply(1,0,inf,"old");exec("COMMIT");
 exec("BEGIN");apply(2,100,200,"new");exec("COMMIT");
 assert(read(1,150)=="old"&&read(2,50)=="old"&&read(2,150)=="new"&&read(2,250)=="old");
 exec("BEGIN");apply(3,120,180,nullptr);apply(3,130,140,"same");exec("COMMIT");
 assert(read(2,150)=="new"&&read(3,125).empty()&&read(3,135)=="same"&&read(3,190)=="new");
 exec("BEGIN");apply(4,0,inf,nullptr);exec("ROLLBACK");assert(read(3,135)=="same");
 assert(sqlite3_close(db)==SQLITE_OK);
 puts("PASS: native C++ temporal state sequencer with real SQLite, historical correction, same-revision changes and rollback");
}
