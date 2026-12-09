#include "model_xml.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
int main(int argc,char** argv){
 try{
  if(argc!=3)throw std::invalid_argument("usage: workflow-model BPMN_FILE VERSION");
  std::ifstream in(argv[1]);if(!in)throw std::runtime_error("cannot open model");
  std::string xml;char ch;while(in.get(ch)){if(xml.size()>=1024*1024)throw std::invalid_argument("XML size");xml+=ch;}
  auto d=raftdb::workflow::xml::bpmn(xml,argv[2]);
  std::cout<<raftdb::workflow::xml::json(d)<<"\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
