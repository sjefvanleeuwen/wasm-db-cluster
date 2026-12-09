#include "local_temporal_store.hpp"
#include <cstdlib>
#include <iostream>
using namespace raftdb::workflow;
void check(bool value){if(!value)std::abort();}
int main(int argc,char** argv){
    check(argc==2);
    Definition d{"purchase","1","review",{
      {"review",{false,{{"approve","approved"},{"reject","rejected"}}}},
      {"approved",{true,{}}},{"rejected",{true,{}}}
    }};
    {
        LocalTemporalStore store(argv[1],100,1000);
        Engine engine(d,store);
        check(engine.start("order","start").status==Status::applied);
        check(store.latest()==1);
        store.times(200,1001);
        check(engine.signal({"order","approve","approve",1}).status==Status::applied);
        check(store.latest()==2);
        check(store.as_of("order",1,500).size()==1);
        check(store.as_of("order",2,150).size()==1);
        check(store.as_of("order",2,200).back().to=="approved");
        check(store.as_of("order",2,99).empty());
        check(engine.signal({"order","approve","approve",1}).status==Status::duplicate);
        check(store.latest()==2);
    }
    LocalTemporalStore a(argv[1],300,1002),b(argv[1],300,1002);
    Engine ea(d,a),eb(d,b);
    check(a.load("order").size()==2);
    check(ea.signal({"order","new","reject",2}).status==Status::finished);
    check(ea.start("other","start").status==Status::applied);
    check(eb.signal({"other","reject","reject",1}).status==Status::applied);
    check(ea.signal({"other","approve","approve",1}).status==Status::conflict);
    check(a.latest()==4);
    a.times(400,1003);
    check(ea.start("third","start").status==Status::applied);
    a.times(399,1004);
    check(ea.signal({"third","approve","approve",1}).status==Status::conflict);
    check(a.latest()==5);
    sqlite3* db=nullptr;
    check(sqlite3_open_v2(argv[1],&db,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
    check(sqlite3_exec(db,"CREATE TRIGGER test_fail BEFORE INSERT ON temporal_versions BEGIN SELECT RAISE(ABORT,'injected failure'); END",nullptr,nullptr,nullptr)==SQLITE_OK);
    bool failed=false;
    try{ea.start("fail","start");}catch(const std::runtime_error&){failed=true;}
    check(failed&&a.latest()==5&&a.load("fail").empty());
    check(sqlite3_exec(db,"DROP TRIGGER test_fail",nullptr,nullptr,nullptr)==SQLITE_OK);
    sqlite3_close(db);
    check(ea.start("fail","start").status==Status::applied);
    check(a.latest()==6);
    std::cout<<"workflow temporal persistence passed\n";
}
