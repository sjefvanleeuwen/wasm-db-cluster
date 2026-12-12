#include "model_xml.hpp"
#include "analytics.hpp"
#include <cstdlib>
#include <iostream>
using namespace raftdb::workflow;
void check(bool v){if(!v)std::abort();}
int main(){
 const std::string bpm=R"XML(<definitions xmlns="http://www.omg.org/spec/BPMN/20100524/MODEL"><process id="approval"><startEvent id="start"/><userTask id="review"/><endEvent id="end"/><sequenceFlow id="begin" sourceRef="start" targetRef="review"/><sequenceFlow id="approve" sourceRef="review" targetRef="end"/></process></definitions>)XML";
 auto d=xml::bpmn(bpm,"1");check(simulate(d,"start",{"begin","approve"}).terminal);
 check(xml::json(d).find("\"approve\":\"end\"")!=std::string::npos);
 bool fail=false;try{xml::bpmn("<!DOCTYPE x [<!ENTITY x 'test'>]>"+bpm,"1");}catch(const std::invalid_argument&){fail=true;}check(fail);
 auto invalid=bpm;invalid.replace(invalid.find("userTask"),8,"parallelGateway");fail=false;try{xml::bpmn(invalid,"1");}catch(const std::invalid_argument&){fail=true;}check(fail);
 const std::string dm=R"XML(<definitions xmlns="https://www.omg.org/spec/DMN/20230324/MODEL/"><decision id="d"><decisionTable hitPolicy="FIRST"><input><inputExpression><text>risk</text></inputExpression></input><output/><rule><inputEntry><text>"high"</text></inputEntry><outputEntry><text>"manual"</text></outputEntry></rule><rule><inputEntry><text>-</text></inputEntry><outputEntry><text>"auto"</text></outputEntry></rule></decisionTable></decision></definitions>)XML";
 auto t=xml::dmn(dm);check(decide(t.rules,{{"risk","high"}},t.first)=="manual");check(decide(t.rules,{{"risk","low"}},t.first)=="auto");
 const std::string decimal_dmn=R"XML(<definitions xmlns="https://www.omg.org/spec/DMN/20230324/MODEL/" xmlns:feel="https://www.omg.org/spec/DMN/20230324/FEEL/"><decision id="risk"><decisionTable hitPolicy="FIRST"><input><inputExpression typeRef="feel:number"><text>amount</text></inputExpression></input><input><inputExpression typeRef="feel:number"><text>guard</text></inputExpression></input><output name="decisionResult" typeRef="feel:string"/><rule><inputEntry><text>&lt; 100</text></inputEntry><inputEntry><text>-</text></inputEntry><outputEntry><text>"review"</text></outputEntry></rule><rule><inputEntry><text>[100..250]</text></inputEntry><inputEntry><text>&gt;= 1</text></inputEntry><outputEntry><text>"approve"</text></outputEntry></rule></decisionTable></decision></definitions>)XML";
 const auto imported=xml::dmn_decimal(decimal_dmn);
 check(imported.first&&imported.output=="decisionResult"&&imported.inputs==std::vector<std::string>({"amount","guard"})&&imported.rules.size()==2);
 check(imported.rules[0].when.size()==2&&imported.rules[0].when.at("amount")=="< 100"&&imported.rules[0].when.at("guard")=="-");
 check(feel_decimal::decide(imported.rules,{{"amount","75"},{"guard","0"}},imported.first)=="review");
 check(feel_decimal::decide(imported.rules,{{"amount","150"},{"guard","1"}},imported.first)=="approve");
 check(!feel_decimal::decide(imported.rules,{{"amount","300"},{"guard","0"}},imported.first));
 std::string padded(100000,' ');padded+="amount";padded.append(100000,' ');check(feel_decimal::trim(padded)=="amount");
 const auto operation=xml::decimal_operation_json(imported);
 check(operation.find("\"id\":\"decision-table-feel-decimal-v1\"")!=std::string::npos&&
       operation.find("\"inputTypes\":{\"amount\":\"decimal\",\"guard\":\"decimal\"}")!=std::string::npos);
 auto rejects_dmn=[](const std::string& model){try{(void)xml::dmn_decimal(model);}catch(const std::invalid_argument&){return true;}return false;};
 auto invalid_dmn=decimal_dmn;invalid_dmn.replace(invalid_dmn.find("FIRST"),5,"RULE_ORDER");check(rejects_dmn(invalid_dmn));
 invalid_dmn=decimal_dmn;invalid_dmn.replace(invalid_dmn.find("feel:number"),11,"feel:string");check(rejects_dmn(invalid_dmn));
 invalid_dmn=decimal_dmn;invalid_dmn.replace(invalid_dmn.find("&lt; 100"),8,"not(-)");check(rejects_dmn(invalid_dmn));
 invalid_dmn=decimal_dmn;invalid_dmn.replace(invalid_dmn.find("amount</text>"),13,"amount + 1</text>");check(rejects_dmn(invalid_dmn));
 invalid_dmn=decimal_dmn;invalid_dmn.replace(invalid_dmn.find("amount</text>"),13,"100</text>");check(rejects_dmn(invalid_dmn));
 invalid_dmn=decimal_dmn;invalid_dmn.replace(invalid_dmn.find("amount</text>"),13,"true</text>");check(rejects_dmn(invalid_dmn));
 invalid_dmn="<!DOCTYPE definitions [<!ENTITY x 'test'>]>"+decimal_dmn;check(rejects_dmn(invalid_dmn));
 std::cout<<"BPMN/DMN subset tests passed\n";
}
