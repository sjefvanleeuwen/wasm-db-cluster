#include "bpmn_execution.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace raftdb::workflow::bpmn;

void check(bool passed, const char* message) {
 if (!passed) throw std::runtime_error(message);
}

template<class Fn>
void rejects(Fn action) {
 try { action(); }
 catch (const std::invalid_argument&) { return; }
 throw std::runtime_error("invalid execution action should fail");
}

bool event(const ExecutionStep& result, const std::string& type, const std::string& id) {
 return std::any_of(result.trace.begin(),result.trace.end(),
                    [&](const TraceEvent& e) { return e.type==type && e.element==id; });
}

void routing(const std::filesystem::path& fixture) {
 for (const auto& [score,route] : std::map<double,std::string>{
      {91,"automaticFlow"},{50,"manualFlow"},{49,"rejectFlow"}}) {
  auto process = Execution::load(fixture,"v7");
  check(process.process()=="routing" && process.version()=="v7","versioned BPMN process identity");
  check(process.snapshot().status==Status::ready,"new session ready");
  rejects([&] { process.start(); });
  check(process.snapshot().status==Status::ready,"failed start releases no token");
  const auto started = process.start({{"requestAmount",125.5}});
  check(started.status==Status::waiting && started.work.size()==1 &&
        started.work[0].element=="review" && started.tokens.empty(),"approval work holds one token");
  const auto id = started.work[0].activation;
  check(started.data==Values{{"amount",125.5}} &&
        started.work[0].inputs==Values{{"reviewAmount",125.5}},"input mapping and alias");
  const auto waiting = std::find_if(started.trace.begin(),started.trace.end(),[&](const TraceEvent& e) {
   return e.type=="activity.wait" && e.activation==id;
  });
  check(waiting != started.trace.end() && (waiting - started.trace.begin()) >= 2 &&
        (waiting - 1)->type=="activity.start" && (waiting - 2)->type=="activity.enter" &&
        (waiting - 1)->activation==id && (waiting - 2)->activation==id,"ordered activity lifecycle");
  rejects([&] { process.complete(id,{{"unknown",score}}); });
  check(process.snapshot().work[0].activation==id && !process.snapshot().data.count("score"),
        "invalid outputs leave the work and data unchanged");
  const auto done = process.complete(id,{{"reviewScore",score}});
  check(done.status==Status::completed && done.tokens.empty() && done.work.empty(),"exclusive process ends");
  check(done.trace[0].type=="activity.end" && done.trace[1].type=="activity.leave" &&
        done.trace[0].activation==id && done.trace[1].activation==id,"completion belongs to original activation");
  check(done.data.at("score")==Scalar(score) && event(done,"flow.take",route),"mapped output drives decision");
  const auto chosen = std::count_if(done.trace.begin(),done.trace.end(),[](const TraceEvent& e) {
   return e.type=="flow.take" && e.element!="toDecision";
  });
  check(chosen==1,"exclusive decision emits exactly one flow even when both branches match");
  rejects([&] { process.complete(id,{{"reviewScore",score}}); });
 }
}

void parallel(const std::filesystem::path& fixture) {
 for (const auto first : {0,1}) {
  auto process = Execution::load(fixture,"v1");
  const auto started = process.start();
  check(started.status==Status::waiting && started.tokens.empty() && started.work.size()==2 &&
        started.work[0].element=="approve" && started.work[1].element=="check","fork starts both activities");
  const auto partial = process.complete(started.work[first].activation);
  check(partial.status==Status::waiting && partial.work.size()==1 &&
        partial.work[0].element==started.work[1-first].element &&
        partial.tokens==std::map<std::string,std::size_t>{{first==0 ? "approved" : "checked",1}} &&
        !event(partial,"activity.start","join"),"parallel join waits with a marked incoming flow");
  const auto done = process.complete(started.work[1-first].activation);
  check(done.status==Status::completed && done.tokens.empty() && done.work.empty() &&
        event(done,"activity.start","join") && event(done,"flow.take","finished"),
        "parallel join consumes one token from every incoming flow");
 }
}

void inclusive(const std::filesystem::path& fixture) {
 for (const bool legal : {false,true}) {
  for (const bool finance : {false,true}) {
   auto process = Execution::load(fixture,"v1");
   const auto started = process.start({{"needLegal",legal},{"needFinance",finance}});
   check(started.work.size()==static_cast<std::size_t>(legal+finance) &&
         event(started,"flow.take","toLegal")==legal && event(started,"flow.take","toFinance")==finance,
         "inclusive split takes exactly the matching flows");
   if (!(legal || finance)) {
    check(started.status==Status::completed && event(started,"flow.take","skip"),
          "inclusive default is used only when no condition matches");
    continue;
   }
   check(!event(started,"flow.take","skip"),"inclusive default is not an additional branch");
   const auto result = process.complete(started.work[0].activation);
   if (legal && finance) {
    check(result.status==Status::waiting && result.work.size()==1 &&
          result.tokens==std::map<std::string,std::size_t>{{"legalDone",1}} &&
          !event(result,"activity.start","join"),"inclusive waits for a live path to the missing incoming");
    const auto done = process.complete(result.work[0].activation);
    check(done.status==Status::completed && done.tokens.empty() && event(done,"flow.take","finished"),
          "inclusive join fires after both live branches arrive");
   } else check(result.status==Status::completed && result.tokens.empty() &&
                event(result,"flow.take","finished"),"inclusive join skips inactive paths");
  }
 }
}
}

int main(int argc, char** argv) {
 if (argc != 2) return 2;
 try {
  const auto fixtures = std::filesystem::u8path(argv[1]);
  routing(fixtures/"routing.bpmn");
  parallel(fixtures/"parallel.bpmn");
  inclusive(fixtures/"inclusive.bpmn");
 } catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
 }
}
