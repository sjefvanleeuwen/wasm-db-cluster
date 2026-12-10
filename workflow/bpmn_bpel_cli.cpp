#include "bpmn_bpel.hpp"

#include <fstream>
#include <iostream>
#include <string_view>

int main(int argc,char** argv) {
 if(argc!=2&&(argc!=4||std::string_view(argv[2])!="--bindings")){
  std::cerr<<"usage: workflow_bpmn_bpel BPMN_FILE [--bindings CORRELATION.wsdl]\n";
  return 2;
 }
 try{
  namespace fs=std::filesystem;
  const auto companion=argc==4?fs::u8path(argv[3]):fs::path{};
  const auto mapped=raftdb::workflow::bpel::map_process(fs::u8path(argv[1]),companion.filename().u8string());
  if(!mapped.correlation_wsdl.empty()){
   if(fs::symlink_status(companion).type()!=fs::file_type::not_found)
    throw std::invalid_argument("Correlation WSDL output already exists");
   std::ofstream output(companion,std::ios::binary);
   output<<mapped.correlation_wsdl;
   output.close();
   if(!output)throw std::runtime_error("Cannot write the correlation WSDL companion");
  }
  std::cout<<mapped.process;
  return 0;
 }catch(const std::exception& error){
  std::cerr<<error.what()<<'\n';
  return 1;
 }
}
