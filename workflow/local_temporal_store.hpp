#pragma once
#include "engine.hpp"
#include "replicated_journal.hpp"
#include <sqlite3.h>
#include <memory>
#include <utility>

namespace raftdb::workflow {
// Trusted standalone local RaftDB format ONLY. Never open a Raft replica.
// Uses its existing temporal_transactions, temporal_versions and local_receipts.
// The caller supplies explicit business valid time and proposed recorded time.
class LocalTemporalStore final : public Store {
    static constexpr sqlite3_int64 safe = 9007199254740991LL;
    static constexpr sqlite3_int64 time_limit = 8640000000000000LL;
    struct Close { void operator()(sqlite3* p) const { if (p) sqlite3_close(p); } };
    std::unique_ptr<sqlite3,Close> db_;
    sqlite3_int64 effective_, recorded_;
    struct Sql {
        sqlite3_stmt* p = nullptr;
        sqlite3* db;
        Sql(sqlite3* d,const char* q):db(d) {
            if(sqlite3_prepare_v2(d,q,-1,&p,nullptr)!=SQLITE_OK)
                throw std::runtime_error(sqlite3_errmsg(d));
        }
        ~Sql(){sqlite3_finalize(p);}
        Sql(const Sql&)=delete;
        void check(int rc){if(rc!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(db));}
        void bind(int i,const std::string& s){
            if(s.size()>65536)throw std::invalid_argument("workflow field too large");
            check(sqlite3_bind_text(p,i,s.data(),static_cast<int>(s.size()),SQLITE_TRANSIENT));
        }
        void bind(int i,sqlite3_int64 n){check(sqlite3_bind_int64(p,i,n));}
        bool row(){int rc=sqlite3_step(p);if(rc==SQLITE_ROW)return true;
            if(rc==SQLITE_DONE)return false;throw std::runtime_error(sqlite3_errmsg(db));}
        void done(){if(row())throw std::runtime_error("unexpected row");}
        sqlite3_int64 n(int i){return sqlite3_column_int64(p,i);}
        std::string s(int i){auto v=sqlite3_column_text(p,i);
            if(!v)throw std::runtime_error("missing workflow field");
            return {reinterpret_cast<const char*>(v),static_cast<std::size_t>(sqlite3_column_bytes(p,i))};}
    };
    void exec(const char* q){if(sqlite3_exec(db_.get(),q,nullptr,nullptr,nullptr)!=SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db_.get()));}
    sqlite3_int64 scalar(const char* q){Sql s(db_.get(),q);if(!s.row())throw std::runtime_error("missing scalar");return s.n(0);}
    static void validate_instance(const std::string& id){
        if(id.empty()||id.size()>64||id.find('\0')!=std::string::npos)
            throw std::invalid_argument("invalid workflow instance");
    }
    static void validate_time(sqlite3_int64 n){
        if(n < -time_limit || n > time_limit)throw std::invalid_argument("invalid workflow time");
    }
    struct Timed { Record record; sqlite3_int64 effective; };
    std::vector<Timed> read(const std::string& id,sqlite3_int64 tx,sqlite3_int64 at){
        validate_instance(id);
        Sql s(db_.get(),R"SQL(
SELECT json_extract(value_json,'$.instance'),json_extract(value_json,'$.definition'),
 json_extract(value_json,'$.version'),json_extract(value_json,'$.command'),
 json_extract(value_json,'$.event'),json_extract(value_json,'$.from'),
 json_extract(value_json,'$.to'),json_extract(value_json,'$.revision'),
 json_extract(value_json,'$.terminal'),valid_from
FROM temporal_versions WHERE relation='@operator/workflow_events'
 AND json_extract(value_json,'$.instance')=? AND tx_from<=?
 AND (tx_to IS NULL OR tx_to>?) AND valid_from<=?
 AND (valid_to IS NULL OR valid_to>?)
ORDER BY CAST(json_extract(value_json,'$.revision') AS INTEGER)
)SQL");
        s.bind(1,id);s.bind(2,tx);s.bind(3,tx);s.bind(4,at);s.bind(5,at);
        std::vector<Timed> out;
        while(s.row()){
            if(s.n(7)!=static_cast<sqlite3_int64>(out.size()+1))
                throw std::runtime_error("non-contiguous workflow history");
            out.push_back({{s.s(0),s.s(1),s.s(2),s.s(3),s.s(4),s.s(5),s.s(6),
                static_cast<std::uint64_t>(s.n(7)),s.n(8)!=0},s.n(9)});
        }
        return out;
    }
    static std::vector<Record> records(const std::vector<Timed>& in){
        std::vector<Record> out;for(const auto& row:in)out.push_back(row.record);return out;
    }
public:
    LocalTemporalStore(const std::string& path,sqlite3_int64 effective,sqlite3_int64 recorded)
        :effective_(effective),recorded_(recorded){
        validate_time(effective);validate_time(recorded);
        sqlite3* raw=nullptr;
        int rc=sqlite3_open_v2(path.c_str(),&raw,SQLITE_OPEN_READWRITE,nullptr);
        db_.reset(raw);
        if(rc!=SQLITE_OK)throw std::runtime_error("cannot open initialized local RaftDB");
        sqlite3_busy_timeout(raw,5000);
        if(scalar("PRAGMA application_id")!=1380205108 || scalar("PRAGMA user_version")!=1)
            throw std::runtime_error("not a supported standalone local RaftDB");
        exec(storage::migrate_operator_rows);
    }
    void times(sqlite3_int64 effective,sqlite3_int64 recorded){
        validate_time(effective);validate_time(recorded);effective_=effective;recorded_=recorded;
    }
    sqlite3_int64 latest(){return scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions");}
    std::vector<Record> load(const std::string& id) override {
        return records(read(id,safe,time_limit));
    }
    std::vector<Record> as_of(const std::string& id,sqlite3_int64 tx,sqlite3_int64 valid_at){
        validate_time(valid_at);
        if(tx<0||tx>latest())throw std::invalid_argument("unavailable transaction");
        return records(read(id,tx,valid_at));
    }
    Status commit(const Record& r,std::uint64_t expected) override {
        validate_instance(r.instance);
        if(expected>=static_cast<std::uint64_t>(safe)||r.revision!=expected+1)
            return Status::conflict;
        exec("BEGIN IMMEDIATE");
        try{
            auto old=read(r.instance,safe,time_limit);
            for(const auto& x:old)if(x.record.command==r.command){
                exec("ROLLBACK");return Status::duplicate;
            }
            if(old.size()!=expected||(!old.empty()&&effective_<old.back().effective)){
                exec("ROLLBACK");return Status::conflict;
            }
            sqlite3_int64 last=0,physical=recorded_,logical=0;
            {Sql s(db_.get(),"SELECT tx,recorded_at,logical FROM temporal_transactions ORDER BY tx DESC LIMIT 1");
             if(s.row()){last=s.n(0);if(s.n(1)>=physical){physical=s.n(1);
                 if(s.n(2)>=safe)throw std::runtime_error("clock overflow");logical=s.n(2)+1;}}}
            if(last>=safe)throw std::runtime_error("transaction overflow");
            const auto tx=last+1;
            // Negative request IDs are reserved by this adapter; local CLI accepts only positive IDs.
            {Sql s(db_.get(),"INSERT INTO temporal_transactions VALUES(?,?,?,?)");
             s.bind(1,tx);s.bind(2,-tx);s.bind(3,physical);s.bind(4,logical);s.done();}
            std::string json;
            {Sql s(db_.get(),"SELECT json_object('instance',?,'definition',?,'version',?,'command',?,'event',?,'from',?,'to',?,'revision',?,'terminal',?)");
             s.bind(1,r.instance);s.bind(2,r.definition);s.bind(3,r.version);s.bind(4,r.command);
             s.bind(5,r.event);s.bind(6,r.from);s.bind(7,r.to);
             s.bind(8,static_cast<sqlite3_int64>(r.revision));s.bind(9,static_cast<sqlite3_int64>(r.terminal));
             if(!s.row())throw std::runtime_error("JSON serialization failed");json=s.s(0);}
            if(json.size()>65536)throw std::invalid_argument("workflow record too large");
            const auto key=r.instance+":"+std::to_string(r.revision);
            {Sql s(db_.get(),"SELECT COUNT(*) FROM temporal_versions WHERE relation='@operator/workflow_events' AND entity_key=?");
             s.bind(1,key);if(!s.row()||s.n(0)!=0)throw std::runtime_error("event key already exists");}
            {Sql s(db_.get(),"INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) VALUES('@operator/workflow_events',?,?,NULL,?,NULL,?)");
             s.bind(1,key);s.bind(2,effective_);s.bind(3,tx);s.bind(4,json);s.done();}
            {Sql s(db_.get(),"INSERT INTO local_receipts VALUES(?,?,?,'applied')");
             s.bind(1,-tx);s.bind(2,tx);s.bind(3,json);s.done();}
            exec("COMMIT");return Status::applied;
        }catch(...){try{exec("ROLLBACK");}catch(...){}throw;}
    }
};
}
