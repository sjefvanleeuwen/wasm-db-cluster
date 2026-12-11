#include "governance.hpp"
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
    check(feel_decimal_test_matches(">= 10.00","10"));
    check(feel_decimal_test_matches("!= 10.0","10.01"));
    check(!feel_decimal_test_matches("!= 10.0","10.00"));
    check(feel_decimal_test_matches("[10.00..20)","10"));
    check(!feel_decimal_test_matches("[10.00..20)","20"));
    check(feel_decimal_test_matches("( -2 .. -1 ]","-1.0"));
    check(feel_decimal_test_matches("> 9007199254740992","9007199254740993"));
    check(!feel_decimal_test_matches("> 9007199254740992","9007199254740992"));
    bool bad_feel=false;
    try{(void)feel_decimal_test("[2..1]");}catch(const std::invalid_argument&){bad_feel=true;}
    check(bad_feel);
    bad_feel=false;
    try{(void)feel_decimal_test("in (1, 2)");}catch(const std::invalid_argument&){bad_feel=true;}
    check(bad_feel);
    std::vector<Rule> feel_rules={{{{"amount","> 10"}}, "high"},
                                  {{{"amount","[0..10]"}}, "low"}};
    check(decide_feel_decimal(feel_rules,{{"amount","10.000"}})=="low");
    check(decide_feel_decimal(feel_rules,{{"amount","10.001"}})=="high");
    bad_feel=false;
    try{(void)decide_feel_decimal(feel_rules,{{"amount","not-a-number"}});}
    catch(const std::invalid_argument&){bad_feel=true;}
    check(bad_feel);
    std::cout << "workflow kernel: all 31 checks passed\n";
}
