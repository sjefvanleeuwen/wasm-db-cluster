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
 std::cout<<"BPMN/DMN subset tests passed\n";
}
