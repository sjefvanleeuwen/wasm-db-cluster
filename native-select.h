#pragma once
// Restricted parameterized SELECT -> temporal algebra, never executes raw SQL.
// Keep grammar and resource bounds aligned with query-compiler.js.
namespace native_select {
using namespace native_query;
class Compiler {
 std::vector<std::string> tokens;size_t pos=0,pi=0;const J& params;
 static std::string upper(std::string s){for(char& c:s)if(c>='a'&&c<='z')c=char(c-32);return s;}
 static std::string lower(std::string s){for(char& c:s)if(c>='A'&&c<='Z')c=char(c+32);return s;}
 static bool digit(char c){return c>='0'&&c<='9';}
 static bool word(char c){return letter(c)||digit(c)||c=='_';}
 static bool space(char c){return c==' '||c=='\t'||c=='\r'||c=='\n'||c=='\v'||c=='\f';}
 std::string peek(size_t offset=0)const{return pos+offset<tokens.size()?tokens[pos+offset]:"";}
 bool is(const std::string& s)const{return upper(peek())==s;}
 bool accept(const std::string& s){if(!is(s))return false;++pos;return true;}
 void need(const std::string& s){require(accept(s),"Unexpected SELECT syntax");}
 std::string take(){require(pos<tokens.size(),"Unexpected end of SELECT");return tokens[pos++];}
 std::string identifier(){
  static const std::set<std::string> reserved={"SELECT","FROM","AS","JOIN","INNER","ON","WHERE","AND","LIMIT","IS","NULL","NOT","OR","ORDER","GROUP","BY","UNION","HAVING","LEFT","RIGHT","OUTER","DISTINCT","OFFSET","ASC","DESC","NULLS","FIRST","LAST"};
  auto s=take();require(!reserved.count(upper(s)),"Expected simple identifier");return name(J(s));
 }
 std::string field(){auto s=identifier();if(accept("."))s+="."+identifier();return s;}
 J relation(){J r={{"op","scan"},{"table",identifier()}};if(accept("AS"))r["alias"]=identifier();return r;}
 static J unary(const char* op,J input){return {{"op",op},{"input",std::move(input)}};}
 void tokenize(const std::string& sql){
  require(sql.size()<=8192&&params.is_array()&&params.size()<=64,"Invalid SELECT input");
  for(size_t i=0;i<sql.size();){
   if(space(sql[i])){++i;continue;}size_t start=i;char c=sql[i++];
   if(letter(c)){while(i<sql.size()&&word(sql[i])&&i-start<48)++i;}
   else if(digit(c)){while(i<sql.size()&&digit(sql[i]))++i;}
   else if(i<sql.size()&&((c=='<'&&(sql[i]=='='||sql[i]=='>'))||((c=='>'||c=='!')&&sql[i]=='=')))++i;
   else require(std::string(".,?*=<>;()").find(c)!=std::string::npos,"Unsupported SELECT token");
   tokens.push_back(sql.substr(start,i-start));require(tokens.size()<=1024,"SELECT token limit");
  }
 }
public:
 Compiler(const std::string& sql,const J& p):params(p){tokenize(sql);}
 J compile(){
  static const std::set<std::string> aggregates={"COUNT","SUM","AVG","MIN","MAX"};
  need("SELECT");bool distinct=accept("DISTINCT"),star=accept("*");J fields=J::array(),measures=J::array();std::vector<std::string> selected;
  if(!star)do{
   if(aggregates.count(upper(peek()))&&peek(1)=="("){
    auto fn=lower(take());need("(");J m={{"fn",fn}};
    if(accept("*"))require(fn=="count","Only COUNT supports *");else m["field"]=field();
    need(")");need("AS");auto as=identifier();m["as"]=as;measures.push_back(m);fields.push_back(as);
   }else{auto f=field();selected.push_back(f);if(accept("AS"))fields.push_back({{"field",f},{"as",identifier()}});else fields.push_back(f);}
   require(fields.size()<=64&&measures.size()<=16,"Projection limit");
  }while(accept(","));
  need("FROM");J plan=relation(),inputs=J::array({plan}),edges=J::array();int joins=0;
  while(is("JOIN")||is("INNER")){
   accept("INNER");need("JOIN");require(++joins<=7,"Join limit");auto right=relation();need("ON");J on=J::array();
   do{auto left=field();need("=");J edge={{"left",left},{"right",field()}};on.push_back(edge);edges.push_back(edge);require(on.size()<=16,"Join key limit");}while(accept("AND"));
   inputs.push_back(right);plan={{"op","join"},{"left",std::move(plan)},{"right",right},{"on",on}};
  }
  bool graph=inputs.size()>=3;for(auto& x:inputs)if(!x.contains("alias"))graph=false;
  for(auto& e:edges)if(e["left"].get<std::string>().find('.')==std::string::npos||e["right"].get<std::string>().find('.')==std::string::npos)graph=false;
  if(graph)plan={{"op","joinGraph"},{"inputs",inputs},{"edges",edges}};
  if(accept("WHERE")){
   J args=J::array();static const std::map<std::string,std::string> comparisons={{"=","eq"},{"!=","ne"},{"<>","ne"},{"<","lt"},{"<=","le"},{">","gt"},{">=","ge"}};
   do{
    auto f=field();J p;
    if(accept("IS")){bool neg=accept("NOT");need("NULL");p={{"op","isNull"},{"field",f}};if(neg)p={{"op","not"},{"arg",p}};}
    else{auto op=take();require(comparisons.count(op),"Expected comparison");need("?");require(pi<params.size(),"Missing bound value");auto value=params[pi++];require(scalar(value),"Invalid bound value");if(value.is_number())num(value);p={{"op",comparisons.at(op)},{"field",f},{"value",value}};}
    args.push_back(p);require(args.size()<=32,"Predicate limit");
   }while(accept("AND"));
   J where=args.size()==1?args[0]:J{{"op","and"},{"args",args}};plan=unary("filter",std::move(plan));plan["where"]=where;
  }
  bool grouped=accept("GROUP");J by=J::array();std::set<std::string> keys;
  if(grouped){need("BY");do{auto f=field();require(keys.insert(f).second,"Duplicate group key");by.push_back(f);require(by.size()<=16,"Group key limit");}while(accept(","));}
  if(grouped||!measures.empty()){
   require(!star,"Grouped SELECT requires explicit fields");for(auto& f:selected)require(keys.count(f),"Ungrouped SELECT field");
   if(measures.empty()){plan=unary("project",std::move(plan));plan["fields"]=by;plan=unary("coalesce",std::move(plan));}
   else{for(auto& m:measures)require(!keys.count(m["as"].get<std::string>()),"Aggregate alias conflicts with group key");plan=unary("group",std::move(plan));plan["by"]=by;plan["measures"]=measures;}
  }
  if(!star){plan=unary("project",std::move(plan));plan["fields"]=fields;}
  if(distinct)plan=unary("coalesce",std::move(plan));
  if(accept("ORDER")){
   need("BY");J by=J::array();do{auto f=field();std::string direction="asc",nulls="last";if(accept("DESC"))direction="desc";else accept("ASC");if(accept("NULLS")){if(accept("FIRST"))nulls="first";else need("LAST");}by.push_back({{"field",f},{"direction",direction},{"nulls",nulls}});require(by.size()<=16,"Sort key limit");}while(accept(","));
   plan=unary("sort",std::move(plan));plan["by"]=by;
  }
  if(accept("LIMIT")){auto s=take();int n=0;for(char c:s){require(digit(c)&&n<=1000,"Invalid limit");n=n*10+c-'0';}require(n<=10000,"Invalid limit");plan=unary("limit",std::move(plan));plan["count"]=n;}
  accept(";");require(pos==tokens.size()&&pi==params.size(),"Unexpected SELECT clause or parameter count");return plan;
 }
};
static J compile(const std::string& sql,const J& params){return Compiler(sql,params).compile();}
}
