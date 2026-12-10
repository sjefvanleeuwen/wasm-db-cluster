#pragma once

// Derived results for the standalone trusted operator. The source remains
// the temporal tables. This store has no Raft or authenticated API entry point.
namespace native_materialized_view {

using native_query::J;
using native_query::require;
using native_query::Context;

static J refresh(Db& db,const std::string& name,Context context,const std::string& source){
 auto plan=native_query::parse(source);
 J definition={{"plan",plan},{"snapshot",context.snapshot},{"from",context.from},
               {"to",context.to==INF?J():J(context.to)}};
 auto canonical=definition.dump();
 auto result=native_query::Engine(db,context).run(plan);
 result["name"]=name;
 result["from"]=definition.at("from");
 result["to"]=definition.at("to");
 auto encoded=result.dump();
 require(encoded.size()<=4*1024*1024,"Materialized view exceeds result budget");

 // Compute against a pinned revision, then hold the write lock only for
 // checking the old generation and publishing the replacement.
 db.exec("BEGIN IMMEDIATE");
 try{
  db.exec("CREATE TABLE IF NOT EXISTS native_materialized_views("
          "name TEXT PRIMARY KEY, revision INTEGER NOT NULL,"
          "definition TEXT NOT NULL, result TEXT NOT NULL)");
  Statement existing(db.db,"SELECT revision,definition FROM native_materialized_views WHERE name=?");
  existing.text(1,name);
  if(existing.row()){
   require(existing.number(0)<=context.revision,"Cannot refresh to an older revision");
   require(existing.str(1)==canonical,"Materialized view definition changed");
  }
  Statement budget(db.db,"SELECT COUNT(*), COALESCE(SUM(length(CAST(result AS BLOB))"
                        "+length(CAST(definition AS BLOB))),0) FROM native_materialized_views WHERE name<>?");
  budget.text(1,name);
  require(budget.row()&&budget.number(0)<128&&
          budget.number(1)+static_cast<I>(canonical.size()+encoded.size())<=64*1024*1024,
          "Materialized view storage budget exceeded");
  Statement write(db.db,"INSERT INTO native_materialized_views VALUES(?,?,?,?) "
                        "ON CONFLICT(name) DO UPDATE SET revision=excluded.revision,result=excluded.result");
  write.text(1,name);
  write.integer(2,context.revision);
  write.text(3,canonical);
  write.text(4,encoded);
  write.done();
  db.exec("COMMIT");
 }catch(...){
  db.exec("ROLLBACK");
  throw;
 }
 return {{"name",name},{"revision",context.revision},{"rowCount",result.at("rows").size()}};
}

static J read(Db& db,const std::string& name,I revision){
 Statement view(db.db,"SELECT result FROM native_materialized_views WHERE name=? AND revision=?");
 view.text(1,name);
 view.integer(2,revision);
 require(view.row(),"Materialized view or revision unavailable");
 return J::parse(view.str(0));
}

static J drop(Db& db,const std::string& name,I revision){
 Statement view(db.db,"DELETE FROM native_materialized_views WHERE name=? AND revision=?");
 view.text(1,name);
 view.integer(2,revision);
 view.done();
 require(sqlite3_changes(db.db)==1,"Materialized view or revision unavailable");
 return {{"name",name},{"dropped",true}};
}

}
