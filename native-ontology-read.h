#pragma once
// Bounded ontology selections over one fenced recording and valid-time window.
namespace native_ontology_read {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;

static bool lookup(const std::string& op){return op=="ontologyEntityRead";}
static std::string slot(const J& value){
 require(value.is_string(),"Invalid ontology selection alias");
 auto name=value.get<std::string>();
 require(!name.empty()&&name.size()<=64,"Invalid ontology selection alias");
 for(char c:name)require(letter(c)||(c>='0'&&c<='9')||c=='_',"Invalid ontology selection alias");
 return name;
}
static J paths(const J& input,int depth,int& edges){
 require(input.is_array()&&input.size()<=64&&depth<=8,"Ontology selection depth or breadth limit");
 std::set<std::string> seen;
 J result=J::array();
 for(const auto& edge:input){
  const bool paged=edge.contains("first");
  require(++edges<=64&&edge.is_object()&&edge.size()==(paged?4u:2u),"Ontology selection edge limit");
  auto id=sec_name(edge.at("id"));
  auto alias=paged?slot(edge.at("slot")):id;
  require(seen.insert(alias).second,"Duplicate ontology selection edge");
  J selected={{"id",id},{"paths",paths(edge.at("paths"),depth+1,edges)}};
  if(paged){selected["slot"]=alias;selected["first"]=native_query::count(edge.at("first"),1,64);}
  result.push_back(std::move(selected));
 }
 return result;
}
static J lookup_body(const J& input){
 const bool pinned=input.contains("revision"),point=input.contains("at");
 const bool range=input.contains("from"),has_end=input.contains("to"),resume=input.contains("_resume");
 require(input.size()==5+pinned+point+range+has_end+resume&&!(point&&range)&&(!has_end||range),"Invalid ontology selection fields");
 const auto& roots=input.at("roots");
 require(roots.is_array()&&!roots.empty()&&roots.size()<=16,"Ontology selection root limit");
 J body={{"op",input.at("op")},{"tenant",sec_name(input.at("tenant"))},
         {"catalog",sec_name(input.at("catalog"))},{"version",sec_name(input.at("version"))},{"roots",J::array()}};
 int edges=0;
 for(const auto& root:roots){
  require(root.is_object()&&root.size()==(range?4u:3u),"Invalid ontology root selection");
  J selected={{"classId",sec_name(root.at("classId"))},{"key",native_ontology_assertions::endpoint_key(root.at("key"))},
              {"paths",paths(root.at("paths"),0,edges)}};
  if(range)selected["first"]=native_query::count(root.at("first"),1,64);
  body["roots"].push_back(std::move(selected));
 }
 if(pinned)body["revision"]=native_ontology_schema::revision(input.at("revision"));
 if(point)body["at"]=native_query::instant(input.at("at"));
 if(range){
  body["from"]=native_query::instant(input.at("from"));
  if(has_end&&!input.at("to").is_null())body["to"]=native_query::instant(input.at("to"));
 }
 if(resume){
  const auto& cursor=input.at("_resume");
  require(cursor.is_object()&&cursor.at("anchors").is_array()&&cursor.at("anchors").size()<=64,"Invalid trusted ontology cursor");
  body["_resume"]=cursor;
 }
 return body;
}
static bool allowed(const Policy& policy,const J& body){
 return native_ontology::allowed(policy,J{{"tenant",body.at("tenant")},{"op","ontologyGet"}});
}

struct Span {I from;double to;};
struct Record {std::string key;Span valid;J values;};
using Position=std::tuple<std::string,I,double>;
static Position position(const Record& row){return {row.key,row.valid.from,row.valid.to};}
static J end(double to){return to==INF?J():J(static_cast<I>(to));}
static J position_json(const Record& row){return J::array({row.key,row.valid.from,end(row.valid.to)});}
static Position decode_position(const J& value){
 return {value.at(0).get<std::string>(),value.at(1).get<I>(),value.at(2).is_null()?INF:value.at(2).get<double>()};
}

class Selection {
 Db& db;
 const Policy& policy;
 J scope,adoption;
 std::map<std::string,J> relationships;
 I revision;
 Span window;
 bool historical;
 J anchors,cursors=J::object();
 std::set<std::string> resumed;
 std::size_t visits=0;
public:
 Selection(Db& db,const Policy& policy,const J& body,I revision,Span window,bool historical,J anchors)
  :db(db),policy(policy),scope(native_ontology_assertions::version_key_body(body)),revision(revision),window(window),
   historical(historical),anchors(std::move(anchors)){
  const auto id=native_ontology::version_key(scope);
  const auto publication=native_ontology::record(db,native_ontology::versions,id,revision);
  adoption=native_ontology::record(db,native_ontology_schema::adoptions,id,revision);
  require(!publication.is_null()&&!adoption.is_null(),"Ontology selection requires a published and adopted version");
  require(publication.at("publicationRevision")==adoption.at("publicationRevision"),"Ontology selection version mismatch");
  for(const auto& rel:publication.at("definition").at("relationships"))
   relationships.emplace(rel.at("id").get<std::string>(),rel);
 }
 std::vector<Record> rows(const std::string& class_id,const std::string& key,Span valid){
  const auto table=adoption.at("classes").at(class_id).at("relation").get<std::string>();
  const auto stored=native_domain::facts(db,table,revision,valid.from,valid.to,key);
  std::vector<Record> result;
  for(const auto& row:stored){
   require(++visits<=1024,"Ontology selection work limit");
   auto visible=policy.read(table,row.value,historical);
   if(visible.is_null())continue;
   result.push_back({key,{std::max(valid.from,static_cast<I>(row.from)),std::min(valid.to,row.to)},std::move(visible)});
  }
  return result;
 }
 J entity(const std::string& class_id,Record row,const J& paths,J locator){
  const auto valid=row.valid;
  J node={{"key",row.key},{"values",std::move(row.values)},{"revision",revision},{"at",valid.from},
          {"validFrom",valid.from},{"validTo",end(valid.to)},{"relationships",J::object()}};
  locator.push_back(position_json(row));
  for(const auto& selected:paths){
   auto id=selected.at("id").get<std::string>();
   const auto& relation=relationships.at(id);
   require(relation.at("source")==class_id,"Ontology selection relationship does not belong to class");
   J descriptor=scope;
   descriptor["predicate"]=id;descriptor["entity"]=row.key;descriptor["direction"]="outgoing";
   auto recognized=native_ontology_assertions::read(db,descriptor,policy,revision,valid.from,valid.to,historical);
   std::map<std::string,native_ontology_assertions::Spans> spans;
   for(const auto& edge:recognized.at("rows")){
    auto key=edge.at("values").at("object").get<std::string>();
    spans[key].emplace_back(edge.at("validFrom").get<double>(),edge.at("validTo").is_null()?INF:edge.at("validTo").get<double>());
   }
   if(valid.to==double(valid.from)+1&&relation.value("maxTargets",0)==1)require(spans.size()<=1,"Ontology point cardinality violation");
   std::vector<Record> targets;
   const auto target=relation.at("target").get<std::string>();
   for(auto& [key,intervals]:spans){
    std::sort(intervals.begin(),intervals.end());
    native_ontology_assertions::Spans merged;
    for(const auto& range:intervals){
     if(!merged.empty()&&range.first<=merged.back().second)merged.back().second=std::max(merged.back().second,range.second);
     else merged.push_back(range);
    }
    for(const auto& [from,to]:merged){
     auto touched=rows(target,key,{static_cast<I>(from),to});
     targets.insert(targets.end(),std::make_move_iterator(touched.begin()),std::make_move_iterator(touched.end()));
    }
   }
   const auto alias=selected.value("slot",id);
   auto child_locator=locator;child_locator.push_back(alias);
   if(selected.contains("first"))node["relationships"][alias]=page(target,targets,selected,std::move(child_locator));
   else{
    J values=J::array();
    for(auto& child:targets)values.push_back(entity(target,std::move(child),selected.at("paths"),child_locator));
    node["relationships"][alias]=std::move(values);
   }
  }
  return node;
 }
 J page(const std::string& class_id,std::vector<Record>& rows,const J& selected,J locator){
  std::sort(rows.begin(),rows.end(),[](const Record& a,const Record& b){return position(a)<position(b);});
  auto first=rows.begin();
  for(const auto& anchor:anchors)if(anchor.at("path")==locator){
   resumed.insert(locator.dump());
   auto last=decode_position(anchor.at("after"));
   first=std::upper_bound(rows.begin(),rows.end(),last,[](const Position& key,const Record& row){return key<position(row);});
  }
  auto size=std::min(std::distance(first,rows.end()),selected.at("first").get<std::ptrdiff_t>());
  const bool more=first+size!=rows.end();
  J page={{"nodes",J::array()},{"hasNext",more},{"cursorRef",nullptr}};
  if(more){
   require(cursors.size()<64,"Ontology selection cursor limit");
   const auto ref=std::to_string(cursors.size());
   J updated=J::array();
   for(const auto& anchor:anchors)if(anchor.at("path")!=locator)updated.push_back(anchor);
   updated.push_back({{"path",locator},{"after",position_json(*(first+size-1))}});
   cursors[ref]={{"revision",revision},{"from",window.from},{"to",end(window.to)},{"historic",historical},
                 {"anchors",std::move(updated)}};
   page["cursorRef"]=ref;
  }
  for(auto item=first;item!=first+size;++item)page["nodes"].push_back(entity(class_id,std::move(*item),selected.at("paths"),locator));
  return page;
 }
 J take_cursors(){
  require(resumed.size()==anchors.size(),"Ontology cursor path no longer available");
  return std::move(cursors);
 }
};

static J read(Db& db,const Policy& policy,const J& body,I fence,I time){
 auto revision=body.value("revision",fence);
 const bool ranged=body.contains("from");
 auto at=ranged?body.at("from").get<I>():body.value("at",time);
 auto to=ranged?body.value("to",INF):double(at)+1;
 bool historical=ranged||body.contains("revision")||body.contains("at");
 J anchors=J::array();
 if(body.contains("_resume")){
  const auto& cursor=body.at("_resume");
  revision=cursor.at("revision").get<I>();at=cursor.at("from").get<I>();
  to=cursor.at("to").is_null()?INF:cursor.at("to").get<double>();
  historical=cursor.at("historic").get<bool>();anchors=cursor.at("anchors");
 }
 require(revision>=0&&revision<=fence&&at<TIME&&at<to,"Ontology selection coordinates unavailable");
 Selection selection(db,policy,body,revision,{at,to},historical,std::move(anchors));
 J roots=J::array();
 for(const auto& root:body.at("roots")){
  const auto class_id=root.at("classId").get<std::string>();
  auto records=selection.rows(class_id,root.at("key"),{at,to});
  J locator=J::array({roots.size()});
  if(ranged)roots.push_back(selection.page(class_id,records,root,locator));
  else{
   require(records.size()<=1,"Ontology entity has overlapping facts");
   roots.push_back(records.empty()?J():selection.entity(class_id,std::move(records.front()),root.at("paths"),locator));
  }
 }
 return {{"revision",revision},{"at",at},{"roots",std::move(roots)},{"cursorStates",selection.take_cursors()}};
}
}
