// Trusted loopback-only native Raft lab. One OS process per node.
// The existing secured distributed WASM host remains the production candidate.
#define RAFTDB_NATIVE_CLUSTER
#define main unused_local_main
#include "native-runtime.cpp"
#undef main
#include <sstream>
#include <array>
#include <deque>
#if !defined(RAFTDB_WASI_PIPE)
#include <chrono>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <sstream>
#include <array>
#include <csignal>
#include "native-tls-transport.h"
#include "native-client-gateway.h"
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#include "native-identity-fence.h"
#endif
#endif
#include "raft-pipe-codec.h"
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#if !defined(RAFTDB_DYNAMIC_MEMBERSHIP) || defined(RAFTDB_BROWSER)
#error Identity log experiment requires a non-browser dynamic host
#endif
#include "identity-lifecycle.h"
#include "identity-genesis-config.h"
#include "identity-admin-input.h"
#include "identity-rotation-policy.h"
#if !defined(RAFTDB_WASI_PIPE)
#include "identity-proof-service.h"
#include "identity-recovery-checkpoint.h"
#endif
static raft_identity::Pin identity_pin(const std::string& hex){
 raft_identity::Pin pin{};
 if(hex.size()!=64)throw std::runtime_error("Invalid identity hex length");
 for(unsigned i=0;i<pin.size();++i){
  int a=raft_pipe::nibble(hex[2*i]),b=raft_pipe::nibble(hex[2*i+1]);
  if(a<0||b<0)throw std::runtime_error("Invalid identity hex");
  pin[i]=static_cast<unsigned char>(16*a+b);
 }
 if(pin==raft_identity::Pin{})throw std::runtime_error("Zero identity fingerprint");
 return pin;
}
static raft_identity::Pin genesis_pin(const std::string& manifest,unsigned slot){
 auto value=manifest.substr(6+65*slot,64);
 return value==std::string(64,'0')?raft_identity::Pin{}:identity_pin(value);
}
extern "C" int identity_propose(int);
extern "C" void identity_reset_peer(int);
extern "C" int identity_recovery_journal(void*,int,int,int,int,int,int,int,int,int,int,int);
static raft_identity::Pin expected_cluster{};
static raft_identity::Registry identity_genesis(const std::string& pins,const std::string& keys,int initial,bool rotation){
 if(initial<3||initial>7||!raft_pipe::valid_manifest(pins,7)||!raft_pipe::valid_manifest(keys,7))throw std::runtime_error("Invalid identity genesis manifest");
 std::array<raft_identity::Pin,7> credentials{},publicKeys{};
 for(unsigned i=0;i<credentials.size();++i){
  credentials[i]=genesis_pin(pins,i);publicKeys[i]=genesis_pin(keys,i);
  if(!rotation&&credentials[i]==raft_identity::Pin{})throw std::runtime_error("Empty genesis slots require rotation mode");
 }
 raft_identity::Registry result;
 if(!result.bootstrap(expected_cluster,credentials,publicKeys,(1u<<initial)-1))throw std::runtime_error("Invalid identity genesis");
 return result;
}
static raft_identity::Registry identity_from_snapshot(const std::string& raw){
 auto j=nlohmann::json::parse(raw);
 const auto& data=j.at("identityRegistry");
 raft_identity::Registry::Snapshot bytes{};
 if(!data.is_array()||data.size()!=bytes.size())throw std::runtime_error("Invalid identity snapshot size");
 for(unsigned i=0;i<bytes.size();++i){
  const auto& v=data[i];
  if(!v.is_number_integer()||v.get<double>()<0||v.get<double>()>255)throw std::runtime_error("Invalid identity snapshot byte");
  bytes[i]=v.get<unsigned char>();
 }
 raft_identity::Registry result;
 if(!result.restore(bytes)||result.cluster()!=expected_cluster||expected_cluster==raft_identity::Pin{})throw std::runtime_error("Invalid identity snapshot registry or foreign cluster");
 return result;
}
#endif
extern "C" {
 void init(int,int,int); std::uintptr_t state_ptr();int state_capacity();int restore(int,int);void replay();
 std::uintptr_t inbox_ptr();void deliver(int,int);void tick(int);std::uintptr_t command_ptr();
 std::uintptr_t payload_ptr(int);int submit_command(int,int);int get(int,int);int compact_log();
}
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
extern "C" int membership_bootstrap(int);extern "C" int membership_propose(int);
static int dynamic_initial_peers=3;
#if !defined(RAFTDB_BROWSER)
static std::string dynamic_identity_mode,dynamic_identity_token;
static void identity_parameters(const std::string& mode,const std::string& token){
 if((mode!="new"&&mode!="adopt"&&mode!="resume")||token.size()!=64||token.find_first_not_of("0123456789abcdef")!=std::string::npos)throw std::runtime_error("Invalid identity fence parameters");
 dynamic_identity_mode=mode;dynamic_identity_token=token;
}
#endif
static std::array<int,3> membership_snapshot(const std::string& raw,int index){
 auto j=nlohmann::json::parse(raw);
#if defined(RAFTDB_BROWSER)
 // Only the browser supports the legacy fixed-journal upgrade.
 if(!j.contains("membership"))return {(1<<browser_initial_peers)-1,0,0};
#endif
 auto m=j.at("membership");if(!m.is_array()||m.size()!=3)throw std::runtime_error("Invalid snapshot membership");
 auto small=[](const nlohmann::json& v,int max){if(!v.is_number_integer()||v.get<double>()<0||v.get<double>()>max)throw std::runtime_error("Invalid snapshot membership");return v.get<int>();};
 int a=small(m[0],127),b=small(m[1],127),i=small(m[2],index);auto count=[](int v){int n=0;while(v>0){n+=v&1;v>>=1;}return n;};
 if(count(a)<3||(b&&(count(b)<3||count(a^b)!=1))||(!i&&(a!=((1<<dynamic_initial_peers)-1)||b)))throw std::runtime_error("Invalid snapshot membership");
 return {a,b,i};
}
#endif
static constexpr int FRAME=552, PAYLOAD_BYTES=512, SNAPSHOT_LIMIT=16*1024*1024;
struct Snapshot {
 int index=0,term=0,state=0;
 std::string bytes;
};
struct Stage {
 int sender=-1,leaderTerm=0,index=0,term=0,state=0,total=0;
 std::string bytes;
};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
static constexpr std::array<const char*,5> identity_mutations{
 "identityEnroll","identityStage","identityActivate","identityCancelStage","identityRetire"};
static void ensure_identity_completions(Db& db){
 db.exec("CREATE TABLE IF NOT EXISTS identity_operation_completions("
  "proposal_index INTEGER PRIMARY KEY CHECK(proposal_index BETWEEN 2 AND 2147483646),"
  "replicated INTEGER NOT NULL DEFAULT 0 CHECK(replicated IN (0,1)))");
 if(!db.scalar("SELECT COUNT(*) FROM pragma_table_info('identity_operation_completions') WHERE name='replicated'"))
  db.exec("ALTER TABLE identity_operation_completions ADD COLUMN replicated INTEGER NOT NULL DEFAULT 0 CHECK(replicated IN (0,1))");
}
// Every identity mutation is proposed directly after its committed authorization
// fence. The completion index adds the applied outcome to that immutable intent.
static nlohmann::json identity_authorization(Db& db,int index){
 using J=nlohmann::json;
 Statement s(db.db,"SELECT r.command,t.recorded_at FROM temporal_transactions t JOIN local_receipts r "
  "ON r.request_id=t.request_id AND r.log_index=t.tx WHERE t.tx=? AND r.outcome='applied' "
  "AND NOT EXISTS(SELECT 1 FROM temporal_transactions WHERE tx=?)");
 s.integer(1,index-1);s.integer(2,index);
 if(!s.row())throw std::runtime_error("Missing identity authorization receipt");
 auto fence=native_domain::security_body(J::parse(s.str(0)));
 auto intent=fence.at("identityIntent");
 const auto op=intent.at("op").get<std::string>();
 if(fence.at("op")!="secFence"||std::find(identity_mutations.begin(),identity_mutations.end(),op)==identity_mutations.end())
  throw std::runtime_error("Invalid identity completion intent");
 intent.erase("nonce");
 intent["actor"]=fence.at("actor");intent["authorizedAt"]=s.number(1);
 intent["proposalIndex"]=index;intent["authorizationRevision"]=index-1;intent["committed"]=true;
 const auto epoch=raft_identity::admin_epoch(intent.at("expectedEpoch"));
 if(epoch==std::numeric_limits<std::uint64_t>::max())throw std::runtime_error("Invalid identity completion epoch");
 intent["resultingEpoch"]=std::to_string(epoch+1);
 return intent;
}
static void save_identity_completion(Db& db,int index,bool replicated){
 Statement write(db.db,"INSERT INTO identity_operation_completions(proposal_index,replicated) VALUES(?,?) "
  "ON CONFLICT(proposal_index) DO UPDATE SET replicated=MAX(identity_operation_completions.replicated,excluded.replicated)");
 write.integer(1,index);write.integer(2,replicated);write.done();
}
static void record_identity_completion(Db& db,int index,const raft_identity::Change& operation,
 const raft_identity::Record& prior,bool replicated){
 using namespace raft_identity;
 auto receipt=identity_authorization(db,index);
 if(receipt.at("op")!=identity_mutations.at(static_cast<unsigned>(operation.action))||
    admin_slot(receipt.at("slot"))!=operation.slot||admin_epoch(receipt.at("expectedEpoch"))!=operation.expected)
  throw std::runtime_error("Identity completion differs from authorization");
 if(operation.action==Action::enroll||operation.action==Action::stage){
  if(identity_pin(receipt.at("certificateFingerprint").get<std::string>())!=operation.pin||
     identity_pin(receipt.at("publicKeyFingerprint").get<std::string>())!=operation.publicKey)
   throw std::runtime_error("Identity completion credential differs from authorization");
 }else if(operation.action==Action::revoke){
  if(identity_pin(receipt.at("activeFingerprint").get<std::string>())!=prior.active)
   throw std::runtime_error("Identity retirement differs from authorization");
 }else if(identity_pin(receipt.at("stagedFingerprint").get<std::string>())!=prior.staged)
  throw std::runtime_error("Staged credential differs from authorization");
 save_identity_completion(db,index,replicated);
}
static void append_identity_completions(Db& db,nlohmann::json& payload){
 auto indexes=nlohmann::json::array();
 // Retained v2 entries can give voters different local receipts after a
 // coordinated upgrade. Only v3 outcomes are part of the shared checkpoint.
 Statement s(db.db,"SELECT proposal_index FROM identity_operation_completions WHERE replicated=1 ORDER BY proposal_index");
 while(s.row())indexes.push_back(s.number(0));
 if(!indexes.empty())payload["replicatedIdentityCompletions"]=std::move(indexes);
}
static void verify_identity_completion_prefix(Db& db,const Snapshot& snap){
 Statement s(db.db,"SELECT proposal_index FROM identity_operation_completions WHERE replicated=1 AND proposal_index<=? "
  "AND proposal_index NOT IN (SELECT value FROM json_each(?,'$.replicatedIdentityCompletions') WHERE type='integer')");
 s.integer(1,snap.index);s.text(2,snap.bytes);
 if(s.row())throw std::runtime_error("Identity snapshot loses committed completions");
}
static void restore_identity_completions(Db& db,const Snapshot& snap){
 verify_identity_completion_prefix(db,snap);
 auto payload=nlohmann::json::parse(snap.bytes);
 for(bool replicated:{false,true}){
  const char* field=replicated?"replicatedIdentityCompletions":"identityCompletions";
  if(!payload.contains(field))continue;
  const auto& indexes=payload.at(field);
  if(!indexes.is_array())throw std::runtime_error("Invalid identity completion snapshot");
  int last=1;
  for(const auto& item:indexes){
   const int index=native_query::count(item,2,snap.index);
   if(index<=last)throw std::runtime_error("Invalid identity completion order");
   identity_authorization(db,index);
   save_identity_completion(db,index,replicated);
   last=index;
  }
 }
}
#endif
// Native format contains only application records, never node configuration
// or the Raft journal itself. Preserve original IDs and complete history.
static void snapshot_header(Db& db,const Snapshot& snap){
 if(snap.index<=0||snap.term<=0||snap.bytes.empty()||snap.bytes.size()>SNAPSHOT_LIMIT)throw std::runtime_error("Invalid snapshot bounds");
 Statement valid(db.db,"SELECT json_valid(?)");valid.text(1,snap.bytes);if(!valid.row()||valid.number(0)!=1)throw std::runtime_error("Malformed snapshot JSON");
 Statement s(db.db,R"SQL(WITH p(j) AS (VALUES(?)) SELECT
 json_type(j),json_type(j,'$.v'),json_extract(j,'$.v'),
 json_type(j,'$.index'),json_extract(j,'$.index'),
 json_type(j,'$.term'),json_extract(j,'$.term'),
 json_type(j,'$.state'),json_extract(j,'$.state'),
 json_type(j,'$.transactions'),json_type(j,'$.versions'),json_type(j,'$.receipts') FROM p)SQL");
 s.text(1,snap.bytes);
 if(!s.row()||s.str(0)!="object"||s.str(1)!="integer"||s.number(2)!=1||s.str(3)!="integer"||s.number(4)!=snap.index||s.str(5)!="integer"||s.number(6)!=snap.term||s.str(7)!="integer"||s.number(8)!=snap.state||s.str(9)!="array"||s.str(10)!="array"||s.str(11)!="array")throw std::runtime_error("Snapshot boundary or format mismatch");
}
static Snapshot capture(Db& db,int index,int term,int state){
 Statement s(db.db,R"SQL(SELECT json_object('v',1,'index',?,'term',?,'state',?,
 'transactions',json((SELECT json_group_array(json_array(tx,request_id,recorded_at,logical)) FROM (SELECT * FROM temporal_transactions ORDER BY tx))),
 'versions',json((SELECT json_group_array(json_array(version_id,relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)) FROM (SELECT * FROM temporal_versions ORDER BY version_id))),
 'receipts',json((SELECT json_group_array(json_array(request_id,log_index,command,outcome)) FROM (SELECT * FROM local_receipts ORDER BY request_id)))))SQL");
 s.integer(1,index);s.integer(2,term);s.integer(3,state);
 if(!s.row())throw std::runtime_error("Snapshot capture failed");
 return Snapshot{index,term,state,s.str(0)};
}
// Validate typed row shape before using SQLite's affinity conversions.
static void verify_rows(Db& db,const Snapshot& snap,const char* path,int width,const char* types){
 Statement s(db.db,"SELECT value,type FROM json_each(?,?)");s.text(1,snap.bytes);s.text(2,path);
 std::string sql="SELECT json_array_length(?)";
 for(int i=0;i<width;++i)sql+=",json_type(?,'$["+std::to_string(i)+"]')";
 while(s.row()){
  if(s.str(1)!="array")throw std::runtime_error("Invalid snapshot row");
  auto row=s.str(0);Statement v(db.db,sql.c_str());for(int i=1;i<=width+1;++i)v.text(i,row);
  if(!v.row()||v.number(0)!=width)throw std::runtime_error("Invalid snapshot row width");
  for(int i=0;i<width;++i){auto kind=v.str(i+1);char t=types[i];if((t=='i'&&kind!="integer")||(t=='s'&&kind!="text")||(t=='n'&&kind!="null"&&kind!="integer"))throw std::runtime_error("Invalid snapshot field type");}
 }
}
static void install_application(Db& db,const Snapshot& snap){
 snapshot_header(db,snap);
 verify_rows(db,snap,"$.transactions",4,"iiii");
 verify_rows(db,snap,"$.versions",8,"issinins");
 verify_rows(db,snap,"$.receipts",4,"iiss");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 ensure_identity_completions(db);
 if(db.scalar("SELECT COALESCE(MAX(proposal_index),0) FROM identity_operation_completions")>snap.index)
  throw std::runtime_error("Identity completion ahead of incoming snapshot");
 std::vector<std::pair<int,nlohmann::json>> localCompletions;
 {
  Statement s(db.db,"SELECT proposal_index FROM identity_operation_completions");
  while(s.row()){
   const int index=static_cast<int>(s.number(0));
   localCompletions.emplace_back(index,identity_authorization(db,index));
  }
 }
#endif
 db.exec("DELETE FROM temporal_versions;DELETE FROM temporal_transactions;DELETE FROM local_receipts");
 const char* inserts[]={
 "INSERT INTO temporal_transactions SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),json_extract(value,'$[3]') FROM json_each(?,'$.transactions') ORDER BY key",
 "INSERT INTO temporal_versions SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),json_extract(value,'$[3]'),json_extract(value,'$[4]'),json_extract(value,'$[5]'),json_extract(value,'$[6]'),json_extract(value,'$[7]') FROM json_each(?,'$.versions') ORDER BY key",
 "INSERT INTO local_receipts SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),json_extract(value,'$[3]') FROM json_each(?,'$.receipts') ORDER BY key"};
 for(auto q:inserts){Statement s(db.db,q);s.text(1,snap.bytes);s.done();}
 if(db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")>snap.index||
    db.scalar("SELECT COUNT(*) FROM temporal_transactions WHERE tx<1 OR request_id<1 OR recorded_at NOT BETWEEN -8640000000000000 AND 8640000000000000 OR logical>9007199254740991")||

    db.scalar("SELECT COUNT(*) FROM local_receipts r LEFT JOIN temporal_transactions t ON t.tx=r.log_index AND t.request_id=r.request_id WHERE t.tx IS NULL OR (r.outcome NOT IN ('applied','rejected: authorization denied','rejected: security already initialized','rejected: temporal referential integrity','rejected: mixed managed and generic writes','rejected: idempotency key conflict','rejected: stale SQL snapshot','rejected: temporal SQL schema or constraint violation','rejected: use temporal SQL for managed relations','rejected: missing item or quantity out of range','rejected: invalid transfer',"
      "'rejected: ontology catalog conflict','rejected: ontology draft not validated','rejected: ontology draft not reviewed','rejected: incomplete ontology draft','rejected: invalid ontology definition','rejected: minimum relationship cardinality unsupported',"
      "'rejected: stale ontology graph revision','rejected: ontology graph constraint',"
      "'rejected: invalid RDF assertion dataset','rejected: incomplete assertion import','rejected: assertion import conflict','rejected: stale assertion import revision',"
      "'rejected: ontology schema conflict','rejected: invalid ontology schema','rejected: ontology schema constraint',"
      "'rejected: ontology dependency conflict','rejected: ontology dependency limit','rejected: ontology migration conflict',"
      "'rejected: invalid ontology migration','rejected: ontology migration not reviewed','rejected: ontology memory conflict','rejected: vault envelope conflict','workflow-duplicate','workflow-conflict','workflow-invalid','workflow-missing','workflow-finished') AND r.outcome NOT IN ('workflow-invalid: ontology-version-missing','workflow-invalid: task-reference-unresolved','workflow-invalid: rule-reference-unresolved','workflow-invalid: property-reference-unresolved','workflow-invalid: property-type-mismatch','workflow-invalid: duplicate-task-binding','workflow-invalid: binding-manifest-invalid','workflow-invalid: literal-input-on-output','workflow-invalid: literal-input-option-invalid','workflow-invalid: literal-input-type-mismatch'))")||

    db.scalar("SELECT COUNT(*) FROM temporal_transactions t LEFT JOIN local_receipts r ON r.log_index=t.tx AND r.request_id=t.request_id WHERE r.request_id IS NULL")||
    db.scalar("SELECT COUNT(*) FROM temporal_versions v LEFT JOIN temporal_transactions a ON a.tx=v.tx_from LEFT JOIN temporal_transactions b ON b.tx=v.tx_to WHERE a.tx IS NULL OR (v.tx_to IS NOT NULL AND b.tx IS NULL) OR v.valid_from NOT BETWEEN -8640000000000000 AND 8640000000000000 OR (v.valid_to IS NOT NULL AND v.valid_to NOT BETWEEN -8640000000000000 AND 8640000000000000) OR NOT json_valid(v.value_json)")||
    db.scalar("SELECT COUNT(*) FROM temporal_versions WHERE json_type(value_json)!='object'"))
   throw std::runtime_error("Invalid snapshot application history");
 db.exec(raftdb::workflow::storage::migrate_operator_rows);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 for(const auto& [index,intent]:localCompletions)
  if(identity_authorization(db,index)!=intent)throw std::runtime_error("Identity snapshot changes committed authorization");
 restore_identity_completions(db,snap);
#endif
}
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT) && !defined(RAFTDB_WASI_PIPE)
static void verify_recovery_leaf(X509* localCert,X509_STORE* trust,std::uint64_t now){
 // Validate the replacement leaf against both TLS purposes at trusted time.
 for(int purpose:{X509_PURPOSE_SSL_CLIENT,X509_PURPOSE_SSL_SERVER}){
  std::unique_ptr<X509_STORE_CTX,decltype(&X509_STORE_CTX_free)> verify(X509_STORE_CTX_new(),X509_STORE_CTX_free);
  if(!localCert||X509_check_ca(localCert)!=0||!verify||X509_STORE_CTX_init(verify.get(),trust,localCert,nullptr)!=1||
     X509_STORE_CTX_set_purpose(verify.get(),purpose)!=1)throw std::runtime_error("Invalid replacement certificate");
  X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(verify.get()),static_cast<std::time_t>(now));
  if(X509_verify_cert(verify.get())!=1)throw std::runtime_error("Untrusted replacement certificate");
 }
}
// Write an isolated artifact from a checkpoint already verified by the caller.
// The staging application ID keeps ordinary startup from opening this file.
static void stage_recovery_checkpoint(Db& db,const raft_identity::RecoveryCheckpoint& c,
 const raft_identity::RecoveryManifest& manifest,int floorTerm,int floorVote,int floorCommit){
 raft_identity::RecoveryMessage actual{};
 if(!raft_identity::recovery_message(manifest,actual))throw std::runtime_error("Invalid recovery staging manifest");
 std::vector<unsigned char> bytes(state_capacity());
 int size=identity_recovery_journal(bytes.data(),static_cast<int>(bytes.size()),manifest.slot,c.index,c.term,c.state,c.voters,c.configIndex,
  manifest.currentTerm,floorTerm,floorVote,floorCommit);
 if(!size)throw std::runtime_error("Invalid recovery journal boundary");
 // Require the caller to supply an isolated, newly created staging database.
 // The SQL transaction either records both validated application and journal,
 // or leaves the initialized empty database unchanged.
 db.exec("PRAGMA synchronous=FULL");
 db.exec("BEGIN IMMEDIATE");
 try{
  if(db.scalar("PRAGMA application_id")!=FORMAT||
     db.scalar("SELECT COUNT(*) FROM temporal_transactions")||
     db.scalar("SELECT COUNT(*) FROM temporal_versions")||
     db.scalar("SELECT COUNT(*) FROM local_receipts")||
     db.scalar("SELECT COUNT(*) FROM sqlite_schema WHERE name LIKE 'native_raft_%' OR name IN ('recovery_staging','identity_operation_completions')"))
   throw std::runtime_error("Recovery staging database is not empty");
  Snapshot snap{static_cast<int>(c.index),static_cast<int>(c.term),c.state,c.snapshot};
  install_application(db,snap);
  db.exec("CREATE TABLE recovery_staging(singleton INTEGER PRIMARY KEY CHECK(singleton=1),manifest BLOB NOT NULL,snapshot TEXT NOT NULL,journal BLOB NOT NULL);");
  Statement insert(db.db,"INSERT INTO recovery_staging VALUES(1,?,?,?)");
  insert.check(sqlite3_bind_blob(insert.s,1,actual.data(),static_cast<int>(actual.size()),SQLITE_TRANSIENT));
  insert.text(2,c.snapshot);insert.check(sqlite3_bind_blob(insert.s,3,bytes.data(),size,SQLITE_TRANSIENT));insert.done();
  db.exec("PRAGMA application_id=1380205110;COMMIT");
 }catch(...){try{db.exec("ROLLBACK");}catch(...){}throw;}
}
static void stage_verified_recovery(Db& db,const std::string& exported,
 const raft_identity::RecoveryManifest& manifest,const raft_identity::RecoveryFloor& floor,int floorVote,
 const raft_identity::Registry& genesis,EVP_PKEY* authority,const std::vector<unsigned char>& authoritySignature,
 X509_STORE* trust,const std::vector<raft_identity::RecoveryEndorsement>& endorsements,
 X509* localCert,EVP_PKEY* localKey,std::uint64_t now,const std::string& genesisBinding={}){
 using namespace raft_identity;
 RecoveryCheckpoint c{};RecoveryManifest expected{};RecoveryMessage actual{},canonical{};
 VerifiedCredential local{};
 if(!parse_recovery_checkpoint(exported,c)||c.genesisBinding!=genesisBinding||!c.registry.extends(genesis)||manifest.slot>=slots||
    (manifest.firstEnrollment&&genesis.records()[manifest.slot].epoch)||
    !checkpoint_manifest(c,manifest.slot,manifest.nonce,manifest.issued,manifest.expires,expected,manifest.firstEnrollment)||
    !recovery_message(expected,canonical)||!recovery_message(manifest,actual)||canonical!=actual||
    !localCert||!localKey||X509_check_private_key(localCert,localKey)!=1||
    !credential_fingerprints(localCert,local)||local.certificate!=manifest.certificate||local.publicKey!=manifest.publicKey)
  throw std::runtime_error("Recovery checkpoint authorization rejected");
 auto payload=checkpoint_payload(c);
 if(!verify_recovery_bundle(manifest,floor,c.registry,payload.data(),payload.size(),authority,authoritySignature,trust,endorsements,now))
  throw std::runtime_error("Recovery checkpoint authorization rejected");
 verify_recovery_leaf(localCert,trust,now);
 stage_recovery_checkpoint(db,c,manifest,floor.term,floorVote,floor.commit);
}
static void prepare_live_recovery(Db& db,const raft_identity::RecoveryManifest& m,int state,int port,
 const std::string& binding,const std::string& token){
 // Only called on a private scratch file freshly produced by the verified
 // staging function. Never accept an externally supplied staging database.
 raft_identity::RecoveryMessage wire{};if(!raft_identity::recovery_message(m,wire))throw std::runtime_error("Invalid publication manifest");
 db.exec("BEGIN IMMEDIATE");
 try{
  if(db.scalar("PRAGMA application_id")!=1380205110)throw std::runtime_error("Not a recovery staging database");
  {Statement q(db.db,"SELECT manifest FROM recovery_staging WHERE singleton=1");
   if(!q.row()||sqlite3_column_bytes(q.s,0)!=static_cast<int>(wire.size())||
      std::memcmp(sqlite3_column_blob(q.s,0),wire.data(),wire.size()))throw std::runtime_error("Recovery publication manifest mismatch");
  }
  db.exec("CREATE TABLE native_raft_config(singleton INTEGER PRIMARY KEY CHECK(singleton=1),node_id INTEGER,peers INTEGER,base_port INTEGER);"
   "CREATE TABLE native_raft_state(singleton INTEGER PRIMARY KEY CHECK(singleton=1),data BLOB NOT NULL);"
   "CREATE TABLE native_raft_snapshot(singleton INTEGER PRIMARY KEY CHECK(singleton=1),base_index INTEGER NOT NULL,base_term INTEGER NOT NULL,base_state INTEGER NOT NULL,payload TEXT NOT NULL);"
   "CREATE TABLE native_raft_transport(singleton INTEGER PRIMARY KEY CHECK(singleton=1),manifest TEXT NOT NULL);"
   "CREATE TABLE native_raft_identity(singleton INTEGER PRIMARY KEY CHECK(singleton=1),token TEXT NOT NULL);"
   "INSERT INTO native_raft_state SELECT 1,journal FROM recovery_staging WHERE singleton=1;");
  {Statement q(db.db,"INSERT INTO native_raft_config VALUES(1,?,7,?)");q.integer(1,m.slot);q.integer(2,port);q.done();}
  {Statement q(db.db,"INSERT INTO native_raft_snapshot SELECT 1,?,?,?,snapshot FROM recovery_staging WHERE singleton=1");
   q.integer(1,m.checkpointIndex);q.integer(2,m.checkpointTerm);q.integer(3,state);q.done();}
  {Statement q(db.db,"INSERT INTO native_raft_transport VALUES(1,?)");q.text(1,binding);q.done();}
  {Statement q(db.db,"INSERT INTO native_raft_identity VALUES(1,?)");q.text(1,token);q.done();}
  db.exec("DROP TABLE recovery_staging;PRAGMA application_id=1380205109;COMMIT");
 }catch(...){try{db.exec("ROLLBACK");}catch(...){}throw;}
}
#endif
class MaterializedReads {
 struct Entry {std::string key,result;};
 std::deque<Entry> entries;
 std::size_t bytes=0;
public:
 void clear(){entries.clear();bytes=0;}
 const std::string* find(const std::string& key)const{
  for(const auto& entry:entries)if(entry.key==key)return &entry.result;
  return nullptr;
 }
 void store(std::string key,std::string result){
  if(key.size()>64*1024||result.size()>1024*1024)return;
  const auto size=key.size()+result.size();
  while(entries.size()>=16||bytes+size>4*1024*1024){
   bytes-=entries.front().key.size()+entries.front().result.size();
   entries.pop_front();
  }
  entries.push_back({std::move(key),std::move(result)});
  bytes+=size;
 }
};
struct NodeHost {
 Db& db;int id,n,port,fd=-1;bool initializing=false,fatal=false,installPending=false,snapshotDirty=false;
 Snapshot snapshot;Stage stage;I nextClient=0;
 MaterializedReads materializedReads;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 raft_identity::Registry identities;
 std::string genesisBinding;
 unsigned emptyGenesisSlots=0;
 bool identityRecovery=true,rotationMode=false,localEnabled=false,catchupOnly=false;int publishedConfig=-1;unsigned fixedAllowed=0,activeAllowed=0;
 raft_identity::Pin localCertificate{},localPublicKey{};
 int hardTerm=-1,hardVote=-1,hardCommit=-1;
#if !defined(RAFTDB_WASI_PIPE)
 NativeIdentityFence* securityFence=nullptr;
 std::unique_ptr<raft_identity::ProofService> enrollmentProofs;
#else
 int proofStageRevision=0,proofStageTerm=0;
 std::string proofStageActor,proofStageNonce;
#endif
#endif
#if defined(RAFTDB_WASI_PIPE)
 std::string pipeManifest;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 std::string pipeKeyManifest;
#endif
 int logicalTime=0;
 int now(){return logicalTime;}
 const char* transport_name()const{
#if defined(RAFTDB_BROWSER)
 return "browser-local";
#else
 return "wasi-pipe";
#endif
 }
 unsigned long long tls_received()const{return 0;}
 unsigned long long tls_rejected()const{return 0;}
 unsigned long long tls_dropped()const{return 0;}
 int operator_max()const{return 999999999;}
 NodeHost(Db& d,int i,int count,int p):db(d),id(i),n(count),port(p){}
#else
 std::unique_ptr<NativeTlsTransport> tls;
 std::unique_ptr<NativeClientGateway> api;
 const char* transport_name()const{return tls?"mtls13":"udp-lab";}
 unsigned long long tls_received()const{return tls?tls->received():0;}
 unsigned long long tls_rejected()const{return tls?tls->denied():0;}
 unsigned long long tls_dropped()const{return tls?tls->lost():0;}
 int operator_max()const{return api?999999999:2147483646;}
 std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
 NodeHost(Db& d,int i,int count,int p):db(d),id(i),n(count),port(p){}
 ~NodeHost(){if(fd>=0)::close(fd);}
 int now(){auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();if(ms>2000000000)throw std::runtime_error("Restart required before clock overflow");return static_cast<int>(ms);}
 void open(){
  fd=socket(AF_INET,SOCK_DGRAM,0);if(fd<0)throw std::runtime_error("UDP socket failed");
  sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(port+id);
  if(bind(fd,reinterpret_cast<sockaddr*>(&a),sizeof a)!=0)throw std::runtime_error("Loopback bind failed");
  int flags=fcntl(fd,F_GETFL,0);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0)throw std::runtime_error("Nonblocking socket failed");
 }
 #endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 unsigned fixed_mask(const raft_identity::Registry& registry)const{
#if defined(RAFTDB_WASI_PIPE)
  const auto& pins=pipeManifest;const auto& keys=pipeKeyManifest;
#else
  const auto pins=tls->manifest(),keys=tls->key_manifest();
#endif
  unsigned mask=0;
  for(unsigned i=0;i<raft_identity::slots;++i){
   const auto& r=registry.records()[i];
   if(r.epoch&&!r.revoked&&r.active==genesis_pin(pins,i)&&
      registry.public_key(r.active)==genesis_pin(keys,i))mask|=1u<<i;
  }
  return mask;
 }
 raft_identity::Registry validated_identity_snapshot(const std::string& raw,int index)const{
  auto candidate=identity_from_snapshot(raw);auto cfg=membership_snapshot(raw,index);
  if(!candidate.extends(identities))throw std::runtime_error("Identity snapshot history rollback");
  if(static_cast<unsigned>(cfg[0]|cfg[1])&~(rotationMode?raft_identity::active_mask(candidate):fixed_mask(candidate)))throw std::runtime_error("Identity snapshot contains unauthorized voter");
  return candidate;
 }
#endif
 void configure(){
  db.exec("BEGIN IMMEDIATE");
  try{
   db.exec("CREATE TABLE IF NOT EXISTS native_raft_config(singleton INTEGER PRIMARY KEY CHECK(singleton=1),node_id INTEGER,peers INTEGER,base_port INTEGER);CREATE TABLE IF NOT EXISTS native_raft_state(singleton INTEGER PRIMARY KEY CHECK(singleton=1),data BLOB NOT NULL);CREATE TABLE IF NOT EXISTS native_raft_snapshot(singleton INTEGER PRIMARY KEY CHECK(singleton=1),base_index INTEGER NOT NULL,base_term INTEGER NOT NULL,base_state INTEGER NOT NULL,payload TEXT NOT NULL)");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   ensure_identity_completions(db);
#endif
   Statement q(db.db,"SELECT node_id,peers,base_port FROM native_raft_config");
   if(q.row()){
    if(q.number(0)!=id||q.number(2)!=port)throw std::runtime_error("Native Raft identity mismatch");
#if defined(RAFTDB_BROWSER)
    if(q.number(1)!=n){if(q.number(1)!=browser_initial_peers)throw std::runtime_error("Browser Raft identity mismatch");Statement upgrade(db.db,"UPDATE native_raft_config SET peers=?");upgrade.integer(1,n);upgrade.done();}
#else
    if(q.number(1)!=n)throw std::runtime_error("Native Raft identity mismatch");
#endif
   }
   else{if(db.scalar("SELECT COUNT(*) FROM temporal_transactions")!=0)throw std::runtime_error("Refusing nonempty application without Raft configuration");Statement s(db.db,"INSERT INTO native_raft_config VALUES(1,?,?,?)");s.integer(1,id);s.integer(2,n);s.integer(3,port);s.done();}
   db.exec("CREATE TABLE IF NOT EXISTS native_raft_transport(singleton INTEGER PRIMARY KEY CHECK(singleton=1),manifest TEXT NOT NULL)");
#if defined(RAFTDB_WASI_PIPE)
#if defined(RAFTDB_BROWSER)
   const std::string manifest="browser-local-v1";
#else
   const std::string manifest=
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
    "wasi-dynamic-v1:"+std::to_string(dynamic_initial_peers)+":"+pipeManifest;
#else
    "wasi-pipe:"+pipeManifest;
#endif
#endif
   bool secure=true;
#else
   const std::string manifest=
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
    "native-dynamic-v1:"+std::to_string(dynamic_initial_peers)+":"+tls->manifest();
#else
    tls?tls->manifest():"udp-lab";
#endif
   bool secure=bool(tls);
#endif
   Statement mode(db.db,"SELECT manifest FROM native_raft_transport WHERE singleton=1");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   const auto boundManifest=std::string(rotationMode?"identity-rotation-v1:":"identity-experiment-v3:")+raft_pipe::hex(expected_cluster.data(),expected_cluster.size())+":"+manifest+
#if defined(RAFTDB_WASI_PIPE)
    ":"+pipeKeyManifest;
#else
    ":"+tls->key_manifest();
#endif
#if defined(RAFTDB_WASI_PIPE)
   identities=identity_genesis(pipeManifest,pipeKeyManifest,dynamic_initial_peers,rotationMode);
#else
   identities=identity_genesis(tls->manifest(),tls->key_manifest(),dynamic_initial_peers,rotationMode);
#endif
   emptyGenesisSlots=127u&~raft_identity::active_mask(identities);
   if(emptyGenesisSlots){
#if defined(RAFTDB_WASI_PIPE)
    genesisBinding=raft_identity::genesis_binding(dynamic_initial_peers,pipeManifest,pipeKeyManifest);
#else
    genesisBinding=raft_identity::genesis_binding(dynamic_initial_peers,tls->manifest(),tls->key_manifest());
#endif
   }
#else
   const auto& boundManifest=manifest;
#endif
   if(mode.row()){if(mode.str(0)!=boundManifest)throw std::runtime_error("Native transport mode or peer pin mismatch");}
   else {
    // Pre-transport-manifest journals originated in the UDP-only lab.
    if(secure&&db.scalar("SELECT COUNT(*) FROM native_raft_state")!=0)throw std::runtime_error("Explicit migration required for existing UDP database");
    Statement w(db.db,"INSERT INTO native_raft_transport VALUES(1,?)");w.text(1,boundManifest);w.done();
   }
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP) && !defined(RAFTDB_BROWSER)
   db.exec("CREATE TABLE IF NOT EXISTS native_raft_identity(singleton INTEGER PRIMARY KEY CHECK(singleton=1),token TEXT NOT NULL)");
   const auto journalCount=db.scalar("SELECT COUNT(*) FROM native_raft_state");
   Statement identity(db.db,"SELECT token FROM native_raft_identity WHERE singleton=1");
   bool bound=identity.row();
   if(dynamic_identity_mode=="resume"){
    if(!bound||identity.str(0)!=dynamic_identity_token||journalCount!=1)throw std::runtime_error("Identity fence: missing journal or database token mismatch");
   }else{
    if(bound||(dynamic_identity_mode=="new"?journalCount!=0:journalCount!=1))throw std::runtime_error("Identity fence: enrollment does not match journal state");
    Statement bind(db.db,"INSERT INTO native_raft_identity VALUES(1,?)");bind.text(1,dynamic_identity_token);bind.done();
   }
#endif
   db.exec("COMMIT");
  }catch(...){db.exec("ROLLBACK");throw;}
 }
 void recover(){
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#if defined(RAFTDB_WASI_PIPE)
  identities=identity_genesis(pipeManifest,pipeKeyManifest,dynamic_initial_peers,rotationMode);
#else
  identities=identity_genesis(tls->manifest(),tls->key_manifest(),dynamic_initial_peers,rotationMode);
#endif
#endif
  std::vector<unsigned char> data;
  {Statement s(db.db,"SELECT data FROM native_raft_state WHERE singleton=1");if(s.row()){const auto* p=static_cast<const unsigned char*>(sqlite3_column_blob(s.s,0));int n=sqlite3_column_bytes(s.s,0);if(n<=0||n>state_capacity())throw std::runtime_error("Invalid Raft state size");data.assign(p,p+n);}}
  if(data.empty()&&db.scalar("SELECT COUNT(*) FROM local_receipts")!=0)throw std::runtime_error("Missing Raft journal");
  initializing=!data.empty();init(id,n,static_cast<int>(0x9e3779b9u*(id+1)));initializing=false;
  if(!data.empty()){
   std::memcpy(reinterpret_cast<void*>(state_ptr()),data.data(),data.size());if(!restore(now(),static_cast<int>(data.size())))throw std::runtime_error("Invalid native Raft state");
   int base=get(16,0);
   {Statement s(db.db,"SELECT base_index,base_term,base_state,payload FROM native_raft_snapshot WHERE singleton=1");
    if(s.row()){snapshot={static_cast<int>(s.number(0)),static_cast<int>(s.number(1)),static_cast<int>(s.number(2)),s.str(3)};
     if(!base||snapshot.index!=base||snapshot.term!=get(11,base)||snapshot.state!=get(7,0))throw std::runtime_error("Durable snapshot boundary mismatch");
     snapshot_header(db,snapshot);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
     identities=validated_identity_snapshot(snapshot.bytes,snapshot.index);
     db.exec("BEGIN IMMEDIATE");
     try{restore_identity_completions(db,snapshot);db.exec("COMMIT");}
     catch(...){db.exec("ROLLBACK");throw;}
#endif
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
    auto cfg=membership_snapshot(snapshot.bytes,snapshot.index);if(cfg[0]!=get(26,0)||cfg[1]!=get(27,0)||cfg[2]!=get(28,0))throw std::runtime_error("Snapshot membership mismatch");
#endif
    }else if(base)throw std::runtime_error("Missing compacted snapshot");
   }
   if(db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")>get(5,0))throw std::runtime_error("Application ahead of committed Raft state");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(db.scalar("SELECT COALESCE(MAX(proposal_index),0) FROM identity_operation_completions")>get(5,0))
    throw std::runtime_error("Identity completion ahead of committed Raft state");
#endif
   // Application tables and the installed base are committed together.
   // Preserve later applied receipts and replay the retained committed suffix.
   replay();
  }
 }
};
static NodeHost* node=nullptr;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
// Publish only durable consensus state to the transport.
static void publish_hard_state(){
 auto& c=*node;if(c.identityRecovery)return;
 int term=get(2,0),vote=get(3,0),commit=get(5,0);
 if(c.hardTerm==term&&c.hardVote==vote&&c.hardCommit==commit)return;
#if defined(RAFTDB_WASI_PIPE)
 std::cout<<"@identity-hard-state "<<nlohmann::json{{"term",term},{"vote",vote},{"commit",commit}}.dump()<<"\n"<<std::flush;
#else
 try{
  if(!c.securityFence)throw std::runtime_error("Hard-state floor unavailable");
  c.securityFence->observe_hard_state(term,vote,commit);
 }catch(...){c.tls->publish_policy(0);c.fatal=true;throw;}
#endif
 c.hardTerm=term;c.hardVote=vote;c.hardCommit=commit;
}
static void publish_identity_transport(){
 auto& c=*node;if(c.identityRecovery)return;
 unsigned fixed=c.fixed_mask(c.identities),allowed=c.rotationMode?raft_identity::active_mask(c.identities):fixed;
 auto view=raft_identity::rotation_view(c.identities,c.id,c.localCertificate,c.localPublicKey,
  static_cast<unsigned>(get(20,0)),static_cast<unsigned>(get(21,0)),static_cast<unsigned>(get(18,0)),static_cast<unsigned>(get(19,0)));
 if(c.rotationMode){
  c.localEnabled=view.localEnabled;
  const auto localSlot=1u<<c.id;
  const unsigned voters=get(18,0)|get(19,0)|get(20,0)|get(21,0);
  c.catchupOnly=view.catchupOnly||((c.emptyGenesisSlots&localSlot)&&!(voters&localSlot));
 }
 else {c.localEnabled=(fixed&(1u<<c.id))!=0;c.catchupOnly=false;}
 std::array<std::uint64_t,7> epochs{};
 std::array<std::string,7> committedCertificates{},committedKeys{};
 for(unsigned i=0;i<raft_identity::slots;++i){
  const auto& r=c.identities.records()[i];epochs[i]=r.epoch;
  if(c.rotationMode){
   committedCertificates[i]=raft_pipe::hex(r.active.data(),32);
   committedKeys[i]=raft_pipe::hex(c.identities.public_key(r.active).data(),32);
  }
 }
 if(static_cast<unsigned>(get(20,0)|get(21,0))&~allowed){
#if !defined(RAFTDB_WASI_PIPE)
  c.tls->publish_policy(0);
#endif
  c.fatal=true;throw std::runtime_error("Committed membership contains unauthorized identity");
 }
#if defined(RAFTDB_WASI_PIPE)
 nlohmann::json values=nlohmann::json::array();for(auto epoch:epochs)values.push_back(std::to_string(epoch));
 nlohmann::json policy={{"allowed",allowed},{"configIndex",get(23,0)},{"epochs",values}};
 if(c.rotationMode){
  policy["certificates"]=nlohmann::json::array();policy["keys"]=nlohmann::json::array();
  for(unsigned i=0;i<raft_identity::slots;++i){
   policy["certificates"].push_back(raft_pipe::hex(view.certificates[i].data(),32));
   policy["keys"].push_back(raft_pipe::hex(view.keys[i].data(),32));
  }
  policy["localEnabled"]=c.localEnabled;
  // Do not persist the local staged-key catch-up override as committed.
  policy["committedCertificates"]=committedCertificates;
  policy["committedKeys"]=committedKeys;
 }
 std::cout<<"@identity-policy "<<policy.dump()<<"\n"<<std::flush;
#else
 try{
  if(!c.securityFence)throw std::runtime_error("Security floor unavailable");
  c.securityFence->observe_security_floor(epochs,get(23,0),allowed,committedCertificates,committedKeys);
  if(c.rotationMode)c.tls->publish_credentials(c.localEnabled?allowed:0,
   std::vector<raft_identity::Pin>(view.certificates.begin(),view.certificates.end()),
   std::vector<raft_identity::Pin>(view.keys.begin(),view.keys.end()));
  else c.tls->publish_policy(allowed);
 }catch(...){c.tls->publish_policy(0);c.fatal=true;throw;}
#endif
 c.publishedConfig=get(23,0);c.fixedAllowed=fixed;c.activeAllowed=allowed;
}
#endif
static int field(const void* bytes,int i){int v;std::memcpy(&v,static_cast<const unsigned char*>(bytes)+i*4,4);return v;}
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
static bool allow_inbound(int kind,int from,int term){
 if(!node->rotationMode)return true;
 const unsigned voters=get(18,0)|get(19,0)|get(20,0)|get(21,0);
 if(!raft_identity::admitted_learner_frame(node->emptyGenesisSlots,voters,kind,from,term,get(2,0)))return false;
 return raft_identity::catchup_inbound(node->localEnabled,node->catchupOnly,kind,from,static_cast<unsigned>(get(20,0)|get(21,0)));
}
static bool allow_outbound(int kind,int to){
 if(!node->rotationMode)return true;
 return raft_identity::catchup_outbound(node->localEnabled,node->catchupOnly,kind,to,static_cast<unsigned>(get(20,0)|get(21,0)));
}
static bool allow_tick(){return !node->rotationMode||(node->localEnabled&&!node->catchupOnly);}
#endif
extern "C" void host_send(const void* bytes,int len){
 if(!node||len!=FRAME||field(bytes,1)!=node->id)throw std::runtime_error("Invalid outgoing Raft frame");
 int to=field(bytes,2);if(to<0||to>=node->n||to==node->id)throw std::runtime_error("Invalid outgoing peer");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(!allow_outbound(field(bytes,0),to))return;
#endif
 #if defined(RAFTDB_BROWSER)
 browser_send(bytes,len);
 #elif defined(RAFTDB_WASI_PIPE)
 std::cout<<"@send "<<raft_pipe::hex(static_cast<const unsigned char*>(bytes),len)<<"\n"<<std::flush;
 #else
 if(node->tls){node->tls->send(bytes,len,to);return;}
 sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(node->port+to);
 auto rc=sendto(node->fd,bytes,len,0,reinterpret_cast<sockaddr*>(&a),sizeof a);
 if(rc<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=ENOBUFS&&errno!=EINTR)throw std::runtime_error("Loopback send failed");
 #endif
}
extern "C" void host_persist(const void* bytes,int len){
 if(node->initializing)return;
 auto& c=*node;
 try{
  if(len<=0||len>state_capacity())throw std::runtime_error("Invalid journal size");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  auto installedIdentities=c.identities;
  if(c.snapshotDirty&&c.installPending)installedIdentities=c.validated_identity_snapshot(c.snapshot.bytes,c.snapshot.index);
#endif
  c.db.exec("BEGIN IMMEDIATE");
  try{
   if(c.snapshotDirty){
    if(c.snapshot.index!=get(16,0)||c.snapshot.term!=get(11,get(16,0)))throw std::runtime_error("Snapshot/raft boundary mismatch");
    if(c.installPending){
     c.materializedReads.clear();
     install_application(c.db,c.snapshot);
    }
    Statement snap(c.db.db,"INSERT INTO native_raft_snapshot VALUES(1,?,?,?,?) ON CONFLICT(singleton) DO UPDATE SET base_index=excluded.base_index,base_term=excluded.base_term,base_state=excluded.base_state,payload=excluded.payload");
    snap.integer(1,c.snapshot.index);snap.integer(2,c.snapshot.term);snap.integer(3,c.snapshot.state);snap.text(4,c.snapshot.bytes);snap.done();
   }
   Statement s(c.db.db,"INSERT INTO native_raft_state VALUES(1,?) ON CONFLICT(singleton) DO UPDATE SET data=excluded.data");
   s.check(sqlite3_bind_blob(s.s,1,bytes,len,SQLITE_TRANSIENT));s.done();
   c.db.exec("COMMIT");
  }catch(...){try{c.db.exec("ROLLBACK");}catch(...){}throw;}
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  publish_hard_state();
  c.identities=installedIdentities;
  if(c.snapshotDirty&&c.installPending)publish_identity_transport();
#endif
  c.snapshotDirty=false;c.installPending=false;
 }catch(...){c.fatal=true;throw;}
}
static std::string receipt(int request){
 Statement s(node->db.db,"SELECT command FROM local_receipts WHERE request_id=?");s.integer(1,request);return s.row()?s.str(0):"";
}
extern "C" int host_seen(int request){return !receipt(request).empty();}
extern "C" void host_mark(int){} // the application receipt is written atomically with the mutation
extern "C" int host_snapshot_create(int index,int term,int state){
 auto& c=*node;
 try{
  Snapshot next=capture(c.db,index,term,state);
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  auto payload=nlohmann::json::parse(next.bytes);payload["membership"]={get(20,0),get(21,0),get(23,0)};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  payload["identityRegistry"]=c.identities.snapshot();
  append_identity_completions(c.db,payload);
#endif
  next.bytes=payload.dump();
#endif
  if(next.bytes.size()>SNAPSHOT_LIMIT)return 0;
  snapshot_header(c.db,next);
  c.snapshot=std::move(next);c.snapshotDirty=true;c.installPending=false;return 1;
 }catch(...){c.fatal=true;throw;}
}
extern "C" int host_snapshot_size(){return static_cast<int>(node->snapshot.bytes.size());}
extern "C" void host_snapshot_read(int offset,void* out,int len){
 auto& s=node->snapshot.bytes;if(offset<0||len<0||static_cast<std::size_t>(offset)+len>s.size())throw std::runtime_error("Snapshot read out of bounds");
 std::memcpy(out,s.data()+offset,len);
}
extern "C" int host_snapshot_receive(int sender,int leaderTerm,int index,int term,int state,int offset,int total,const void* bytes,int len){
 auto& c=*node;auto& p=c.stage;
 if(total<=0||total>SNAPSHOT_LIMIT||offset<0||len<=0||len>PAYLOAD_BYTES||offset>total-len)return -1;
 if(p.sender!=sender||p.leaderTerm!=leaderTerm||p.index!=index||p.term!=term||p.state!=state||p.total!=total){
  if(offset!=0)return 0;
  p=Stage{sender,leaderTerm,index,term,state,total,{}};
  p.bytes.reserve(total);
 }
 if(offset!=static_cast<int>(p.bytes.size()))return static_cast<int>(p.bytes.size());
 p.bytes.append(static_cast<const char*>(bytes),len);
 if(static_cast<int>(p.bytes.size())!=total)return static_cast<int>(p.bytes.size());
 Snapshot next{index,term,state,std::move(p.bytes)};p=Stage{};
 try{snapshot_header(c.db,next);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 c.validated_identity_snapshot(next.bytes,next.index);
 verify_identity_completion_prefix(c.db,next);
#endif
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 membership_snapshot(next.bytes,next.index);
#endif
 }catch(...){return -1;}
 // Do not install here: Raft updates base/commit next, then invokes persist.
 // Persist atomically installs application, snapshot and new Raft journal.
 c.snapshot=std::move(next);c.snapshotDirty=true;c.installPending=true;
 return total;
}
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
extern "C" int host_snapshot_membership(int field){return membership_snapshot(node->snapshot.bytes,node->snapshot.index).at(field);}
#endif
// A zero index validates a submission. Only an applied Raft entry supplies a revision.
static void process_raft_command(Db& db,int request,const std::string& raw,int revision=0){
 native_query::require(!raw.empty()&&raw.size()<PAYLOAD_BYTES,"Command size invalid");
 const auto body=native_query::parse(raw);
 const auto& op=body.at("op");
 if(op=="workflow"){
  if(revision)workflow_replication::apply(db,request,revision,raw);
  else workflow_replication::parse(db,raw);
 }else if(op=="activity"){
  if(revision)workflow_replication::apply_activity(db,request,revision,raw);
  else workflow_replication::parse_activity(db,raw);
 }else{
  auto command=parse_decoded_command(db,request,raw,true,body);
  if(revision){
   command.forcedRevision=revision;
   mutate(db,command,false);
   if(command.revision!=revision&&command.outcome=="rejected: idempotency key conflict")
    throw std::runtime_error("Replicated request conflict");
  }
 }
}
extern "C" void host_event(int kind,int who,int index,int value,int request){
#if defined(RAFTDB_BROWSER)
 browser_event(kind,who,index,value,request);
#endif
 if(kind==18)throw std::runtime_error("Raft invariant violation");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(kind==23){
  // Replay from the durable base snapshot, not from separately mutable state.
  // A structurally valid but stale transition is a deterministic no-op.
  raft_identity::Command bytes{};
  auto p=payload_ptr(index);
  if(!p||value<0||value>=128){node->fatal=true;throw std::runtime_error("Invalid committed identity event");}
  std::memcpy(bytes.data(),reinterpret_cast<const void*>(p),bytes.size());
  raft_identity::Change decoded{};
  if(!raft_identity::decode(bytes,decoded)){node->fatal=true;throw std::runtime_error("Malformed committed identity operation");}
  if(decoded.action==raft_identity::Action::enroll&&!(node->emptyGenesisSlots&(1u<<decoded.slot))){
   node->fatal=true;throw std::runtime_error("Enrollment entry targets a configured slot");
  }
  const auto& prior=node->identities.records()[decoded.slot];
  auto applied=node->identities;
  if(applied.apply(decoded,static_cast<unsigned>(value))){
   try{record_identity_completion(node->db,index,decoded,prior,raft_identity::replicates_completion(bytes));}
   catch(...){node->fatal=true;throw;}
   node->identities=std::move(applied);
   if(decoded.action==raft_identity::Action::enroll||decoded.action==raft_identity::Action::activate||decoded.action==raft_identity::Action::revoke)identity_reset_peer(static_cast<int>(decoded.slot));
   publish_identity_transport();
  }
  return;
 }
 if(kind==10&&node->publishedConfig!=get(23,0))publish_identity_transport();
#endif
 if(kind!=10||request==0)return;
 const auto* p=reinterpret_cast<const char*>(payload_ptr(index));if(!p)throw std::runtime_error("Missing committed command");
 std::size_t len=0;while(len<PAYLOAD_BYTES&&p[len])++len;if(len==0||len>=PAYLOAD_BYTES)throw std::runtime_error("Invalid committed command");
 process_raft_command(node->db,request,std::string(p,len),index);
}
#if !defined(RAFTDB_WASI_PIPE)
static void receive_frames(){
 if(node->tls){NativeTlsTransport::Frame frame{};for(int i=0;i<256&&node->tls->receive(frame);++i){
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(!allow_inbound(field(frame.data(),0),field(frame.data(),1),field(frame.data(),3)))continue;
#endif
 std::memcpy(reinterpret_cast<void*>(inbox_ptr()),frame.data(),FRAME);deliver(node->now(),FRAME);}return;}
 for(int i=0;i<256;++i){
  std::array<unsigned char,FRAME+1> frame{};sockaddr_in a{};socklen_t n=sizeof a;
  auto size=recvfrom(node->fd,frame.data(),frame.size(),0,reinterpret_cast<sockaddr*>(&a),&n);
  if(size<0){if(errno==EAGAIN||errno==EWOULDBLOCK)return;if(errno==EINTR)continue;throw std::runtime_error("Loopback receive failed");}
  if(size!=FRAME||a.sin_family!=AF_INET||a.sin_addr.s_addr!=htonl(INADDR_LOOPBACK))continue;
  int from=field(frame.data(),1),to=field(frame.data(),2);
  if(from<0||from>=node->n||from==node->id||to!=node->id||ntohs(a.sin_port)!=node->port+from)continue;
  std::memcpy(reinterpret_cast<void*>(inbox_ptr()),frame.data(),FRAME);deliver(node->now(),FRAME);
 }
}
#endif
// Shared secured operation protocol. The TLS/JWT host supplies a verified
// actor, never a caller-provided identity. Both native and WASI execute
// authorization, quorum fences and data queries in the database process.
struct ClientOperation {int id,term;bool reading;std::string actor;native_query::J body;};
using ClientJson=native_query::J;
static ClientJson client_result(int status,ClientJson body){return {{"status",status},{"body",std::move(body)}};}
static ClientJson client_error(int status,const char* msg){return client_result(status,ClientJson{{"error",msg}});}
static ClientJson client_materialized_view(const ClientJson& request,const native_query::Context& context,
                                           const native_domain::Policy& policy){
 using J=ClientJson;
 const std::string relation="MaterializedView";
 const auto name=native_domain::sec_name(request.at("view"));
 native_query::require(context.from<context.to,"Invalid materialized view interval");
 auto rows=native_domain::facts(node->db,relation,context.revision,context.from,context.to,name);
 native_query::require(rows.size()==1&&rows.front().from<=context.from&&rows.front().to>=context.to,
                       "Materialized view unavailable throughout query interval");
 const auto& source=rows.front().value;
 auto definition=policy.read(relation,source,true);
 const bool sql=source.contains("select");
 native_query::require(sql!=source.contains("plan")&&definition.contains(sql?"select":"plan")&&
                       (!sql||!source.contains("params")||definition.contains("params")),
                       "Materialized view unavailable");

 // The current policy must come from a fresh quorum fence. The effective
 // identity and rules, chosen definition and data time all scope reuse.
 auto key=J::array({name,context.revision,context.snapshot,context.from,context.to==INF?J():J(context.to),
                    definition,policy.read_context()}).dump();
 auto& cache=node->materializedReads;
 const auto* cached=cache.find(key);
 J result;
 if(cached)result=J::parse(*cached);
 else{
  auto plan=sql
    ?native_select::compile(definition.at("select").get<std::string>(),definition.value("params",J::array()))
    :definition.at("plan");
  result=native_query::query(node->db,context.revision,context.from,context.to,context.snapshot,plan.dump(),
    [&](const std::string& table,const J& row){return policy.read(table,row,true);});
  cache.store(std::move(key),result.dump());
 }
 result["view"]=name;
 result["cacheHit"]=cached!=nullptr;
 return client_result(200,std::move(result));
}
static int client_id(){
 auto& n=*node;
 if(!n.nextClient){I max=1000000000+n.id-8;Statement s(n.db.db,"SELECT COALESCE(MAX(request_id),0) FROM local_receipts WHERE request_id>=1000000000 AND request_id%8=?");s.integer(1,n.id);if(s.row())max=std::max(max,s.number(0));for(int k=get(16,0)+1;k<=get(4,0);++k){I id=get(13,k);if(id>=1000000000&&id%8==n.id)max=std::max(max,id);}n.nextClient=max+8;}
 if(n.nextClient>2147483646)throw std::runtime_error("Client ID exhaustion");int id=int(n.nextClient);n.nextClient+=8;return id;
}
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
static int voter_count(int mask){int count=0;while(mask){count+=mask&1;mask>>=1;}return count;}
static ClientJson membership_status(){
 using J=ClientJson;J match=J::array();for(int i=0;i<node->n;++i)match.push_back(get(14,i));
 J result={{"id",node->id},{"voting",get(29,0)!=0},{"voters",get(18,0)},{"jointVoters",get(19,0)},{"committedVoters",get(20,0)},{"committedJoint",get(21,0)},{"configIndex",get(22,0)},{"committedConfigIndex",get(23,0)},{"match",match},{"last",get(4,0)},{"commit",get(5,0)},{"bootstrap",dynamic_initial_peers},{"slots",node->n}};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 J identities=J::array();unsigned slot=0;
 for(const auto& record:node->identities.records()){
  identities.push_back(J{{"slot",slot++},{"epoch",std::to_string(record.epoch)},
   {"activeFingerprint",raft_pipe::hex(record.active.data(),record.active.size())},
   {"stagedFingerprint",raft_pipe::hex(record.staged.data(),record.staged.size())},
   {"activePublicKeyFingerprint",raft_pipe::hex(node->identities.public_key(record.active).data(),32)},
   {"stagedPublicKeyFingerprint",raft_pipe::hex(node->identities.public_key(record.staged).data(),32)},
   {"revoked",record.revoked}});
 }
 const auto& cluster=node->identities.cluster();
 result["identityRegistry"]={{"clusterId",raft_pipe::hex(cluster.data(),cluster.size())},
  {"records",std::move(identities)},{"appliedIndex",get(6,0)},
  {"transportEnforced",true},{"fixedPinPolicyEnforced",!node->rotationMode},
  {"transportPolicy",node->rotationMode?"committed-credentials":"genesis-pins"},
  {"clusterTlsBinding",true},{"localSecurityFloor",true},{"localHardStateFloor",true},
  {"fixedAllowedMask",node->fixedAllowed},{"activeAllowedMask",node->activeAllowed},
  {"rotationExperiment",node->rotationMode},{"emptyGenesisMask",node->emptyGenesisSlots},
  {"localCredentialEnabled",node->localEnabled},{"catchupOnly",node->catchupOnly},{"experimental",true}};
#endif
 return result;
}
// A membership operation uses a replicated security fence, not caller roles
// or transport claims. The expected config is a compare-and-set precondition.
// The durable fence records intent; only the Raft configuration log records
// acceptance and commitment. A 202 is not a completion receipt.
static bool membership_request(const ClientJson& b){
 auto op=b.at("op").get<std::string>();
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(op=="identityOperationStatus")return true;
#endif
 return op=="membershipStatus"||op=="membershipPropose";
}
static ClientJson membership_intent(const ClientJson& b){
 using J=ClientJson;auto op=b.at("op").get<std::string>();
 if(op=="membershipStatus"){native_query::require(b.size()==1,"Unexpected membership status fields");return J{{"op",op}};}
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(op=="identityOperationStatus"){
  native_query::require(b.size()==2,"Unexpected identity status fields");
  return J{{"op",op},{"proposalIndex",native_query::count(b.at("proposalIndex"),2,2147483646)}};
 }
#endif
 native_query::require(b.size()==4,"Expected targetMask, expectedMask and expectedConfigIndex");
 int target=native_query::count(b.at("targetMask"),1,127),old=native_query::count(b.at("expectedMask"),1,127);
 int index=native_query::count(b.at("expectedConfigIndex"),0,2147483646);
 native_query::require(voter_count(target)>=3&&voter_count(old)>=3&&voter_count(target^old)==1,"Invalid membership transition");
 return {{"op",op},{"targetMask",target},{"expectedMask",old},{"expectedConfigIndex",index}};
}
#endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
static bool identity_proof_request(const ClientJson& b){
 auto op=b.at("op").get<std::string>();return op=="identityChallenge"||op=="identityVerify"||op=="identityStage"||op=="identityEnroll"||op=="identityCancelStage"||op=="identityRetire"||op=="identityActivate";
}
static std::vector<unsigned char> identity_bytes(const ClientJson& j,std::size_t limit){
 auto text=j.get<std::string>();
 if(text.empty()||text.size()%2||text.size()/2>limit)throw std::runtime_error("Invalid proof input length");
 std::vector<unsigned char> result(text.size()/2);
 for(std::size_t i=0;i<result.size();++i){
  int a=raft_pipe::nibble(text[2*i]),b=raft_pipe::nibble(text[2*i+1]);
  if(a<0||b<0)throw std::runtime_error("Invalid proof input hex");
  result[i]=static_cast<unsigned char>(16*a+b);
 }
 return result;
}
static ClientJson identity_proof_intent(const ClientJson& b){
 using namespace raft_identity;
 auto op=b.at("op").get<std::string>();
 if(op=="identityChallenge"||op=="identityCancelStage"||op=="identityRetire"||op=="identityActivate"){
  native_query::require(b.size()==(op=="identityChallenge"?5:4),"Invalid credential intent fields");
  admin_slot(b.at("slot"));
  admin_epoch(b.at("expectedEpoch"));
  if(op=="identityChallenge"){
   admin_proof_action(b.at("action"));
   identity_pin(b.at("certificateFingerprint").get<std::string>());
  }else{
   identity_pin(b.at(op=="identityRetire"?"activeFingerprint":"stagedFingerprint").get<std::string>());
  }
  return b;
 }
 native_query::require((op=="identityVerify"&&b.size()==4)||((op=="identityStage"||op=="identityEnroll")&&b.size()==8),"Invalid proof fields");
 identity_bytes(b.at("certificateDer"),16384);identity_bytes(b.at("signature"),8192);
 ClientJson result={{"op",op},{"nonce",b.at("nonce")}};
 if(op=="identityStage"||op=="identityEnroll"){
  admin_slot(b.at("slot"));
  admin_epoch(b.at("expectedEpoch"));
  identity_pin(b.at("certificateFingerprint").get<std::string>());
  identity_pin(b.at("publicKeyFingerprint").get<std::string>());
  for(const char* field:{"slot","expectedEpoch","certificateFingerprint","publicKeyFingerprint"})result[field]=b.at(field);
 }
 return result;
}
// Commit only the credential operation named by the fresh authorization receipt.
static ClientJson identity_proof_propose(const std::string& actor,const std::string& nonce,int rev,int term,const raft_identity::Change& change){
 using namespace raft_identity;using J=ClientJson;
 if(get(1,0)!=2||get(2,0)!=term||get(4,0)!=rev||get(5,0)!=rev||get(6,0)!=rev||get(19,0)||get(21,0))return client_error(409,"Authorization fence superseded");
 const bool enrolling=change.action==Action::enroll;
 if(enrolling){
  if(!node->rotationMode||!(node->emptyGenesisSlots&(1u<<change.slot)))return client_error(409,"Enrollment requires an empty genesis slot");
 }else if(change.action!=Action::stage)return client_error(409,"Unsupported credential proof proposal");
 Statement s(node->db.db,"SELECT r.command,r.outcome,t.recorded_at FROM local_receipts r JOIN temporal_transactions t ON t.tx=r.log_index WHERE r.log_index=?");
 s.integer(1,rev);if(!s.row()||s.str(1)!="applied")return client_error(403,"Authorization receipt unavailable");
 auto record=J::parse(s.str(0));auto intent=record.at("identityIntent");
 J expected={{"op",enrolling?"identityEnroll":"identityStage"},{"nonce",nonce},{"slot",change.slot},{"expectedEpoch",std::to_string(change.expected)},
 {"certificateFingerprint",raft_pipe::hex(change.pin.data(),32)},{"publicKeyFingerprint",raft_pipe::hex(change.publicKey.data(),32)}};
 if(record.at("actor")!=actor||intent!=expected)return client_error(403,"Proof does not match authorized credential intent");
 native_domain::Policy policy(node->db,rev,s.number(2),actor);
 if(!policy.admin())return client_error(403,"Identity administration requires security-admin");
 auto copy=node->identities;Command bytes{};
 if(!copy.apply(change,static_cast<unsigned>(get(20,0)))||!encode(change,bytes))return client_error(409,"Credential transition not eligible");
 std::memcpy(reinterpret_cast<void*>(command_ptr()),bytes.data(),bytes.size());
 int index=identity_propose(int(bytes.size()));
 if(!index)return client_error(409,"Identity proposal rejected");
 return client_result(202,J{{"accepted",true},{"committed",false},{"admissionEnabled",false},{"proposalIndex",index},{"authorizationRevision",rev},{"slot",change.slot},{"certificateFingerprint",expected.at("certificateFingerprint")}});
}
// Cancelling an inert stage does not change the active certificate or voter
// identity. The retired candidate remains in the historical key registry.
static ClientJson identity_cancel_stage(const ClientJson& b,int rev){
 using namespace raft_identity;using J=ClientJson;
 if(get(19,0)||get(21,0))return client_error(409,"Membership transition in progress");
 auto slot=admin_slot(b.at("slot"));
 const auto& record=node->identities.records()[slot];
 auto epoch=admin_epoch(b.at("expectedEpoch"));
 bool retire=b.at("op")=="identityRetire",activate=b.at("op")=="identityActivate";
 if(activate&&!node->rotationMode)return client_error(409,"Rotation experiment disabled");
 auto expected=identity_pin(b.at(retire?"activeFingerprint":"stagedFingerprint").get<std::string>());
 if(record.epoch!=epoch||(retire?record.active:record.staged)!=expected)return client_error(409,"Credential changed");
 if((retire||activate)&&(get(20,0)&(1<<slot)))return client_error(409,"Remove voter through committed joint consensus first");
 raft_identity::Change change{slot,epoch,retire?Action::revoke:activate?Action::activate:Action::cancel,activate?expected:Pin{},{}};auto copy=node->identities;Command bytes{};
 if(!copy.apply(change,static_cast<unsigned>(get(20,0)))||!encode(change,bytes))return client_error(409,"Credential operation rejected");
 std::memcpy(reinterpret_cast<void*>(command_ptr()),bytes.data(),bytes.size());
 int index=identity_propose(int(bytes.size()));
 if(!index)return client_error(409,"Identity proposal rejected");
 return client_result(202,J{{"accepted",true},{"committed",false},{"admissionEnabled",false},{"proposalIndex",index},{"authorizationRevision",rev},{"slot",slot}});
}
#if !defined(RAFTDB_WASI_PIPE)
static ClientJson identity_proof_finish(const std::string& actor,const ClientJson& b,int rev,int term){
 if(!node->enrollmentProofs)return client_error(503,"Proof service unavailable");
 auto result=node->enrollmentProofs->execute(actor,b,node->identities,static_cast<unsigned>(get(20,0)),get(19,0)||get(21,0),rev);
 if(result.propose&&result.status==200)return identity_proof_propose(actor,b.at("nonce").get<std::string>(),rev,term,result.change);
 return client_result(result.status,std::move(result.body));
}
#else
static ClientJson identity_stage_bridge(const ClientJson& j){
 auto rev=node->proofStageRevision,term=node->proofStageTerm;
 auto actor=std::move(node->proofStageActor),nonce=std::move(node->proofStageNonce);
 node->proofStageRevision=node->proofStageTerm=0;
 try{
  if(!rev||j.at("revision")!=rev||j.at("term")!=term||j.at("actor")!=actor||j.at("nonce")!=nonce)return client_error(403,"Stage ticket unavailable");
  auto raw=identity_bytes(j.at("command"),raft_identity::Command{}.size());
  raft_identity::Command bytes{};if(raw.size()!=bytes.size())return client_error(400,"Invalid stage command");
  std::memcpy(bytes.data(),raw.data(),bytes.size());raft_identity::Change change{};
  if(!raft_identity::decode(bytes,change))return client_error(400,"Invalid stage command");
  return identity_proof_propose(actor,nonce,rev,term,change);
 }catch(...){if(node->fatal)throw;return client_error(400,"Invalid stage proposal");}
}
#endif
#endif
static ClientJson client_begin(const std::string& actor,ClientJson b,I ts,std::vector<ClientOperation>& pending){
 using J=ClientJson;
 if(get(1,0)!=2||pending.size()>=8)return client_error(503,"Leader/quorum unavailable");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(!allow_tick())return client_error(503,"Local credential is not an active voter");
#endif
 try{
  native_domain::sec_name(J(actor));auto op=b.at("op").get<std::string>();
  const bool vaultLookup=native_vault::lookup(op);
  const bool catalogLookup=native_ontology::lookup(op);
  const bool schemaLookup=native_ontology_schema::lookup(op);
  const bool assertionLookup=native_ontology_assertions::lookup(op);
  const bool dependencyLookup=native_ontology_dependencies::lookup(op);
  const bool inferenceLookup=native_ontology_reasoning::lookup(op);
  const bool impactLookup=native_ontology_impact::lookup(op);
  const bool migrationLookup=native_ontology_migration::lookup(op);
  const bool validationLookup=native_ontology_validation::lookup(op);
  const bool workflowOperationLookup=secured_workflow::workflow_operation_registry::lookup(op);
  const bool workflowDraftValidation=op=="workflowDraftValidate";
  const bool memoryLookup=native_ontology_memory::lookup(op);
  const bool entityLookup=native_ontology_read::lookup(op);
  bool reading=op=="query"||op=="export"||catalogLookup||schemaLookup||assertionLookup||dependencyLookup||
               inferenceLookup||impactLookup||migrationLookup||validationLookup||workflowOperationLookup||workflowDraftValidation||memoryLookup||entityLookup||vaultLookup;
  if(b.contains("actor")||b.contains("ts")||b.contains("lc"))throw std::runtime_error("Reserved field");
  J cmd={{"actor",actor},{"ts",ts}};
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(identity_proof_request(b)){
   reading=true;cmd["op"]="secFence";cmd["identityIntent"]=identity_proof_intent(b);
  }else
#endif
  if(membership_request(b)){
   b=membership_intent(b);reading=true;cmd["op"]="secFence";cmd["membershipIntent"]=b;
  }else
#endif
  if(op=="workflowActionGet"){
   b=workflow_actions::lookup_body(b);reading=true;cmd["op"]="secFence";
  }else if(op=="workflowDraftValidate"||op=="workflowState"||op=="workflowTask"||op=="workflowDefinition"||op=="workflowDecisionExplain"||op=="workflowDecisionPreview"||op=="workflowDecisionCandidatePreview"||op=="workflowMigrationPreview"){
   secured_workflow::validate_lookup(b);reading=true;cmd["op"]="secFence";
  }else if(reading){
   cmd["op"]="secFence";
    if(vaultLookup)b=native_vault::lookup_body(b);
    else if(catalogLookup)b=native_ontology::lookup_body(b);
   else if(schemaLookup)b=native_ontology_schema::lookup_body(b);
   else if(assertionLookup)b=native_ontology_assertions::lookup_body(b);
   else if(dependencyLookup)b=native_ontology_dependencies::lookup_body(b);
   else if(inferenceLookup)b=native_ontology_reasoning::lookup_body(b);
   else if(impactLookup)b=native_ontology_impact::lookup_body(b);
   else if(migrationLookup)b=native_ontology_migration::lookup_body(b);
   else if(validationLookup)b=native_ontology_validation::lookup_body(b);
   else if(workflowOperationLookup)b=secured_workflow::workflow_operation_registry::lookup_body(b);
   else if(memoryLookup)b=native_ontology_memory::lookup_body(b);
   else if(entityLookup)b=native_ontology_read::lookup_body(b);
   else if(b.contains("view")){
    const bool snapshot=b.size()==4&&b.contains("at");
    const bool interval=b.size()==5&&b.contains("from")&&b.contains("to");
    if(op!="query"||!b.contains("revision")||(!snapshot&&!interval))
     throw std::runtime_error("View queries require an explicit revision and valid time");
    native_domain::sec_name(b.at("view"));
   }else if(b.contains("plan")==b.contains("select"))throw std::runtime_error("Choose plan or SELECT");
   if(b.contains("select"))b["plan"]=native_select::compile(b.at("select").get<std::string>(),b.value("params",J::array()));
  }else{

   bool supported=op=="secWrite"||op=="secIdentity"||op=="secPolicy"||op=="secConstraint"||
      native_ontology::mutation(op)||native_ontology_schema::mutation(op)||native_ontology_assertions::mutation(op)||
      native_ontology_dependencies::mutation(op)||native_ontology_migration::mutation(op)||native_ontology_memory::mutation(op)||
      native_ontology_graph_write::mutation(op)||native_ontology_assertion_import::mutation(op)||native_vault::mutation(op);
#if defined(RAFTDB_NATIVE_CLUSTER)
   supported=supported||secured_workflow::mutation(op)||workflow_actions::mutation(op);
#endif
   if(!supported)throw std::runtime_error("Unsupported operation");
   cmd=b;cmd["actor"]=actor;cmd["ts"]=ts;if(!cmd.contains("ik"))throw std::runtime_error("Idempotency key required");
   if(native_ontology_dependencies::mutation(op))cmd=native_ontology_dependencies::wire_command(cmd);
   else if(op=="ontologyMigrationPart")cmd["op"]=native_ontology_migration::wire_part;
   else if(op==native_ontology_assertion_import::part_op)cmd["op"]=native_ontology_assertion_import::wire_part;
#if defined(RAFTDB_NATIVE_CLUSTER)
   else if(workflow_actions::mutation(op))cmd=workflow_actions::wire_command(cmd);
#endif
  }

  auto raw=cmd.dump();int id=client_id();process_raft_command(node->db,id,raw);
  if(op=="ontologyGraphWrite"){
   const auto candidate=parse_command(node->db,id,raw,false);
   const auto& key=candidate.body.at("ik").get_ref<const std::string&>();
   Statement existing(node->db.db,"SELECT request_id,log_index,command,outcome FROM local_receipts "
    "WHERE json_extract(command,'$.actor')=? AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");
   existing.text(1,actor);existing.text(2,key);
   if(existing.row()){
    const int prior_request=static_cast<int>(existing.number(0));
    const I prior_revision=existing.number(1);
    const auto prior_command=existing.str(2),prior_outcome=existing.str(3);
    const auto prior=parse_command(node->db,prior_request,prior_command,false);
    if(native_domain::replay_key(prior.body)!=native_domain::replay_key(candidate.body))
     return client_result(409,J{{"requestId",id},{"revision",prior_revision},
                                {"outcome","rejected: idempotency key conflict"}});
    native_domain::Policy policy(node->db,native_domain::latest(node->db),native_domain::policy_time(node->db),actor);
    if(!native_ontology_graph_write::allowed(policy,candidate.body))return client_error(403,"Authorization denied");
    auto receipt=native_ontology_graph_write::receipt(node->db,candidate.body,actor,id,prior_revision,prior_outcome);
    return client_result(prior_outcome=="applied"?200:prior_outcome=="rejected: authorization denied"?403:409,
                         std::move(receipt));
   }
   for(int index=get(16,0)+1;index<=get(4,0);++index){
    const int prior_request=get(13,index);if(prior_request<=0)continue;
    const auto* payload=reinterpret_cast<const char*>(payload_ptr(index));if(!payload)continue;
    try{
     const auto prior=parse_command(node->db,prior_request,std::string(payload),false);
     if(!prior.body.contains("ik")||prior.body.value("actor",std::string())!=actor||prior.body.at("ik")!=key)continue;
     if(native_domain::replay_key(prior.body)!=native_domain::replay_key(candidate.body))
      return client_result(409,J{{"requestId",id},{"revision",0},
                                 {"outcome","rejected: idempotency key conflict"}});
     const int prior_term=get(11,index);
     if(prior_term!=get(2,0))return client_error(503,"Graph write with this idempotency key is awaiting quorum");
     if(std::none_of(pending.begin(),pending.end(),[&](const ClientOperation& item){return item.id==prior_request;}))
      pending.push_back({prior_request,prior_term,false,actor,candidate.body});
     return J{{"pending",prior_request}};
    }catch(...){if(node->fatal)throw;}
   }
  }

  std::memcpy(reinterpret_cast<void*>(command_ptr()),raw.data(),raw.size());
  int term=get(2,0);if(submit_command(id,int(raw.size()))!=id)return client_error(503,"Leader/quorum unavailable");
  pending.push_back({id,term,reading,actor,std::move(b)});return J{{"pending",id}};
 }catch(...){if(node->fatal)throw;return client_error(400,"Invalid secured operation");}
}
static ClientJson client_poll(int id,std::vector<ClientOperation>& pending,bool cancel=false){
 using J=ClientJson;
 auto it=std::find_if(pending.begin(),pending.end(),[&](const ClientOperation& p){return p.id==id;});
 if(it==pending.end())return client_error(503,"Request unavailable");
 if(cancel||get(1,0)!=2||get(2,0)!=it->term){pending.erase(it);return client_error(503,"Quorum unavailable; retry with same idempotency key");}
 Statement s(node->db.db,"SELECT r.log_index,r.outcome,t.recorded_at FROM local_receipts r JOIN temporal_transactions t ON t.tx=r.log_index WHERE r.request_id=?");s.integer(1,id);
 if(!s.row())return J{{"pending",id}};
 I rev=s.number(0),at=s.number(2);auto outcome=s.str(1);
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(identity_proof_request(it->body)){
  auto finish=[&](ClientJson result){pending.erase(it);return result;};
  if(outcome!="applied")return finish(client_error(403,"Authorization denied"));
  try{
   native_domain::Policy policy(node->db,rev,at,it->actor);
   if(!policy.admin())return finish(client_error(403,"Identity administration requires security-admin"));
   if(get(4,0)!=rev||get(5,0)!=rev||get(6,0)!=rev)return finish(client_error(409,"Authorization fence superseded"));
   if(it->body.at("op")=="identityCancelStage"||it->body.at("op")=="identityRetire"||it->body.at("op")=="identityActivate")return finish(identity_cancel_stage(it->body,int(rev)));
#if defined(RAFTDB_WASI_PIPE)
   if(it->body.at("op")=="identityStage"||it->body.at("op")=="identityEnroll"){
    node->proofStageRevision=int(rev);node->proofStageTerm=it->term;
    node->proofStageActor=it->actor;node->proofStageNonce=it->body.at("nonce").get<std::string>();
   }
   return finish(J{{"proofTicket",true},{"revision",rev},{"term",it->term},{"actor",it->actor},
    {"voters",get(20,0)},{"joint",bool(get(19,0)||get(21,0))},{"registry",node->identities.snapshot()}});
#else
   return finish(identity_proof_finish(it->actor,it->body,int(rev),it->term));
#endif
  }catch(...){if(node->fatal)throw;return finish(client_error(400,"Invalid identity proof operation"));}
 }
#endif
 if(membership_request(it->body)){
  auto finish=[&](ClientJson result){pending.erase(it);return result;};
  if(outcome!="applied")return finish(client_error(403,"Authorization denied"));
  try{
   native_domain::Policy policy(node->db,rev,at,it->actor);
   if(!policy.admin())return finish(client_error(403,"Membership administration requires security-admin"));
   // No intervening log append may separate the committed authorization
   // fence from the proposal. This also rejects concurrent revocations,
   // pending policy changes and competing membership requests.
   if(get(4,0)!=rev||get(5,0)!=rev||get(6,0)!=rev)return finish(client_error(409,"Authorization fence superseded; obtain fresh membership status"));
   auto b=it->body;auto op=b.at("op").get<std::string>();
   if(op=="membershipStatus")return finish(client_result(200,membership_status()));
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(op=="identityOperationStatus"){
    int proposal=b.at("proposalIndex").get<int>();
    Statement entry(node->db.db,"SELECT 1 FROM identity_operation_completions WHERE proposal_index=?");
    entry.integer(1,proposal);
    return finish(entry.row()?client_result(200,identity_authorization(node->db,proposal)):
     client_error(404,"No applied identity completion at this index"));
   }
#endif
   int target=b.at("targetMask").get<int>(),old=b.at("expectedMask").get<int>(),index=b.at("expectedConfigIndex").get<int>();
   if(get(20,0)!=old||get(23,0)!=index||get(19,0)||get(21,0)||get(22,0)!=index)return finish(client_error(409,"Membership configuration changed or transition in progress"));
   if(!(target&(1<<node->id)))return finish(client_error(409,"Serving leader removal is not supported"));
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(static_cast<unsigned>(target)&~node->activeAllowed)return finish(client_error(409,"Membership contains a retired or unauthorized credential"));
#endif
   for(int j=0;j<node->n;++j)if((target&~old&(1<<j))&&get(14,j)<rev)return J{{"pending",id}};
   int proposal=membership_propose(target);
   if(!proposal)return finish(client_error(409,"Membership proposal rejected"));
   return finish(client_result(202,J{{"accepted",true},{"committed",false},{"proposalIndex",proposal},{"authorizationRevision",rev},{"targetMask",target}}));
  }catch(...){if(node->fatal)throw;return finish(client_error(400,"Invalid membership operation"));}
 }
#endif
 auto p=std::move(*it);pending.erase(it);
 if(secured_workflow::mutation(p.body.at("op").get<std::string>())&&
    (outcome=="applied"||outcome.compare(0,9,"workflow-")==0))
  return client_result(outcome=="applied"?200:409,secured_workflow::receipt(node->db,p.actor,p.body));
#if defined(RAFTDB_NATIVE_CLUSTER)
 if(workflow_actions::mutation(p.body.at("op").get<std::string>())){
  if(outcome!="applied")return client_result(outcome=="rejected: authorization denied"?403:409,
    J{{"requestId",id},{"revision",rev},{"outcome",outcome}});
  return client_result(200,workflow_actions::receipt(node->db,p.body,p.actor));
 }
#endif

 if(native_ontology_assertion_import::mutation(p.body.at("op").get<std::string>())){
  const int status=outcome=="applied"?200:outcome=="rejected: authorization denied"?403:409;
  return client_result(status,native_ontology_assertion_import::receipt(node->db,p.body,p.actor,id,rev,outcome));
 }
 if(native_ontology_graph_write::mutation(p.body.at("op").get<std::string>())){
  const int status=outcome=="applied"?200:outcome=="rejected: authorization denied"?403:409;
  return client_result(status,native_ontology_graph_write::receipt(node->db,p.body,p.actor,id,rev,outcome));
 }

 if(outcome!="applied")return client_result(outcome=="rejected: authorization denied"?403:409,J{{"requestId",id},{"revision",rev},{"outcome",outcome}});
  if(p.body.at("op")=="vaultAccess")return client_result(200,native_vault::access_receipt(node->db,p.body,p.actor,rev));
  if(p.body.at("op")=="vaultAccessComplete")return client_result(200,native_vault::completion_receipt(node->db,p.body,rev));
 if(!p.reading){
  J receipt={{"requestId",id},{"revision",rev},{"outcome",outcome}};
  if(p.body.at("op")=="ontologyPublish")receipt["publicationRevision"]=native_ontology::publication_revision(node->db,p.body,rev);
  if(p.body.at("op")=="ontologySchemaApply")receipt["schemaRevision"]=native_ontology_schema::schema_revision(node->db,p.body,rev);
  if(p.body.at("op")=="ontologyMigrationApply")receipt["migrationRevision"]=native_ontology_migration::migration_revision(node->db,p.body,rev);
  if(native_ontology_memory::mutation(p.body.at("op").get<std::string>()))
   return client_result(200,native_ontology_memory::receipt(node->db,p.body,p.actor));
  return client_result(200,std::move(receipt));
 }
 try{
  native_domain::Policy policy(node->db,rev,at,p.actor);if(!policy.present())return client_error(403,"Authorization denied");
  auto& b=p.body;
   if(b.at("op")=="vaultEnvelopeGet"){
    if(get(4,0)!=rev||get(5,0)!=rev||get(6,0)!=rev)return client_error(409,"Vault authorization fence superseded");
    auto record=native_vault::provider_read(node->db,policy,p.actor,b,rev,at);
    if(record.is_null())return client_error(404,"Vault access unavailable");
    record["term"]=p.term;
    return client_result(200,std::move(record));
   }
   if(native_vault::lookup(b.at("op").get<std::string>())){
    if(b.contains("revision")&&!b.at("revision").is_number_integer())return client_error(400,"Invalid revision");
    const auto dataRev=b.value("revision",rev);
    if(dataRev<0||dataRev>rev)return client_error(400,"Unavailable revision");
    auto metadata=native_vault::read(node->db,policy,b,dataRev,b.value("at",at));
    return metadata.is_null()?client_error(404,"Vault version unavailable"):client_result(200,std::move(metadata));
   }
  if(native_ontology_memory::lookup(b.at("op").get<std::string>())){
   if(!native_ontology_memory::can_read(policy,b))return client_error(403,"Authorization denied");
   const auto revision=b.value("revision",rev);
   if(revision>rev)return client_error(400,"Unavailable revision");
   auto result=native_ontology_memory::read(node->db,b,policy,revision,b.value("at",at));
   return result.is_null()?client_error(404,"Memory record unavailable"):client_result(200,std::move(result));
  }
  if(native_ontology_read::lookup(b.at("op").get<std::string>())){
   if(!native_ontology_read::allowed(policy,b))return client_error(403,"Authorization denied");
   return client_result(200,native_ontology_read::read(node->db,policy,b,rev,at));
  }
  if(native_ontology_migration::lookup(b.at("op").get<std::string>())){
   if(!native_ontology_migration::allowed(policy,b))return client_error(403,"Authorization denied");
   const auto revision=b.value("revision",rev);
   if(revision>rev)return client_error(400,"Unavailable revision");
   auto result=native_ontology_migration::read(node->db,b,policy,p.actor,revision);
   return result.is_null()?client_error(404,"Ontology migration unavailable"):client_result(200,std::move(result));
  }
  if(native_ontology_impact::lookup(b.at("op").get<std::string>())){
   if(!native_ontology_impact::allowed(policy,b))return client_error(403,"Authorization denied");
   if(b.at("revision").get<I>()>rev)return client_error(400,"Unavailable revision");
   auto result=native_ontology_impact::read(node->db,b,p.actor,policy,rev);
   return result.is_null()?client_error(404,"Ontology impact unavailable"):client_result(200,std::move(result));
  }
  if(native_ontology_dependencies::lookup(b.at("op").get<std::string>())){
   if(!native_ontology_dependencies::allowed(policy,b))return client_error(403,"Authorization denied");
   const auto revision=b.value("revision",rev);
   if(revision>rev)return client_error(400,"Unavailable revision");
   auto result=native_ontology_dependencies::read(node->db,b,p.actor,policy,revision);
   return result.is_null()?client_error(404,"Ontology dependency unavailable"):client_result(200,std::move(result));
  }
  if(native_ontology_schema::lookup(b.at("op").get<std::string>())){
   if(!native_ontology_schema::allowed(policy,b))return client_error(403,"Authorization denied");
   const auto revision=b.value("revision",rev);
   if(revision>rev)return client_error(400,"Unavailable revision");
   auto result=native_ontology_schema::read(node->db,b,revision,at);
   return result.is_null()?client_error(404,"Ontology schema unavailable"):client_result(200,std::move(result));
  }
  if(native_ontology::lookup(b.at("op").get<std::string>())){
   if(!native_ontology::allowed(policy,b))return client_error(403,"Authorization denied");
   const auto revision=b.value("revision",rev);
   if(revision>rev)return client_error(400,"Unavailable revision");
   auto result=native_ontology::read(node->db,b,revision);
   return result.is_null()?client_error(404,"Ontology record unavailable"):client_result(200,std::move(result));
  }
  bool historical=b.contains("revision")||b.contains("at")||b.contains("from")||b.contains("to");
  if(b.contains("revision")&&!b.at("revision").is_number_integer())throw std::runtime_error("Invalid revision");
  I dataRev=b.contains("revision")?b.at("revision").get<I>():rev;if(dataRev<0||dataRev>rev)throw std::runtime_error("Unavailable revision");
  if(b.at("op")=="workflowOperations"){
   if(!secured_workflow::workflow_operation_registry::allowed_lookup(policy,b))
    return client_error(403,"Authorization denied");
   auto operations=secured_workflow::workflow_operation_registry::read(node->db,b,policy,dataRev,rev,historical);
   return operations.is_null()?client_error(404,"Workflow operation catalog unavailable"):
                               client_result(200,std::move(operations));
  }
  if(b.at("op")=="workflowDraftValidate"){
   bool authorizationDenied=false;
   auto result=secured_workflow::draft_validation(node->db,b,policy,dataRev,rev,historical,&authorizationDenied);
   if(authorizationDenied)return client_error(403,"Authorization denied");
   return result.is_null()?client_error(404,"Workflow draft unavailable"):client_result(200,std::move(result));
  }
  if(b.at("op")=="workflowDefinition"){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   auto record=secured_workflow::publication(node->db,b,dataRev);
   if(!record.is_null())record=policy.read("WorkflowDefinition",record,historical);
   return record.is_null()?client_error(404,"Workflow definition unavailable"):client_result(200,std::move(record));
  }
  if(b.at("op")=="workflowState"){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   auto state=secured_workflow::case_state(node->db,b,dataRev,b.contains("at")?native_query::instant(b.at("at")):at);
   auto visible=state.is_null()?J(nullptr):policy.read("WorkflowCase",state,historical);
   if(visible.is_null())return client_error(404,"Workflow case unavailable");
   return client_result(200,J{{"state",std::move(visible)},{"asOfRevision",dataRev},
    {"checkpoint",{{"kind","raft-journal"},{"revision",rev}}},
    {"freshness",{{"status",historical?"historical":"current"},
                   {"checkpointRevision",rev},{"dataRevision",dataRev}}},
    {"coverage",{{"complete",true},{"scope","authorized-single-instance"},{"issues",J::array()}}}});
  }
  if(b.at("op")=="workflowDecisionExplain"){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   auto explanation=secured_workflow::decision_explanation(node->db,b,policy,dataRev,rev);
   return explanation.is_null()?client_error(404,"Workflow decision unavailable"):
                                client_result(200,std::move(explanation));
  }
  if(b.at("op")=="workflowMigrationPreview"){
    if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
    auto preview=secured_workflow::migration_preview(node->db,b,policy,dataRev,rev,at);
    return preview.is_null()?client_error(404,"Workflow migration preview unavailable"):
                             client_result(200,std::move(preview));
   }
   if(b.at("op")=="workflowDecisionPreview"){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   const I selectedRevision=b.at("selectedRevision").get<I>();
   if(selectedRevision<0||selectedRevision>rev)return client_error(400,"Unavailable revision");
   auto preview=secured_workflow::decision_preview(node->db,b,policy,dataRev,rev);
   return preview.is_null()?client_error(404,"Workflow decision preview unavailable"):
                            client_result(200,std::move(preview));
  }
  if(b.at("op")=="workflowDecisionCandidatePreview"){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   const I selectedRevision=b.at("selectedRevision").get<I>();
   if(selectedRevision<0||selectedRevision>rev)return client_error(400,"Unavailable revision");
   auto preview=secured_workflow::decision_candidate_preview(node->db,b,policy,dataRev,rev);
   return preview.is_null()?client_error(404,"Candidate decision preview unavailable"):
                            client_result(200,std::move(preview));
  }
#if defined(RAFTDB_NATIVE_CLUSTER)
  if(workflow_actions::lookup(b.at("op").get<std::string>())){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   auto result=workflow_actions::view(node->db,b,policy,dataRev,rev,at);
   return result.is_null()?client_error(404,"Workflow action proposal unavailable"):
                           client_result(200,std::move(result));
  }
#endif
  if(b.at("op")=="workflowTask"){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   auto state=secured_workflow::case_state(node->db,b,dataRev,b.contains("at")?native_query::instant(b.at("at")):at);
   if(state.is_null()){
    auto external=workflow_impact::external_task_observation(node->db,b.at("tenant").get<std::string>(),
      b.at("instance").get<std::string>(),policy,dataRev,rev,b.contains("at")?native_query::instant(b.at("at")):at,historical);
    return external.is_null()?client_error(404,"Workflow task unavailable"):client_result(200,std::move(external));
   }
   auto visible=policy.read("WorkflowCase",state,historical);
   if(visible.is_null())return client_error(404,"Workflow task unavailable");
   const auto freshness=historical?"historical":dataRev<rev?"stale":"current";
   if(visible.contains("instanceRevision"))visible["stepToken"]=visible.at("instanceRevision");
   J result={{"tenant",b.at("tenant")},{"instance",b.at("instance")},{"state",visible},
             {"checkpoint",{{"observedRevision",dataRev},{"fenceRevision",rev},{"freshness",freshness}}},
             {"actions",J::array()},{"proposalActions",J::array()}};
   // Historical reads are for inspection only. Signal names come from the
   // immutable, tenant-scoped graph, and are disclosed only when the caller
   // can both read the definition and write this exact case.
   if(!historical&&dataRev==rev&&visible.contains("state")&&visible.contains("definition")&&
      visible.contains("version")&&visible.contains("instance")&&visible.contains("terminal")&&
      !visible.at("terminal").get<bool>()){
    result["actions"]=secured_workflow::task_action_options(node->db,state,visible,policy,dataRev);
#if defined(RAFTDB_NATIVE_CLUSTER)
    result["proposalActions"]=workflow_actions::task_proposal_options(node->db,visible,policy,p.actor,dataRev);
#endif
   }
   return client_result(200,std::move(result));
  }
  bool snapshot=!b.contains("from");if(b.contains("to")&&snapshot)throw std::runtime_error("Invalid interval");
  double from=snapshot?(b.contains("at")?double(native_query::instant(b["at"])):double(at)):double(native_query::instant(b["from"]));
  double to=snapshot?from+1:b.contains("to")&&!b["to"].is_null()?double(native_query::instant(b["to"])):INF;
  if(native_ontology_assertions::lookup(b.at("op").get<std::string>())){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   return client_result(200,native_ontology_assertions::read(node->db,b,policy,dataRev,from,to,historical));
  }
  if(native_ontology_reasoning::lookup(b.at("op").get<std::string>())){
   if(!policy.tenant_is(b.at("tenant").get<std::string>()))return client_error(403,"Authorization denied");
   return client_result(200,native_ontology_reasoning::read(node->db,b,policy,dataRev,from,to,historical));
  }
  if(native_ontology_validation::lookup(b.at("op").get<std::string>())){
   auto report=native_ontology_validation::read(node->db,b,policy,dataRev,b.at("at").get<I>());
   return report.is_null()?client_error(403,"Complete tenant-scoped validation access required"):
    client_result(200,std::move(report));
  }
  if(b.contains("view"))return client_materialized_view(b,{dataRev,from,to,snapshot},policy);
  bool exporting=b.at("op")=="export";
  auto result=native_query::query(node->db,dataRev,from,to,snapshot,b.at("plan").dump(),[&](const std::string& table,const J& row){return policy.read(table,row,historical,exporting);});
  return client_result(200,std::move(result));
 }catch(...){return client_error(400,"Invalid or unauthorized query");}
}
static std::vector<ClientOperation> clientOperations;
#if !defined(RAFTDB_WASI_PIPE)
struct PendingClient {std::shared_ptr<NativeClientGateway::Request> request;int id;};
static std::vector<PendingClient> pendingClients;
static void service_api(){
 using G=NativeClientGateway;
 auto finish=[](const std::shared_ptr<G::Request>& q,const ClientJson& r){G::finish(q,r.at("status").get<int>(),r.at("body"));};
 if(auto q=node->api->take()){
  if(G::Clock::now()>=q->deadline)finish(q,client_error(503,"Leader/quorum unavailable"));
  else{
   auto ts=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
   auto r=client_begin(q->actor,q->body,ts,clientOperations);
   if(r.contains("pending"))pendingClients.push_back({q,r.at("pending").get<int>()});else finish(q,r);
  }
 }
 for(auto it=pendingClients.begin();it!=pendingClients.end();){
  auto q=it->request;int id=it->id;
  bool expired=G::Clock::now()>=q->deadline,verified=false;
  if(!expired)try{verified=node->api->verify(q->token)==q->actor;}catch(...){}
  auto r=client_poll(id,clientOperations,expired||!verified);
  if(!expired&&!verified)r=client_error(401,"Unauthorized");
  if(r.contains("pending"))++it;else{finish(q,r);it=pendingClients.erase(it);}
 }
}

#endif
#include "workflow/native_scheduler.inc"
#include "workflow/native_metrics.inc"
static bool automatic_scheduler=false;
static void command_line(const std::string& line){
 try{
  std::istringstream input(line);std::string op;input>>op;
  if(op=="status"){
   std::cout<<"{\"id\":"<<node->id<<",\"role\":"<<get(1,0)<<",\"term\":"<<get(2,0)<<",\"last\":"<<get(4,0)<<",\"commit\":"<<get(5,0)<<",\"applied\":"<<get(6,0)<<",\"base\":"<<get(16,0)<<",\"snapshotBytes\":"<<host_snapshot_size()
            <<",\"snapshotReceive\":{\"sender\":"<<node->stage.sender<<",\"term\":"<<node->stage.leaderTerm<<",\"index\":"<<node->stage.index<<",\"bytes\":"<<node->stage.bytes.size()<<",\"total\":"<<node->stage.total<<"}"
            <<",\"transport\":"<<quote(node->transport_name())<<",\"tlsReceived\":"<<node->tls_received()<<",\"tlsRejected\":"<<node->tls_rejected()<<",\"tlsDropped\":"<<node->tls_dropped()<<",\"revision\":"<<node->db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")<<",\"peers\":[";
   for(int peer=0;peer<node->n;++peer){
    if(peer)std::cout<<",";
    std::cout<<"{\"id\":"<<peer<<",\"next\":"<<get(15,peer)<<",\"match\":"<<get(14,peer)<<",\"snapshotOffset\":"<<get(30,peer)<<"}";
   }
   std::cout<<"]}\n";
  }
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  else if(op=="membership"){
   std::cout<<membership_status().dump()<<"\n";
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  }else if(op=="recovery-checkpoint"){
   // Trusted local operator only. Export a committed checkpoint, never an
   // uncommitted suffix, private key, local fence token or donor journal.
   std::string extra;if(input>>extra)throw std::runtime_error("Unexpected recovery checkpoint arguments");
   int index=get(5,0),term=get(11,index),current=get(2,0),voters=get(20,0),config=get(23,0);
   if(!node->rotationMode||!node->localEnabled||node->catchupOnly||!(voters&(1<<node->id))||
      get(19,0)||get(21,0)||get(4,0)!=index||get(6,0)!=index||term<=0||current<term||(!config&&node->genesisBinding.empty()))
    throw std::runtime_error("Stable committed rotation checkpoint unavailable");
   auto snap=capture(node->db,index,term,get(7,0));
   auto payload=ClientJson::parse(snap.bytes);
   payload["membership"]={voters,0,config};payload["identityRegistry"]=node->identities.snapshot();
   append_identity_completions(node->db,payload);
   snap.bytes=payload.dump();snapshot_header(node->db,snap);
   if(snap.bytes.size()>1024*1024)throw std::runtime_error("Recovery checkpoint export limit");
   ClientJson checkpoint={{"format","raftdb-recovery-checkpoint-v1"},{"sourceSlot",node->id},{"currentTerm",current},{"snapshot",snap.bytes}};
   if(!node->genesisBinding.empty())checkpoint["genesisBinding"]=node->genesisBinding;
   auto exported=checkpoint.dump();
   if(exported.size()>4*1024*1024)throw std::runtime_error("Recovery checkpoint bridge limit");
   std::cout<<exported<<"\n";
#endif
  }else if(op=="membership-propose"){
   std::string raw,extra;input>>raw;if(input>>extra)throw std::runtime_error("Expected one target voter mask");
   int target=int(integer(raw,1,127));
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(static_cast<unsigned>(target)&~node->activeAllowed)throw std::runtime_error("Membership contains a retired or unauthorized credential");
   if(node->rotationMode&&(static_cast<unsigned>(target)&~static_cast<unsigned>(get(20,0))&~node->fixedAllowed))
    throw std::runtime_error("Learners using credentials outside genesis require authenticated membership promotion");
#endif
   int index=membership_propose(target);
   if(!index)throw std::runtime_error("Membership change not ready: stable leader, committed log and caught-up learner required");
   std::cout<<native_query::J{{"index",index}}.dump()<<"\n";
  }
#endif
  else if(op=="workflow-simulate"){
   std::string instance,rev,at,event;input>>instance>>rev>>at;std::vector<std::string> events;
   while(input>>event){
    if(events.size()>=100)throw std::runtime_error("Simulation event limit");
    workflow_replication::name(event);events.push_back(event);
   }
   workflow_simulate(node->db,instance,integer(rev,0,SAFE),integer(at,-TIME,TIME),events);
  }else if(op=="workflow-metrics"){
   std::string id,version,rev,at;input>>id>>version>>rev>>at;
   workflow_metrics(node->db,id,version,integer(rev,0,SAFE),integer(at,-TIME,TIME));
  }else if(op=="scheduler-tick"){
   std::string now;input>>now;int id=scheduler_tick(integer(now,-TIME,TIME));
   std::cout<<native_query::J{{"accepted",id}}.dump()<<"\n";
  }else if(op=="scheduler-on"||op=="scheduler-off"){
#if defined(RAFTDB_WASI_PIPE)
   throw std::runtime_error("Use scheduler-tick with trusted host time");
#else
   automatic_scheduler=op=="scheduler-on";
   std::cout<<native_query::J{{"enabled",automatic_scheduler}}.dump()<<"\n";
#endif
  }else if(op=="ready-activities"||op=="due-timers"){
   std::string rawAt,rawLimit;input>>rawAt>>rawLimit;
   I at=integer(rawAt,-TIME,TIME),limit=integer(rawLimit,1,100);
   if(op=="ready-activities")workflow_replication::ready_activities(node->db,at,limit);
   else workflow_replication::due_timers(node->db,at,limit);
  }else if(op=="compact"){
   const int ok=compact_log();std::cout<<"{\"compacted\":"<<(ok?"true":"false")<<",\"base\":"<<get(16,0)<<"}\n";
  }else if(op=="submit"){
   std::string id,raw;input>>id;std::getline(input,raw);auto first=raw.find_first_not_of(" \t");if(first==std::string::npos)throw std::runtime_error("Missing command");raw.erase(0,first);
   int request=static_cast<int>(integer(id,1,node->operator_max()));if(get(1,0)!=2)throw std::runtime_error("Not leader");
   process_raft_command(node->db,request,raw);
   std::string existing=receipt(request);
   if(!existing.empty()&&existing!=raw)throw std::runtime_error("Idempotency key conflict");
   if(existing.empty())for(int k=get(16,0)+1;k<=get(4,0);++k)if(get(13,k)==request){
    const auto* p=reinterpret_cast<const char*>(payload_ptr(k));if(!p||std::string(p)!=raw)throw std::runtime_error("Pending request key conflict");
   }
   std::memcpy(reinterpret_cast<void*>(command_ptr()),raw.data(),raw.size());
   int r=submit_command(request,static_cast<int>(raw.size()));if(!r)throw std::runtime_error("Raft submit rejected (leader/log capacity)");
   // Acceptance is not commitment. The operator must check receipt.
   std::cout<<"{\"accepted\":"<<r<<"}\n";
  }else if(op=="receipt"){
   std::string id;input>>id;Statement s(node->db.db,"SELECT log_index,outcome FROM local_receipts WHERE request_id=?");s.integer(1,integer(id,1,2147483646));
   if(s.row())std::cout<<"{\"revision\":"<<s.number(0)<<",\"outcome\":"<<quote(s.str(1))<<"}\n";else std::cout<<"null\n";
  }else if(op=="compile-select"||op=="select"||op=="select-snapshot"||op=="secure-select"){
   std::string raw;std::getline(input,raw);auto j=native_query::parse(raw);
   auto plan=native_select::compile(j.at("sql").get<std::string>(),j.value("params",native_query::J::array()));
   if(op=="compile-select")std::cout<<plan.dump()<<"\n";
   else{auto rev=j.at("revision").get<I>(),at=native_query::instant(j.at("at"));bool snap=op=="select-snapshot";
    double to=snap?double(at)+1:j.contains("to")&&!j["to"].is_null()?double(native_query::instant(j["to"])):INF;
    if(op=="secure-select")std::cout<<native_domain::secured_query(node->db,native_domain::sec_name(j.at("actor")),rev,at,to,false,true,plan.dump()).dump()<<"\n";
    else std::cout<<native_query::query(node->db,rev,at,to,snap,plan.dump()).dump()<<"\n";}
  }else if(op=="sql-query"||op=="sql-plan"){
   std::string raw;std::getline(input,raw);auto j=native_query::parse(raw);
   auto rev=j.at("revision").get<I>(),at=native_query::instant(j.at("at"));
   if(op=="sql-query")std::cout<<native_sql::query(node->db,rev,at,j.at("sql").get<std::string>(),j.value("params",native_query::J::array())).dump()<<"\n";
   else {double to=j.contains("to")&&!j["to"].is_null()?double(native_query::instant(j["to"])):INF;
    std::cout<<native_sql::plan(node->db,rev,at,to,native_query::instant(j.at("ts")),j.at("sql").get<std::string>(),j.value("params",native_query::J::array())).dump()<<"\n";}
  }else if(op=="secure-query"||op=="secure-snapshot"){
   std::string actor,rev,from,end,plan;input>>actor>>rev>>from;if(op=="secure-query")input>>end;std::getline(input,plan);
   auto revision=integer(rev,0,SAFE),at=integer(from,-TIME,TIME);double to=op=="secure-snapshot"?double(at)+1:end=="null"?INF:double(integer(end,-TIME,TIME));
   std::cout<<native_domain::secured_query(node->db,native_domain::sec_name(native_query::J(actor)),revision,at,to,op=="secure-snapshot",true,plan).dump()<<"\n";
  }else if(op=="query"||op=="snapshot"){
   std::string rev,from,end,plan;input>>rev>>from;if(op=="query")input>>end;std::getline(input,plan);
   auto revision=integer(rev,0,SAFE),at=integer(from,-TIME,TIME);double to=op=="snapshot"?double(at)+1:end=="null"?INF:double(integer(end,-TIME,TIME));
   std::cout<<native_query::query(node->db,revision,at,to,op=="snapshot",plan).dump()<<"\n";
  }else if(op=="get"){
   std::string relation,key,rev,at;input>>relation>>key>>rev>>at;read(node->db,relation,key,integer(rev,0,SAFE),integer(at,-TIME,TIME),false);
  }else throw std::runtime_error("Unknown command");
 }catch(const std::exception& e){std::cout<<"{\"error\":"<<quote(e.what())<<"}\n";}
 std::cout.flush();
}
#if defined(RAFTDB_BROWSER)
// Browser lifecycle is implemented in frontend/browser-runtime.cpp.
#elif defined(RAFTDB_WASI_PIPE)
int main(int argc,char** argv){
 try{
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(argc!=13)throw std::runtime_error("Experimental guest requires cluster ID, manifests, local credential and rotation mode");
  expected_cluster=identity_pin(argv[8]);
#else
  if(argc!=8)throw std::runtime_error("Dynamic guest requires identity mode and token from its sidecar");
#endif
  identity_parameters(argv[6],argv[7]);
#else
  if(argc!=6)throw std::runtime_error("Usage: raftdb-wasi-guest DB NODE_ID PEERS BASE_PORT TRANSPORT_MANIFEST");
#endif
  int n=int(integer(argv[3],3,7));
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  dynamic_initial_peers=n;if(!membership_bootstrap((1<<n)-1))throw std::runtime_error("Invalid initial voters");n=7;
#else
  if(n!=3&&n!=5&&n!=7)throw std::runtime_error("Expected 3, 5 or 7 nodes");
#endif
  int id=int(integer(argv[2],0,n-1)),port=int(integer(argv[4],1024,65535-n));
  Db db(argv[1]);db.init();db.exec("PRAGMA synchronous=FULL");NodeHost host(db,id,n,port);node=&host;
  host.pipeManifest=argv[5];if(!raft_pipe::valid_manifest(host.pipeManifest,n))throw std::runtime_error("Invalid TLS pin manifest");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  host.pipeKeyManifest=argv[9];if(!raft_pipe::valid_manifest(host.pipeKeyManifest,n))throw std::runtime_error("Invalid TLS key manifest");
  host.localCertificate=identity_pin(argv[10]);host.localPublicKey=identity_pin(argv[11]);
  if(std::string(argv[12])!="0"&&std::string(argv[12])!="1")throw std::runtime_error("Invalid rotation mode");host.rotationMode=std::string(argv[12])=="1";
#endif
  host.configure();host.recover();
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  host.identityRecovery=false;publish_hard_state();publish_identity_transport();
  if(host.rotationMode&&!host.localEnabled){
#if defined(RAFTDB_WASI_PIPE)
   const auto original=genesis_pin(host.pipeManifest,id);
#else
   const auto original=genesis_pin(host.tls->manifest(),id);
#endif
   if(host.localCertificate!=original)throw std::runtime_error("Local replacement credential is neither active nor an eligible staged learner");
  }
#endif
  std::cout<<"{\"ready\":"<<id<<"}\n"<<std::flush;
  std::string line;
  while(std::getline(std::cin,line)){
   if(line.size()>131072)throw std::runtime_error("Bridge line limit");
   if(line.rfind("@tick ",0)==0){host.logicalTime=int(integer(line.substr(6),host.logicalTime,2000000000));
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
    if(allow_tick())
#endif
    tick(host.logicalTime);std::cout<<"{\"bridgeAck\":true}\n"<<std::flush;}
   else if(line.rfind("@frame ",0)==0){auto frame=raft_pipe::unhex(line.substr(7));int from=raft_pipe::field(frame,1),to=raft_pipe::field(frame,2),kind=raft_pipe::field(frame,0);
    if(from<0||from>=n||from==id||to!=id||kind<1||kind>6)throw std::runtime_error("Invalid inbound bridge frame");

#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
    if(allow_inbound(kind,from,raft_pipe::field(frame,3)))
#endif
    {std::memcpy(reinterpret_cast<void*>(inbox_ptr()),frame.data(),FRAME);deliver(host.logicalTime,FRAME);}std::cout<<"{\"bridgeAck\":true}\n"<<std::flush;
   }else if(line.rfind("@api-start ",0)==0){
    auto j=ClientJson::parse(line.substr(11));auto r=client_begin(native_domain::sec_name(j.at("actor")),j.at("body"),native_query::instant(j.at("ts")),clientOperations);std::cout<<r.dump()<<"\n"<<std::flush;
   }else if(line.rfind("@api-poll ",0)==0||line.rfind("@api-cancel ",0)==0){
    bool cancel=line.rfind("@api-cancel ",0)==0;int id=int(integer(line.substr(cancel?12:10),1000000000,2147483646));std::cout<<client_poll(id,clientOperations,cancel).dump()<<"\n"<<std::flush;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   }else if(line.rfind("@identity-stage ",0)==0){
    std::cout<<identity_stage_bridge(ClientJson::parse(line.substr(16))).dump()<<"\n"<<std::flush;
#endif
   }else if(!line.empty()&&line[0]=='@')throw std::runtime_error("Unsupported bridge control");
   else {if(line.size()>2048)throw std::runtime_error("Operator command limit");command_line(line);}
   if(host.fatal)throw std::runtime_error("Faulted WASI Raft host");
  }node=nullptr;return 0;
 }catch(const std::exception& e){std::cerr<<"raftdb-wasi-guest: "<<e.what()<<"\n";return 1;}
}
#elif !defined(RAFTDB_RECOVERY_STAGING_TEST)
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#include "identity-offline-import.h"
#endif
#ifndef RAFTDB_ONTOLOGY_DEPENDENCY_SCAN_UNIT_TEST
int main(int argc,char** argv){
 try{
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(argc>1&&(std::string_view(argv[1]).rfind("--recovery-",0)==0||std::string_view(argv[1]).rfind("--enrollment-",0)==0))
   return offline_recovery_main(argc,argv);
#endif
  if(argc!=5&&((argc!=10&&argc!=18)||std::string(argv[5])!="--tls"||(argc==18&&std::string(argv[10])!="--api")))throw std::runtime_error("Usage: raftdb-raft-local DB NODE_ID PEERS BASE_PORT [--tls CA CERT KEY PIN_DIRECTORY [--api PORT CERT KEY JWT_PUBLIC_KEY ISSUER AUDIENCE KID]]");
  std::signal(SIGPIPE,SIG_IGN);
  int n=static_cast<int>(integer(argv[3],3,7));
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  if(argc<10)throw std::runtime_error("Dynamic membership requires pinned mutual TLS");
  dynamic_initial_peers=n;if(!membership_bootstrap((1<<n)-1))throw std::runtime_error("Invalid initial voters");n=7;
#else
  if(n!=3&&n!=5&&n!=7)throw std::runtime_error("Expected 3, 5 or 7 nodes");
#endif
  int id=static_cast<int>(integer(argv[2],0,n-1)),port=static_cast<int>(integer(argv[4],1024,65535-n));
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  auto tls=std::make_unique<NativeTlsTransport>(id,n,port,argv[6],argv[7],argv[8],argv[9]
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   ,std::getenv("RAFTDB_ROTATION_EXPERIMENT")&&(!std::getenv("RAFTDB_IDENTITY_MODE")||std::string(std::getenv("RAFTDB_IDENTITY_MODE"))=="resume"),dynamic_initial_peers
#endif
  );
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  const char* cluster=std::getenv("RAFTDB_CLUSTER_ID");
  if(!cluster)throw std::runtime_error("RAFTDB_CLUSTER_ID required");
  expected_cluster=identity_pin(cluster);
  identity_genesis(tls->manifest(),tls->key_manifest(),dynamic_initial_peers,std::getenv("RAFTDB_ROTATION_EXPERIMENT")!=nullptr);
  NativeIdentityFence fence(argv[1],id,dynamic_initial_peers,port,tls->manifest()+":"+tls->key_manifest()+":"+cluster,std::getenv("RAFTDB_ROTATION_EXPERIMENT")?"native-rotation-experiment":"native-identity-experiment");
#else
  NativeIdentityFence fence(argv[1],id,dynamic_initial_peers,port,tls->manifest(),"native");
#endif
  identity_parameters(fence.mode(),fence.token());
  Db db(fence.path());db.init();db.exec("PRAGMA synchronous=FULL");NodeHost host(db,id,n,port);node=&host;host.tls=std::move(tls);
#else
  Db db(argv[1]);db.init();db.exec("PRAGMA synchronous=FULL");NodeHost host(db,id,n,port);node=&host;if(argc>=10)host.tls=std::make_unique<NativeTlsTransport>(id,n,port,argv[6],argv[7],argv[8],argv[9]);else host.open();
#endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  host.securityFence=&fence;host.rotationMode=std::getenv("RAFTDB_ROTATION_EXPERIMENT")!=nullptr;
  host.localCertificate=host.tls->local_certificate();host.localPublicKey=host.tls->local_public_key();
  host.enrollmentProofs=std::make_unique<raft_identity::ProofService>(expected_cluster,argv[6]);
#endif
  host.configure();host.recover();
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  host.identityRecovery=false;publish_hard_state();publish_identity_transport();
  if(host.rotationMode&&!host.localEnabled){
#if defined(RAFTDB_WASI_PIPE)
   const auto original=genesis_pin(host.pipeManifest,id);
#else
   const auto original=genesis_pin(host.tls->manifest(),id);
#endif
   if(host.localCertificate!=original)throw std::runtime_error("Local replacement credential is neither active nor an eligible staged learner");
  }
#endif
  if(argc==18)host.api=std::make_unique<NativeClientGateway>(int(integer(argv[11],1024,65535)),argv[12],argv[13],argv[14],argv[15],argv[16],argv[17]);
  std::cout<<"{\"ready\":"<<id<<"}\n"<<std::flush;
  std::string pending;bool running=true;int next_schedule=0;
  while(running){
   pollfd fds[2]={{host.fd,POLLIN,0},{STDIN_FILENO,POLLIN,0}};
   int rc=poll(fds,2,10);if(rc<0&&errno!=EINTR)throw std::runtime_error("poll failed");
   if(host.tls||(rc>0&&fds[0].revents&POLLIN))receive_frames();

#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(allow_tick())
#endif
   tick(host.now());if(host.api)service_api();
   if(automatic_scheduler&&host.now()>=next_schedule){
    next_schedule=host.now()+250;
    auto now=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    scheduler_tick(now);
   }
   if(rc>0&&fds[1].revents&(POLLIN|POLLHUP)){
    char bytes[2048];auto count=::read(STDIN_FILENO,bytes,sizeof bytes);
    if(count==0){running=false;continue;}if(count<0){if(errno==EINTR)continue;throw std::runtime_error("stdin failed");}
    pending.append(bytes,count);std::size_t at;
    while((at=pending.find('\n'))!=std::string::npos){auto line=pending.substr(0,at);pending.erase(0,at+1);if(line.size()>2048)throw std::runtime_error("Operator command too large");command_line(line);if(host.fatal)throw std::runtime_error("Faulted native Raft host");}
    if(pending.size()>2048)throw std::runtime_error("Operator command too large");
   }
  }node=nullptr;return 0;
 }catch(const std::exception& e){std::cerr<<"raftdb-raft-local: "<<e.what()<<"\n";return 1;}
}

#endif

#endif // RAFTDB_ONTOLOGY_DEPENDENCY_SCAN_UNIT_TEST
