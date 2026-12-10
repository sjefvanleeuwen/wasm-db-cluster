#include "engine.hpp"
#include <iostream>
#include <cstdlib>
using namespace raftdb::workflow;
void check(bool value) { if (!value) std::abort(); }
class MemoryStore : public Store {
    std::map<std::string,std::vector<Record>> rows;
public:
    std::vector<Record> load(const std::string& id) override {
        auto i = rows.find(id);
        return i == rows.end() ? std::vector<Record>{} : i->second;
    }
    Status commit(const Record& r, std::uint64_t expected) override {
        auto& history = rows[r.instance];
        for (const auto& old : history)
            if (old.command == r.command) return Status::duplicate;
        if ((history.empty() ? 0 : history.back().revision) != expected)
            return Status::conflict;
        history.push_back(r);
        return Status::applied;
    }
};
int main() {
    Definition d{"purchase", "1", "review", {
        {"review", {false, {{"approve","approved"},{"reject","rejected"},{"revise","draft"}}}},
        {"draft", {false, {{"submit","review"}}}},
        {"approved", {true,{}}}, {"rejected", {true,{}}}
    }};
    MemoryStore store;
    Engine engine(d, store);
    check(engine.signal({"a","c0","approve",0}).status == Status::missing);
    check(engine.start("a","c1").status == Status::applied);
    check(engine.start("a","c1").status == Status::duplicate);
    check(engine.start("a","other").status == Status::conflict);
    check(engine.signal({"a","c2","approve",0}).status == Status::conflict);
    check(engine.signal({"a","c2","unknown",1}).status == Status::invalid);
    check(engine.signal({"a","c2","revise",1}).record->to == "draft");
    check(engine.signal({"a","c2","approve",1}).status == Status::conflict);
    Engine restarted(d,store);
    check(restarted.signal({"a","c3","submit",2}).record->to == "review");
    check(restarted.signal({"a","c4","approve",3}).record->terminal);
    check(restarted.signal({"a","c5","reject",4}).status == Status::finished);
    check(restarted.signal({"a","c4","approve",3}).status == Status::duplicate);
    check(restarted.signal({"a","c4","approve",4}).status == Status::conflict);
    check(restarted.start("b","c1").status == Status::applied);
    check(restarted.signal({"b","c2","reject",1}).record->to == "rejected");
    check(store.load("a").size() == 4 && store.load("b").size() == 2);
    auto v2 = d; v2.version = "2";
    Engine different(v2, store);
    check(different.signal({"a","c6","approve",4}).status == Status::invalid);
    d.steps.at("draft").transitions["bad"]="missing";
    bool rejected = false;
    try { Engine invalid(d,store); } catch(const std::invalid_argument&) { rejected = true; }
    check(rejected);
    std::cout << "workflow kernel: all 18 checks passed\n";
}
