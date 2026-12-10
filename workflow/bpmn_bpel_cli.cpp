#include "bpmn_bpel.hpp"

#include <iostream>

int main(int argc,char** argv) {
 if(argc!=2){
  std::cerr<<"usage: workflow_bpmn_bpel BPMN_FILE\n";
  return 2;
 }
 try{
  std::cout<<raftdb::workflow::bpel::map_process(std::filesystem::u8path(argv[1]));
  return 0;
 }catch(const std::exception& error){
  std::cerr<<error.what()<<'\n';
  return 1;
 }
}
