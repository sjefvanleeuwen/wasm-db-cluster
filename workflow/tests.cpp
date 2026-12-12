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
    check(feel_decimal::matches("= 0.10", "0.1"));
    check(feel_decimal::matches("!= 0.10", "0.1001"));
    check(feel_decimal::matches("> 9007199254740992.99", "9007199254740993.00"));
    check(feel_decimal::matches("= 10000000000000000000000000000000000",
                                "10000000000000000000000000000000000"));
    check(feel_decimal::matches("= 0", "-0.000"));
    check(feel_decimal::matches("<= -0.10", "-0.1"));
    check(feel_decimal::matches("[0.10..0.20]", "0.2"));
    check(feel_decimal::matches("[0.10..0.20]", "0.10"));
    check(feel_decimal::matches("(0.10..0.20)", "0.15"));
    check(!feel_decimal::matches("(0.10..0.20)", "0.10"));
    check(!feel_decimal::matches("[0.10..0.20]", "0.09"));
    check(!feel_decimal::matches("[0.10..0.20]", "0.21"));
    check(feel_decimal::matches("]0.10..0.20[", "0.15"));
    check(feel_decimal::matches("0.10, >= 0.90", "0.1"));
    check(feel_decimal::matches("0.10, >= 0.90", "0.9"));
    check(feel_decimal::matches("not(> 1)", "1"));
    check(!feel_decimal::matches("not(> 1)", "1.01"));
    check(feel_decimal::matches("not(1, 2)", "3"));
    check(!feel_decimal::matches("not(1, 2)", "2"));
    check(feel_decimal::matches(" not ( [1..2], > 5 ) , = 8 ", "3"));
    check(!feel_decimal::matches("not((1..2))", "1.5"));
    check(feel_decimal::matches("not((1..2))", "2"));
    check(feel_decimal::matches("not((1..2])", "1"));
    check(!feel_decimal::matches("not((1..2])", "1.5"));
    check(feel_decimal::matches("not([1..2))", "2"));
    check(!feel_decimal::matches("not([1..2))", "1.5"));
    check(feel_decimal::matches("-", "12345678901234567890123456789012.34"));
    bool invalid_feel=false;
    try { (void)feel_decimal::matches("not(> 1", "2"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    invalid_feel=false;
    try { (void)feel_decimal::matches("not()", "2"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    invalid_feel=false;
    try { (void)feel_decimal::matches("not(-)", "2"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    invalid_feel=false;
    try { (void)feel_decimal::matches("not(not(> 1))", "2"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    invalid_feel=false;
    try { (void)feel_decimal::matches(">= 1e3", "1000"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    invalid_feel=false;
    try { (void)feel_decimal::matches("= 12345678901234567890123456789012345", "1"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    invalid_feel=false;
    try { (void)feel_decimal::matches("[2..1]", "1.5"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    const std::string decimal_128_bytes="1"+std::string(127,'0');
    check(feel_decimal::matches("-",decimal_128_bytes));
    invalid_feel=false;
    try { (void)feel_decimal::matches("-","1"+std::string(128,'0')); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    const std::string unary_256_bytes=">= 0"+std::string(252,' ');
    check(unary_256_bytes.size()==256&&feel_decimal::matches(unary_256_bytes,"0"));
    invalid_feel=false;
    try { (void)feel_decimal::matches(unary_256_bytes+" ","0"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    const std::string alternatives_16=[](){std::string out;for(int i=0;i<16;++i){if(i)out+=',';out+='0';}return out;}();
    check(feel_decimal::matches(alternatives_16,"0"));
    invalid_feel=false;
    try { (void)feel_decimal::matches(alternatives_16+",0","0"); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    std::vector<Rule> decimal_rules={{{{"amount","< 100.00"}},"low"},
                                     {{{"amount","[100.00..250.00]"}},"review"},
                                     {{{"amount","> 250.00"}},"high"}};
    check(feel_decimal::decide(decimal_rules,{{"amount","100.0"}})=="review");
    check(feel_decimal::decide(decimal_rules,{{"amount","250.01"}})=="high");
    const std::vector<Rule> short_circuit_rules={{{{"amount","> 100"},{"unused","-"}},"high"}};
    invalid_feel=false;
    try { (void)feel_decimal::decide(short_circuit_rules,{{"amount","0"},{"unused",std::string(35,'9')}}); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    const std::vector<Rule> overlapping_rules={{{{"amount","> 100"}},"high"},
                                               {{{"amount","> 200"}},"very-high"}};
    invalid_feel=false;
    try { (void)feel_decimal::decide(overlapping_rules,{{"amount","250"}}); }
    catch(const std::invalid_argument&) { invalid_feel=true; }
    check(invalid_feel);
    check(feel_decimal::decide(overlapping_rules,{{"amount","250"}},true)=="high");
    std::cout << "workflow FEEL decimal unary tests: passed\n";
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

