#include "bpmn_document.hpp"
#include "publication_bundle.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
using namespace raftdb::workflow::xml;

void report(std::ostream& out,const std::vector<BpmnDiagnostic>& diagnostics){
 for (const auto& issue:diagnostics) {
  const auto& location=issue.element;
  out<<location.file;
  if (!location.id.empty()) out<<'#'<<location.id;
  out<<" ("<<location.type<<") ["<<issue.code<<"] "<<issue.reason<<'\n';
 }
}

std::string package(const BpmnBundle& bundle,const raftdb::workflow::Definition& graph){
 namespace publication=raftdb::workflow::publication;
 auto path=[](const std::string& value){
  if(!publication::path(value))throw std::invalid_argument("Invalid BPMN package path");
  std::string quoted="\"";
  for(char c:value){if(c=='\"')quoted+='\\';quoted+=c;}
  return quoted+'\"';
 };
 std::string result="{\"format\":\""+std::string(publication::format)+"\",\"graph\":"+json(graph)+
                    ",\"source\":{\"entry\":"+path(bundle.entry())+",\"files\":{";
 bool first=true;
 for(const auto& [name,bytes]:bundle.source_documents()){
  if(!first)result+=',';
  first=false;
  result+=path(name)+":\""+publication::base64(bytes)+"\"";
 }
 result+="}}}";
 if(result.size()>publication::max_bytes)throw std::invalid_argument("Workflow deployment package exceeds the publication limit");
 return result;
}
}

int main(int argc,char** argv){
 try{
  if(argc==3&&std::string(argv[1])=="--import-dmn-decimal"){
   std::ifstream file(std::filesystem::u8path(argv[2]),std::ios::binary);
   if(!file)throw std::invalid_argument("cannot open DMN file");
   constexpr std::size_t max_dmn_bytes=1024*1024;
   file.seekg(0,std::ios::end);
   const auto file_size=file.tellg();
   if(file_size<0||file_size>static_cast<std::streamoff>(max_dmn_bytes))
    throw std::invalid_argument("DMN file exceeds the 1 MiB import limit");
   file.seekg(0,std::ios::beg);
   if(!file)throw std::invalid_argument("cannot read DMN file");
   std::string source;source.reserve(static_cast<std::size_t>(file_size)+1);
   char buffer[8192];
   while(file&&source.size()<=max_dmn_bytes){
    const auto remaining=max_dmn_bytes+1-source.size();
    const auto request=std::min(remaining,sizeof(buffer));
    file.read(buffer,static_cast<std::streamsize>(request));
    const auto count=file.gcount();
    if(count>0)source.append(buffer,static_cast<std::size_t>(count));
   }
   if(source.size()>max_dmn_bytes)
    throw std::invalid_argument("DMN file exceeds the 1 MiB import limit");
   std::cout<<decimal_operation_json(dmn_decimal(source))<<'\n';
   return 0;
  }
  if (argc==3) {
   const auto bundle=BpmnBundle::read(std::filesystem::u8path(argv[1]),argv[2]);
   const auto deployment=bundle.deployment();
   if (!deployment.definition) { report(std::cerr,deployment.diagnostics); return 1; }
   std::cout<<json(*deployment.definition)<<'\n';
   return 0;
  }
  const std::string mode=argc>1?argv[1]:"";
  const bool packaging=mode=="--package" && argc==4;
  const bool inspect=mode=="--inspect" && argc==4;
  const bool exporting=mode=="--export" && argc==5;
  const bool rename=mode=="--set-name" && argc==8;
  const bool link=mode=="--set-reference" && argc==9;
  if (!packaging && !inspect && !exporting && !rename && !link)
   throw std::invalid_argument("usage: workflow_model BPMN_FILE VERSION\n"
    "       workflow_model --import-dmn-decimal DMN_FILE\n"
    "       workflow_model --inspect BPMN_FILE VERSION\n"
    "       workflow_model --package BPMN_FILE VERSION\n"
    "       workflow_model --export BPMN_FILE VERSION OUTPUT_DIR\n"
    "       workflow_model --set-name BPMN_FILE VERSION OUTPUT_DIR FILE ID NAME\n"
    "       workflow_model --set-reference BPMN_FILE VERSION OUTPUT_DIR FILE ID FIELD VALUE");
  auto bundle=BpmnBundle::read(std::filesystem::u8path(argv[2]),argv[3]);
  if (packaging) {
   const auto deployment=bundle.deployment();
   if(!deployment.definition){report(std::cerr,deployment.diagnostics);return 1;}
   std::cout<<package(bundle,*deployment.definition)<<'\n';
  } else if (inspect) {
   const auto draft=bundle.inspect();
   const auto deployment=bundle.deployment();
   std::cout<<"Draft "<<bundle.entry()<<" version "<<bundle.version()<<'\n';
   report(std::cout,draft.diagnostics);
   for (const auto& reference:draft.references) {
    std::cout<<reference.owner.file<<'#'<<reference.owner.id<<' '<<reference.field<<" = "<<reference.value;
    if (reference.target) std::cout<<" -> "<<reference.target->file<<'#'<<reference.target->id;
    std::cout<<'\n';
   }
   std::cout<<(deployment.definition?"Deployment ready":"Deployment blocked")<<'\n';
   report(std::cout,deployment.diagnostics);
  } else {
   if (rename) bundle.set_name(argv[5],argv[6],argv[7]);
   if (link) bundle.set_reference(argv[5],argv[6],argv[7],argv[8]);
   bundle.export_to(std::filesystem::u8path(argv[4]));
   std::cout<<"Exported "<<bundle.entry()<<" version "<<bundle.version()<<'\n';
  }
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
