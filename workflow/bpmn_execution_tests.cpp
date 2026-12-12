#include "bpmn_execution.hpp"
#include "token_checkpoint.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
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

template<class Fn>
void rejects_with(Fn action, const std::string& message_fragment) {
 try { action(); }
 catch (const std::invalid_argument& failure) {
  if (std::string(failure.what()).find(message_fragment)==std::string::npos)
   throw std::runtime_error("invalid execution action failed for an unexpected reason");
  return;
 }
 throw std::runtime_error("invalid execution action should fail");
}

bool event(const ExecutionStep& result, const std::string& type, const std::string& id) {
 return std::any_of(result.trace.begin(),result.trace.end(),
                    [&](const TraceEvent& e) { return e.type==type && e.element==id; });
}

void routing(const std::filesystem::path& fixture) {
 for (const auto& expected : std::map<double,std::string>{
      {91,"automaticFlow"},{50,"manualFlow"},{49,"rejectFlow"}}) {
  const auto score=expected.first;
  const auto& route=expected.second;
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
  std::ifstream input(fixture,std::ios::binary);
  check(input.is_open(),"routing fixture can be read for the ignored default condition");
  std::string source((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
  const std::string default_flow="<bpmn:sequenceFlow id=\"rejectFlow\" sourceRef=\"decide\" targetRef=\"rejected\"/>";
  const auto default_position=source.find(default_flow);
  check(default_position!=std::string::npos,"exclusive default flow is present");
  const std::string conditional_default=
    "<bpmn:sequenceFlow id=\"rejectFlow\" sourceRef=\"decide\" targetRef=\"rejected\">"
    "<bpmn:conditionExpression language=\"urn:ignored\">true()</bpmn:conditionExpression>"
    "</bpmn:sequenceFlow>";
  source.replace(default_position,default_flow.size(),conditional_default);
  const auto program=Program::compile(source,"exclusive-ignored-default-condition");
  for (const auto score : {91.0,50.0,49.0}) {
   auto process=Execution(program);
   const auto started=process.start({{"requestAmount",125.5}});
   const auto done=process.complete(started.work.at(0).activation,{{"reviewScore",score}});
   const auto expected=score>=90 ? "automaticFlow" : score>=50 ? "manualFlow" : "rejectFlow";
   check(done.status==Status::completed && event(done,"flow.take",expected) &&
         event(done,"flow.take","rejectFlow")== (score<50),
         "exclusive gateway ignores its default condition across matched and fallback routes");
  }
}

void compensation_lifo(const std::filesystem::path& fixture) {
 const auto program=Program::load(fixture,"compensation-v1");
 Execution execution(program);
 auto step=execution.start();
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="book",
       "process begins at the first compensatable activity");
 execution=Execution::restore(program,checkpoint_json::decode(checkpoint_json::encode(execution.checkpoint())));
 step=execution.snapshot();
 check(step.status==Status::waiting && step.work[0].element=="book",
       "checkpoint restore preserves forward work waiting before compensation is armed");
 auto format2=checkpoint_json::encode(execution.checkpoint());
 format2["format"]=2;
 const auto decoded_format2=checkpoint_json::decode(format2);
 check(decoded_format2.format==2 && Execution::restore(program,decoded_format2).snapshot().work[0].element=="book",
       "format-2 checkpoint compensation fields remain readable after adding format 4");
 auto format3=checkpoint_json::encode(execution.checkpoint());
 format3["format"]=3;
 const auto decoded_format3=checkpoint_json::decode(format3);
 check(decoded_format3.format==3 && Execution::restore(program,decoded_format3).snapshot().work[0].element=="book",
       "format-3 checkpoints preserve their historical serialized layout");
 step=execution.complete(step.work[0].activation);
 check(step.work.size()==1 && step.work[0].element=="ship",
       "first completed activity is retained while process continues");
 execution=Execution::restore(program,checkpoint_json::decode(checkpoint_json::encode(execution.checkpoint())));
 step=execution.snapshot();
 check(step.work[0].element=="ship",
       "checkpoint restore preserves the second forward task while compensation is unarmed");
 step=execution.complete(step.work[0].activation);
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="undoShip" &&
       event(step,"compensation.start","compensateAll") && event(step,"compensation.execute","ship"),
       "process compensation starts with the most recently completed activity");
 auto restored=Execution::restore(program,checkpoint_json::decode(checkpoint_json::encode(execution.checkpoint())));
 step=restored.complete(step.work[0].activation);
 check(step.work.size()==1 && step.work[0].element=="undoBook" &&
       event(step,"compensation.execute","book"),"compensation handlers execute in reverse completion order");
 auto final_handler=Execution::restore(program,checkpoint_json::decode(checkpoint_json::encode(restored.checkpoint())));
 const auto final_checkpoint=final_handler.checkpoint();
 check(final_checkpoint.compensation_runs.size()==1 && final_checkpoint.compensation_runs.begin()->second.pending.empty() &&
       final_checkpoint.compensation_work.size()==1 &&
       final_checkpoint.compensation_runs.begin()->second.active &&
       final_checkpoint.compensation_runs.begin()->second.active->handler=="undoBook",
       "the active compensation handler and its completed activity are checkpointed with an empty remaining queue");
 auto mismatched_active=final_checkpoint;
 mismatched_active.compensation_runs.begin()->second.active->activity="ship";
 rejects([&] { Execution::restore(program,mismatched_active); });
 auto missing_handler=final_checkpoint;
 missing_handler.compensation_work.clear();
 rejects([&] { Execution::restore(program,missing_handler); });
 auto orphan_handler=final_checkpoint;
 const auto mapping=*orphan_handler.compensation_work.begin();
 orphan_handler.compensation_work.clear();
 orphan_handler.compensation_work.emplace(mapping.first+100,mapping.second);
 rejects([&] { Execution::restore(program,orphan_handler); });
 step=final_handler.complete(step.work[0].activation);
 check(step.status==Status::completed && step.work.empty() && event(step,"compensation.complete","compensateAll") &&
       event(step,"flow.take","toDone"),"process resumes after all compensation handlers complete");

 auto legacy=checkpoint_json::encode(Execution(program).checkpoint());
 legacy["format"]=1;
 legacy.erase("completedActivities"); legacy.erase("compensationRuns");
 legacy.erase("compensationWork"); legacy.erase("nextCompletionOrder");
 auto migrated=checkpoint_json::decode(legacy);
 check(migrated.format==1 && checkpoint_json::decode(checkpoint_json::encode(migrated)).format==4,
       "legacy format-1 checkpoints round-trip through the current encoding");

 for (const bool timer_first : {false,true}) {
  auto mixed=program.source();
  const std::string boundary="<bpmn:boundaryEvent id=\"bookCompensation\" attachedToRef=\"book\">\n   <bpmn:compensateEventDefinition/>";
  auto replacement=timer_first
    ? "<bpmn:boundaryEvent id=\"bookCompensation\" attachedToRef=\"book\">\n   <bpmn:timerEventDefinition><bpmn:timeDuration>PT1S</bpmn:timeDuration></bpmn:timerEventDefinition>\n   <bpmn:compensateEventDefinition/>"
    : "<bpmn:boundaryEvent id=\"bookCompensation\" attachedToRef=\"book\">\n   <bpmn:compensateEventDefinition/>\n   <bpmn:timerEventDefinition><bpmn:timeDuration>PT1S</bpmn:timeDuration></bpmn:timerEventDefinition>";
  const auto at=mixed.find(boundary);
  check(at!=std::string::npos,"fixture has a compensation boundary for mixed-trigger checks");
  mixed.replace(at,boundary.size(),replacement);
  rejects([&] { Program::compile(mixed,timer_first?"timer-compensation-first":"compensation-timer-last"); });
 }
 auto handler_boundary=program.source();
 const auto attached=handler_boundary.find("id=\"shipCompensation\" attachedToRef=\"ship\"");
 check(attached!=std::string::npos,"fixture has a boundary available for handler-attachment validation");
 handler_boundary.replace(attached,std::string("id=\"shipCompensation\" attachedToRef=\"ship\"").size(),
                          "id=\"shipCompensation\" attachedToRef=\"undoShip\"");
 rejects([&] { Program::compile(handler_boundary,"handler-boundary-refusal"); });

 auto invalid=program.source();
 const auto definition=invalid.find("<bpmn:compensateEventDefinition/>");
 check(definition!=std::string::npos,"fixture has a compensation definition");
 invalid.replace(definition,std::string("<bpmn:compensateEventDefinition/>").size(),
                 "<bpmn:compensateEventDefinition activityRef=\"book\"/>");
 rejects([&] { Program::compile(invalid,"unsupported-compensation-ref"); });
 invalid=program.source();
 const auto throw_event=invalid.find("<bpmn:intermediateThrowEvent id=\"compensateAll\">\n   <bpmn:compensateEventDefinition/>");
 check(throw_event!=std::string::npos,"fixture has a process-scope compensation throw");
 const auto throw_definition=invalid.find("<bpmn:compensateEventDefinition/>",throw_event);
 invalid.replace(throw_definition,std::string("<bpmn:compensateEventDefinition/>").size(),
                 "<bpmn:compensateEventDefinition waitForCompletion=\"false\"/>");
 rejects([&] { Program::compile(invalid,"unsupported-async-compensation"); });
}

void compensation_inclusive_join(const std::filesystem::path& fixture) {
 const auto program=Program::load(fixture,"compensation-inclusive-v1");
 auto execution=Execution(program);
 auto step=execution.start();
 check(step.work.size()==2,"inclusive split starts both the compensatable and concurrent work branches");
 const auto book=std::find_if(step.work.begin(),step.work.end(),[](const Work& item) { return item.element=="book"; });
 const auto long_task=std::find_if(step.work.begin(),step.work.end(),[](const Work& item) { return item.element=="longTask"; });
 check(book!=step.work.end() && long_task!=step.work.end(),"both inclusive branches are active");
 step=execution.complete(book->activation);
 check(step.work.size()==2 && std::any_of(step.work.begin(),step.work.end(),
       [](const Work& item) { return item.element=="undoBook"; }),
       "the compensation handler waits while the other inclusive branch remains active");
 const auto concurrent=std::find_if(step.work.begin(),step.work.end(),[](const Work& item) { return item.element=="longTask"; });
 step=execution.complete(concurrent->activation);
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="undoBook" &&
       !event(step,"activity.end","done"),
       "the suspended compensation throw delays the inclusive join until its handler completes");
 step=execution.complete(step.work[0].activation);
 check(step.status==Status::completed && event(step,"activity.end","done"),
       "the inclusive join proceeds once the compensation throw resumes");
}

void standard_loop(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"loop-v1");
 auto process = Execution(program);
 const auto first = process.start();
 check(first.work.size()==1 && first.work[0].element=="review" && first.work[0].loop_counter==1,
       "standard loop starts its first activity instance with loopCounter one");
 const auto first_id = first.work[0].activation;
 auto reopened = Execution::restore(program,process.checkpoint());
 auto repeated = reopened.complete(first_id,{{"continueValue",true}},100);
 check(repeated.status==Status::waiting && repeated.work.size()==1 &&
       repeated.work[0].element=="review" && repeated.work[0].activation!=first_id &&
       repeated.work[0].loop_counter==2 && repeated.data.at("againObject")==Scalar(true) &&
       !event(repeated,"flow.take","complete"),"post-test condition creates a fresh second iteration");
 const auto saved = reopened.checkpoint();
 check(saved.work.at(repeated.work[0].activation).loop_counter==2,
       "checkpoint stores the current standard loopCounter");
 const auto encoded = checkpoint_json::encode(saved);
 const auto decoded = checkpoint_json::decode(encoded);
 check(decoded.work.at(repeated.work[0].activation).loop_counter==2,
       "JSON checkpoint retains the standard loopCounter across restart");
 auto second = Execution::restore(program,saved);
 const auto done = second.complete(repeated.work[0].activation,{{"continueValue",false}},200);
 check(done.status==Status::completed && done.data.at("againObject")==Scalar(false) &&
       event(done,"activity.end","review") && event(done,"flow.take","complete"),
       "post-test false condition leaves the loop and takes its outgoing flow");

 auto test_before_source = program.source();
 auto test_before_at = test_before_source.find("testBefore=\"false\"");
 check(test_before_at!=std::string::npos,"fixture declares a post-test loop");
 test_before_source.replace(test_before_at,std::string("testBefore=\"false\"").size(),"testBefore=\"true\"");
 const auto pretest_program = Program::compile(test_before_source,"loop-pretest-v1");
 auto pretest = Execution(pretest_program);
 const auto pretest_start = pretest.start({{"again",true}});
 check(pretest_start.work.size()==1 && pretest_start.work[0].loop_counter==1,
       "pre-test condition runs before first activity instance");
 const auto no_repeat = pretest.complete(pretest_start.work[0].activation,{{"continueValue",false}},300);
 check(no_repeat.status==Status::completed && event(no_repeat,"flow.take","complete"),
       "pre-test condition is evaluated for the next iteration");
 auto skipped = Execution(pretest_program).start({{"again",false}});
 check(skipped.status==Status::completed && skipped.work.empty() &&
       event(skipped,"activity.loop.skip","review") && !event(skipped,"activity.start","review") &&
       event(skipped,"flow.take","complete"),"false pre-test condition bypasses the activity");

 auto bounded_source = program.source();
 const auto maximum_at = bounded_source.find("loopMaximum=\"3\"");
 check(maximum_at!=std::string::npos,"fixture declares an iteration cap");
 bounded_source.replace(maximum_at,std::string("loopMaximum=\"3\"").size(),"loopMaximum=\"1\"");
 auto bounded = Execution(Program::compile(bounded_source,"loop-maximum-v1"));
 const auto capped_start = bounded.start();
 const auto capped = bounded.complete(capped_start.work[0].activation,{{"continueValue",true}},400);
 check(capped.status==Status::completed && capped.work.empty() && event(capped,"flow.take","complete"),
       "loopMaximum caps iterations even while the condition remains true");

 auto corrupt = saved;
 corrupt.work.at(repeated.work[0].activation).loop_counter=0;
 rejects([&] { Execution::restore(program,corrupt); });
 auto invalid = program.source();
 const auto loop_at = invalid.find("loopCondition xsi:type");
 invalid.replace(loop_at,std::string("loopCondition").size(),"unsupportedLoopChild");
 const auto close_loop_at = invalid.find("</bpmn:loopCondition>");
 invalid.replace(close_loop_at,std::string("</bpmn:loopCondition>").size(),"</bpmn:unsupportedLoopChild>");
 rejects([&] { Program::compile(invalid,"bad-loop"); });
}

void standard_loop_subprocess(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"subprocess-loop-v1");
 auto process = Execution(program);
 auto step = process.start();
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="review",
       "pre-test subprocess loop starts its first nested task");
 auto loop_activation = [&](const ExecutionStep& current) {
  const auto found = std::find_if(current.trace.rbegin(),current.trace.rend(),[](const TraceEvent& e) {
   return e.type=="activity.start" && e.element=="reviewCycle";
  });
  return found == current.trace.rend() ? std::uint64_t{0} : found->activation;
 };
 auto count = [&](const ExecutionStep& current,const std::string& type,const std::string& element) {
  return std::count_if(current.trace.begin(),current.trace.end(),[&](const TraceEvent& e) {
   return e.type==type && e.element==element;
  });
 };
 std::size_t subprocess_starts=count(step,"activity.start","reviewCycle");
 std::size_t subprocess_ends=0;
 const auto first_loop=loop_activation(step);
 check(first_loop!=0 && process.checkpoint().work.at(first_loop).loop_counter==1,
       "subprocess checkpoint stores its first loopCounter");
 auto restored=Execution::restore(program,checkpoint_json::decode(checkpoint_json::encode(process.checkpoint())));
 auto previous=step.work[0].activation;
 step=restored.complete(previous,{},100);
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="review" &&
       step.work[0].activation!=previous && count(step,"activity.end","reviewCycle")==1,
       "first subprocess iteration ends and arms a fresh nested work item");
 subprocess_starts+=count(step,"activity.start","reviewCycle");
 subprocess_ends+=count(step,"activity.end","reviewCycle");
 auto second_loop=loop_activation(step);
 check(second_loop!=first_loop && restored.checkpoint().work.at(second_loop).loop_counter==2,
       "second subprocess activation advances and checkpoints loopCounter");
 restored=Execution::restore(program,restored.checkpoint());
 previous=step.work[0].activation;
 step=restored.complete(previous,{},200);
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="review" &&
       step.work[0].activation!=previous && count(step,"activity.end","reviewCycle")==1,
       "second subprocess iteration arms the third nested work item");
 subprocess_starts+=count(step,"activity.start","reviewCycle");
 subprocess_ends+=count(step,"activity.end","reviewCycle");
 previous=step.work[0].activation;
 step=restored.complete(previous,{},300);
 check(step.status==Status::completed && step.work.empty() &&
       count(step,"activity.end","reviewCycle")==1 && event(step,"flow.take","complete"),
       "false pre-test condition exits the subprocess loop and takes its outgoing flow");
 subprocess_ends+=count(step,"activity.end","reviewCycle");
 check(subprocess_starts==3 && subprocess_ends==3,
       "each subprocess iteration has one activation and completion lifecycle");

 auto skipped_source=program.source();
 const auto condition=skipped_source.find("$loopCounter &lt; 4");
 check(condition!=std::string::npos,"fixture contains its bounded pre-test condition");
 skipped_source.replace(condition,std::string("$loopCounter &lt; 4").size(),"$loopCounter &lt; 1");
 auto skipped=Execution(Program::compile(skipped_source,"subprocess-loop-skip")).start();
 check(skipped.status==Status::completed && skipped.work.empty() &&
       event(skipped,"activity.loop.skip","reviewCycle") && event(skipped,"flow.take","complete"),
       "false pre-test condition skips the subprocess and follows its outgoing flow");

 auto post_source=program.source();
 const auto before=post_source.find("testBefore=\"true\"");
 check(before!=std::string::npos,"fixture selects a pre-test loop");
 post_source.replace(before,std::string("testBefore=\"true\"").size(),"testBefore=\"false\"");
 const auto post_condition=post_source.find("$loopCounter &lt; 4");
 post_source.replace(post_condition,std::string("$loopCounter &lt; 4").size(),"$loopCounter &lt; 3");
 auto post=Execution(Program::compile(post_source,"subprocess-loop-posttest"));
 step=post.start();
 for (std::size_t iteration=1;iteration<=3;++iteration) {
  check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="review",
        "post-test subprocess body remains available for each expected iteration");
  step=post.complete(step.work[0].activation,{},300+iteration);
  if (iteration<3)
   check(step.status==Status::waiting,"post-test condition continues before the final iteration");
 }
 check(step.status==Status::completed && event(step,"flow.take","complete"),
       "post-test subprocess executes its body before the first condition check");

 auto bounded_source=program.source();
 const auto maximum=bounded_source.find("testBefore=\"true\"");
 bounded_source.replace(maximum,std::string("testBefore=\"true\"").size(),
                        "testBefore=\"true\" loopMaximum=\"2\"");
 const auto bounded_condition=bounded_source.find("$loopCounter &lt; 4");
 bounded_source.replace(bounded_condition,std::string("$loopCounter &lt; 4").size(),"true()");
 auto bounded=Execution(Program::compile(bounded_source,"subprocess-loop-maximum"));
 step=bounded.start();
 step=bounded.complete(step.work[0].activation,{},500);
 check(step.status==Status::waiting && step.work.size()==1,
       "loopMaximum permits the second subprocess iteration");
 step=bounded.complete(step.work[0].activation,{},600);
 check(step.status==Status::completed && event(step,"flow.take","complete"),
       "loopMaximum caps subprocess iterations while the condition remains true");

 auto unsupported=program.source();
 const auto loop=unsupported.find("<bpmn:standardLoopCharacteristics");
 check(loop!=std::string::npos,"fixture contains standard loop characteristics");
 unsupported.replace(loop,std::string("<bpmn:standardLoopCharacteristics").size(),
                     "<bpmn:multiInstanceLoopCharacteristics");
 const auto close=unsupported.find("</bpmn:standardLoopCharacteristics>");
 check(close!=std::string::npos,"fixture contains the standard loop closing element");
 unsupported.replace(close,std::string("</bpmn:standardLoopCharacteristics>").size(),
                     "</bpmn:multiInstanceLoopCharacteristics>");
 rejects([&] { Program::compile(unsupported,"subprocess-mi-unsupported"); });
}

void sequential_multi_instance(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"sequential-mi-v1");
 auto process = Execution(program);
 auto step = process.start();
 check(step.status==Status::waiting && step.work.size()==1 &&
       step.work[0].element=="review" && step.work[0].loop_counter==1,
       "sequential multi-instance starts the first task with loopCounter one");
 std::uint64_t previous = step.work[0].activation;
 std::size_t starts = 0, ends = 0;
 auto count_events = [&](const ExecutionStep& result) {
  starts += std::count_if(result.trace.begin(),result.trace.end(),[](const TraceEvent& e) {
   return e.type=="activity.start" && e.element=="review";
  });
  ends += std::count_if(result.trace.begin(),result.trace.end(),[](const TraceEvent& e) {
   return e.type=="activity.end" && e.element=="review";
  });
 };
 count_events(step);
 step = process.complete(previous,{{"iterationResult",1.0}},100);
 check(step.status==Status::waiting && step.work.size()==1 &&
       step.work[0].activation!=previous && step.work[0].loop_counter==2 &&
       step.data.at("resultObject")==Scalar(1.0),
       "first sequential instance commits output before arming the second");
 count_events(step);
 auto saved = checkpoint_json::decode(checkpoint_json::encode(process.checkpoint()));
 auto restored = Execution::restore(program,saved);
 previous = step.work[0].activation;
 step = restored.complete(previous,{{"iterationResult",2.0}},200);
 check(step.status==Status::waiting && step.work.size()==1 &&
       step.work[0].activation!=previous && step.work[0].loop_counter==3 &&
       step.data.at("resultObject")==Scalar(2.0),
       "checkpoint restore preserves the next sequential instance and its mapped data");
 count_events(step);
 previous = step.work[0].activation;
 step = restored.complete(previous,{{"iterationResult",3.0}},300);
 check(step.status==Status::completed && step.work.empty() &&
       step.data.at("resultObject")==Scalar(3.0) && event(step,"flow.take","complete"),
       "last sequential instance commits output and releases the outgoing flow");
 count_events(step);
 check(starts==3 && ends==3,"each multi-instance iteration has exactly one activity lifecycle");
 rejects([&] { restored.complete(previous,{{"iterationResult",4.0}},400); });

 auto zero_source = program.source();
 const auto cardinality = zero_source.find(">3</bpmn:loopCardinality>");
 check(cardinality!=std::string::npos,"fixture contains a literal multi-instance cardinality");
 zero_source.replace(cardinality,std::string(">3</bpmn:loopCardinality>").size(),">0</bpmn:loopCardinality>");
 auto zero = Execution(Program::compile(zero_source,"sequential-mi-zero"));
 const auto skipped = zero.start();
 check(skipped.status==Status::completed && skipped.work.empty() &&
       event(skipped,"activity.loop.skip","review"),
       "zero sequential instances skip the activity without creating task work");

 auto parallel_source=program.source();
 const auto sequential=parallel_source.find("isSequential=\"true\"");
 check(sequential!=std::string::npos,"fixture explicitly selects sequential execution");
 parallel_source.replace(sequential,std::string("isSequential=\"true\"").size(),"isSequential=\"false\"");
 rejects([&] { Program::compile(parallel_source,"parallel-mi-unsupported"); });
 auto invalid_source=program.source();
 const auto literal=invalid_source.find(">3</bpmn:loopCardinality>");
 invalid_source.replace(literal,std::string(">3</bpmn:loopCardinality>").size(),">many</bpmn:loopCardinality>");
 rejects([&] { Program::compile(invalid_source,"expression-mi-unsupported"); });

 auto condition_source=program.source();
 const auto characteristics_end=condition_source.find("</bpmn:multiInstanceLoopCharacteristics>");
 check(characteristics_end!=std::string::npos,"fixture contains multi-instance characteristics");
 condition_source.insert(characteristics_end,
   "<bpmn:completionCondition xsi:type=\"bpmn:tFormalExpression\">$numberOfInstances = $numberOfCompletedInstances and $numberOfActiveInstances = 0 and $numberOfCompletedInstances >= 2 and $numberOfTerminatedInstances = 0</bpmn:completionCondition>");
 auto condition_program=Program::compile(condition_source,"sequential-mi-completion-condition-v1");
 auto conditional=Execution(condition_program);
 auto first_instance=conditional.start();
 auto conditional_step=conditional.complete(first_instance.work[0].activation,{{"iterationResult",1.0}},100);
 check(conditional_step.status==Status::waiting && conditional_step.work.size()==1 &&
       conditional_step.work[0].loop_counter==2,
       "a false completionCondition schedules the next sequential instance");
 auto conditional_restore=Execution::restore(condition_program,
   checkpoint_json::decode(checkpoint_json::encode(conditional.checkpoint())));
 conditional_step=conditional_restore.complete(conditional_step.work[0].activation,{{"iterationResult",2.0}},200);
 check(conditional_step.status==Status::completed && conditional_step.work.empty() &&
       conditional_step.data.at("resultObject")==Scalar(2.0) && event(conditional_step,"flow.take","complete"),
       "a true completionCondition stops remaining instances after mapped output commits");
 auto duplicate_condition=condition_source;
 const auto condition_end=duplicate_condition.find("</bpmn:multiInstanceLoopCharacteristics>");
 duplicate_condition.insert(condition_end,
   "<bpmn:completionCondition xsi:type=\"bpmn:tFormalExpression\">true()</bpmn:completionCondition>");
 rejects([&] { Program::compile(duplicate_condition,"duplicate-mi-completion-condition"); });
}
void sequential_subprocess_multi_instance(const std::filesystem::path& fixture) {
 const auto program=Program::load(fixture,"sequential-subprocess-mi-v1");
 auto execution=Execution(program);
 auto step=execution.start();
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="review",
       "sequential Sub-Process multi-instance starts its first nested task");
 auto loop_activation=[&](const ExecutionStep& current) {
  const auto found=std::find_if(current.trace.rbegin(),current.trace.rend(),[](const TraceEvent& e) {
   return e.type=="activity.start" && e.element=="reviewCycle";
  });
  return found==current.trace.rend()?std::uint64_t{0}:found->activation;
 };
 auto count=[&](const ExecutionStep& current,const std::string& type,const std::string& element) {
  return std::count_if(current.trace.begin(),current.trace.end(),[&](const TraceEvent& e) {
   return e.type==type && e.element==element;
  });
 };
 std::size_t starts=count(step,"activity.start","reviewCycle");
 std::size_t ends=0;
 const auto first_loop=loop_activation(step);
 check(first_loop!=0 && execution.checkpoint().work.at(first_loop).loop_counter==1,
       "checkpoint records the first Sub-Process instance number");
 auto restored=Execution::restore(program,checkpoint_json::decode(checkpoint_json::encode(execution.checkpoint())));
 auto previous=step.work[0].activation;
 step=restored.complete(previous,{{"decision",1.0}},100);
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].element=="review" &&
       step.work[0].activation!=previous && step.data.at("resultObject")==Scalar(1.0) &&
       count(step,"activity.end","reviewCycle")==1,
       "first Sub-Process instance commits its output before the next scope starts");
 starts+=count(step,"activity.start","reviewCycle");
 ends+=count(step,"activity.end","reviewCycle");
 const auto second_loop=loop_activation(step);
 check(second_loop!=first_loop && restored.checkpoint().scopes.count(second_loop)==1 &&
       restored.checkpoint().work.at(second_loop).loop_counter==2 &&
       restored.checkpoint().scopes.count(first_loop)==0,
       "second Sub-Process activation has a fresh scope and checkpointed counter");
 restored=Execution::restore(program,restored.checkpoint());
 previous=step.work[0].activation;
 step=restored.complete(previous,{{"decision",2.0}},200);
 check(step.status==Status::waiting && step.work.size()==1 && step.work[0].activation!=previous &&
       step.data.at("resultObject")==Scalar(2.0) &&
       restored.checkpoint().work.at(loop_activation(step)).loop_counter==3,
       "second sequential instance commits and checkpoints the third");
 starts+=count(step,"activity.start","reviewCycle");
 ends+=count(step,"activity.end","reviewCycle");
 previous=step.work[0].activation;
 step=restored.complete(previous,{{"decision",3.0}},300);
 check(step.status==Status::completed && step.work.empty() &&
       step.data.at("resultObject")==Scalar(3.0) && count(step,"activity.end","reviewCycle")==1 &&
       event(step,"flow.take","complete"),
       "last instance commits its output and releases the parent flow");
 ends+=count(step,"activity.end","reviewCycle");
 check(starts==3 && ends==3,"each sequential Sub-Process instance has one activity lifecycle");

 auto condition_source=program.source();
 const auto characteristics_end=condition_source.find("</bpmn:multiInstanceLoopCharacteristics>");
 check(characteristics_end!=std::string::npos,"Sub-Process fixture contains MI characteristics");
 condition_source.insert(characteristics_end,
   "<bpmn:completionCondition xsi:type=\"bpmn:tFormalExpression\">$numberOfCompletedInstances &gt;= 2</bpmn:completionCondition>");
 auto condition_program=Program::compile(condition_source,"sequential-subprocess-mi-completion-v1");
 auto conditional=Execution(condition_program);
 auto conditional_step=conditional.start();
 auto conditional_restore=Execution::restore(condition_program,
   checkpoint_json::decode(checkpoint_json::encode(conditional.checkpoint())));
 conditional_step=conditional_restore.complete(conditional_step.work[0].activation,{{"decision",1.0}},100);
 check(conditional_step.status==Status::waiting && conditional_step.work.size()==1 &&
       conditional_step.work[0].element=="review",
       "Sub-Process MI completion condition remains false after its first completed scope");
 conditional_restore=Execution::restore(condition_program,
   checkpoint_json::decode(checkpoint_json::encode(conditional_restore.checkpoint())));
 conditional_step=conditional_restore.complete(conditional_step.work[0].activation,{{"decision",2.0}},200);
 check(conditional_step.status==Status::completed && conditional_step.work.empty() &&
       conditional_step.data.at("resultObject")==Scalar(2.0) && event(conditional_step,"flow.take","complete"),
       "Sub-Process MI completion condition stops after second committed scope");

 auto zero_source=program.source();
 const auto cardinality=zero_source.find(">3</bpmn:loopCardinality>");
 check(cardinality!=std::string::npos,"fixture contains its literal cardinality");
 zero_source.replace(cardinality,std::string(">3</bpmn:loopCardinality>").size(),">0</bpmn:loopCardinality>");
 auto zero=Execution(Program::compile(zero_source,"subprocess-mi-zero")).start();
 check(zero.status==Status::completed && zero.work.empty() &&
       event(zero,"activity.loop.skip","reviewCycle") && event(zero,"flow.take","complete"),
       "zero sequential Sub-Process instances skip the activity");

 auto parallel_source=program.source();
 const auto sequential=parallel_source.find("isSequential=\"true\"");
 parallel_source.replace(sequential,std::string("isSequential=\"true\"").size(),"isSequential=\"false\"");
 rejects([&] { Program::compile(parallel_source,"subprocess-parallel-mi-unsupported"); });
 auto expression_source=program.source();
 const auto literal=expression_source.find(">3</bpmn:loopCardinality>");
 expression_source.replace(literal,std::string(">3</bpmn:loopCardinality>").size(),"$count");
 rejects([&] { Program::compile(expression_source,"subprocess-expression-mi-unsupported"); });
}

void parallel(const std::filesystem::path& fixture) {
 for (const auto first : {0,1}) {
  auto process = Execution::load(fixture,"v1");
  const auto started = process.start({{"orderTotal",125.5}});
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
  std::ifstream input(fixture,std::ios::binary);
  check(input.is_open(),"inclusive fixture can be read for the ignored default condition");
  std::string source((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
  const std::string default_flow="<bpmn:sequenceFlow id=\"skip\" sourceRef=\"fork\" targetRef=\"join\"/>";
  const auto default_position=source.find(default_flow);
  check(default_position!=std::string::npos,"inclusive default flow is present");
  const std::string conditional_default=
    "<bpmn:sequenceFlow id=\"skip\" sourceRef=\"fork\" targetRef=\"join\">"
    "<bpmn:conditionExpression language=\"urn:ignored\">true()</bpmn:conditionExpression>"
    "</bpmn:sequenceFlow>";
  source.replace(default_position,default_flow.size(),conditional_default);
  const auto program=Program::compile(source,"inclusive-ignored-default-condition");
  for (const bool legal : {false,true}) {
   for (const bool finance : {false,true}) {
    auto process=Execution(program);
    const auto done=process.start({{"needLegal",legal},{"needFinance",finance}});
    check(event(done,"flow.take","skip")==!(legal || finance) &&
          event(done,"flow.take","toLegal")==legal && event(done,"flow.take","toFinance")==finance,
          "inclusive gateway ignores its default condition for every normal-branch combination");
   }
  }
}

void event_based(const std::filesystem::path& fixture) {
 std::ifstream input(fixture,std::ios::binary);
 check(input.is_open(),"shared message fixture can be read as raw XML");
 const std::string source((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
 const auto program=Program::load(fixture,"v1");
 for (const auto first : {0,1}) {
  auto process = Execution(program);
  const auto armed = process.start();
  check(armed.status==Status::waiting && armed.tokens.empty() && armed.work.size()==2 &&
        armed.work[0].trigger=="readySignal" && armed.work[1].trigger=="cancelRequest" &&
        !event(armed,"activity.end","choose"),"event gateway holds both alternatives until a trigger wins");
  const auto& winner = armed.work[first];
  const auto& withdrawn = armed.work[1-first];
  rejects([&] { process.complete(winner.activation); });
  rejects([&] { process.trigger(winner.activation,withdrawn.trigger); });
  check(process.snapshot().work.size()==2,"an unrelated trigger does not resolve the race");
  auto restored=Execution::restore(program,process.checkpoint());
  const auto done = restored.trigger(winner.activation,winner.trigger);
  check(done.status==Status::completed && done.tokens.empty() && done.work.empty() &&
        event(done,"activity.catch",winner.element) && event(done,"activity.end",winner.element) &&
        event(done,"activity.discard",withdrawn.element) && !event(done,"activity.end",withdrawn.element) &&
        event(done,"flow.take",first==0 ? "fulfil" : "cancelWork") &&
        !event(done,"flow.take",first==0 ? "cancelWork" : "fulfil"),
        "signal or restored shared Message Catch wins exclusively");
  rejects([&] { restored.trigger(withdrawn.activation,withdrawn.trigger); });
 }

 auto invalid=source;
 const auto reference=invalid.find("<bpmn:eventDefinitionRef>MessageDefinition_Cancel</bpmn:eventDefinitionRef>");
 check(reference!=std::string::npos,"shared Message Event Definition reference is present");
 invalid.replace(reference,std::string("<bpmn:eventDefinitionRef>MessageDefinition_Cancel</bpmn:eventDefinitionRef>").size(),
                 "<bpmn:eventDefinitionRef>MissingMessageDefinition</bpmn:eventDefinitionRef>");
 rejects([&] { Program::compile(invalid,"missing-shared-message"); });
 invalid=source;
 const auto declaration=invalid.find("<bpmn:messageEventDefinition id=\"MessageDefinition_Cancel\" messageRef=\"cancelRequest\" />");
 check(declaration!=std::string::npos,"shared Message Event Definition declaration is present");
 invalid.replace(declaration,std::string("<bpmn:messageEventDefinition id=\"MessageDefinition_Cancel\" messageRef=\"cancelRequest\" />").size(),
                 "<bpmn:signalEventDefinition id=\"MessageDefinition_Cancel\" signalRef=\"cancelRequest\" />");
 rejects([&] { Program::compile(invalid,"wrong-shared-message-type"); });
 invalid=source;
 const auto process_close=invalid.find("</bpmn:process>");
 check(process_close!=std::string::npos,"event-based process close tag is present");
 invalid.insert(process_close,
                 "<bpmn:sequenceFlow id=\"extraReady\" sourceRef=\"choose\" targetRef=\"ready\"/>\n");
 rejects_with([&] { (void)Program::compile(invalid,"event-target-with-extra-incoming"); },
              "exclusively attached");
 invalid=source;
 const auto close=invalid.find("</bpmn:definitions>");
 check(close!=std::string::npos,"definitions close tag is present");
 invalid.insert(close,"  <bpmn:messageEventDefinition id=\"MessageDefinition_Cancel\" messageRef=\"cancelRequest\" />\n");
 rejects([&] { Program::compile(invalid,"duplicate-shared-message"); });
}

void event_gateway_start_sources(const std::filesystem::path& fixture) {
 std::ifstream input(fixture,std::ios::binary);
 check(input.is_open(),"event-based gateway fixture can be read");
 std::string source((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
 const auto process=source.find("<bpmn:process id=\"eventRace\"");
 check(process!=std::string::npos,"event-based process declaration is present");
 source.insert(process,
  "<bpmn:signal id=\"startSignalA1\"/><bpmn:signal id=\"startSignalA2\"/>"
  "<bpmn:signal id=\"startSignalB1\"/><bpmn:signal id=\"startSignalB2\"/>");
 const auto close=source.find("</bpmn:process>");
 check(close!=std::string::npos,"event-based process close tag is present");
 const std::string starts=R"xml(
    <bpmn:eventBasedGateway id="startChoiceA" instantiate="true" eventGatewayType="Exclusive"/>
    <bpmn:intermediateCatchEvent id="startA1"><bpmn:signalEventDefinition signalRef="startSignalA1"/></bpmn:intermediateCatchEvent>
    <bpmn:intermediateCatchEvent id="startA2"><bpmn:signalEventDefinition signalRef="startSignalA2"/></bpmn:intermediateCatchEvent>
    <bpmn:endEvent id="startA1Done"/>
    <bpmn:endEvent id="startA2Done"/>
    <bpmn:eventBasedGateway id="startChoiceB" instantiate="true" eventGatewayType="Exclusive"/>
    <bpmn:intermediateCatchEvent id="startB1"><bpmn:signalEventDefinition signalRef="startSignalB1"/></bpmn:intermediateCatchEvent>
    <bpmn:intermediateCatchEvent id="startB2"><bpmn:signalEventDefinition signalRef="startSignalB2"/></bpmn:intermediateCatchEvent>
    <bpmn:endEvent id="startB1Done"/>
    <bpmn:endEvent id="startB2Done"/>
    <bpmn:sequenceFlow id="startA1Path" sourceRef="startChoiceA" targetRef="startA1"/>
    <bpmn:sequenceFlow id="startA2Path" sourceRef="startChoiceA" targetRef="startA2"/>
    <bpmn:sequenceFlow id="startA1End" sourceRef="startA1" targetRef="startA1Done"/>
    <bpmn:sequenceFlow id="startA2End" sourceRef="startA2" targetRef="startA2Done"/>
    <bpmn:sequenceFlow id="startB1Path" sourceRef="startChoiceB" targetRef="startB1"/>
    <bpmn:sequenceFlow id="startB2Path" sourceRef="startChoiceB" targetRef="startB2"/>
    <bpmn:sequenceFlow id="startB1End" sourceRef="startB1" targetRef="startB1Done"/>
    <bpmn:sequenceFlow id="startB2End" sourceRef="startB2" targetRef="startB2Done"/>
)xml";
 source.insert(close,starts);
 const auto program=Program::compile(source,"event-gateway-start-v1");

 auto ordinary=Execution(program);
 const auto ordinary_waiting=ordinary.start();
 check(ordinary_waiting.status==Status::waiting && ordinary_waiting.work.size()==2 &&
       ordinary_waiting.work[0].element=="ready" && ordinary_waiting.work[1].element=="cancel",
       "ordinary Start Event remains independently selectable with multiple event-start gateways present");

 auto ambiguous=Execution(program);
 rejects([&] { ambiguous.start_from_event_gateway("choose"); });
 check(ambiguous.snapshot().status==Status::ready,
       "a non-instantiating gateway cannot be selected as a process start");
 const auto ordinary_after_rejection=ambiguous.start();
 check(ordinary_after_rejection.work.size()==2,
       "rejected start-source selection leaves the execution unstarted");

 auto first_gateway=Execution(program);
 const auto first_armed=first_gateway.start_from_event_gateway("startChoiceA");
 check(first_armed.status==Status::waiting && first_armed.work.size()==2 &&
       first_armed.work[0].element=="startA1" && first_armed.work[1].element=="startA2" &&
       !event(first_armed,"activity.wait","startB1"),
       "selected first gateway arms only its own event alternatives");
 const auto losing=first_armed.work[1];
 const auto first_done=first_gateway.trigger(first_armed.work[0].activation,"startSignalA1");
 check(first_done.status==Status::completed && first_done.work.empty() &&
       event(first_done,"activity.catch","startA1") && event(first_done,"flow.take","startA1End") &&
       event(first_done,"activity.discard","startA2") &&
       !event(first_done,"flow.take","startA2End"),
       "first start event instantiates the chosen route and withdraws its competitor");
 rejects([&] { first_gateway.trigger(losing.activation,"startSignalA2"); });

 auto second_gateway=Execution(program);
 const auto second_armed=second_gateway.start_from_event_gateway("startChoiceB");
 check(second_armed.status==Status::waiting && second_armed.work.size()==2 &&
       second_armed.work[0].element=="startB1" && second_armed.work[1].element=="startB2",
       "a second instantiated gateway is independently selectable");
 const auto second_done=second_gateway.trigger(second_armed.work[1].activation,"startSignalB2");
 check(second_done.status==Status::completed && event(second_done,"activity.catch","startB2") &&
       event(second_done,"flow.take","startB2End") &&
       !event(second_done,"flow.take","startB1End"),
       "the selected event in the second gateway reaches its own continuation");

 const std::string gateway_only=R"xml(<?xml version="1.0" encoding="UTF-8"?>
<bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL" id="gatewayOnlyDefinitions" targetNamespace="urn:raftdb:event-gateway-only">
 <bpmn:signal id="onlySignalA"/><bpmn:signal id="onlySignalB"/>
 <bpmn:process id="gatewayOnly" isExecutable="true">
  <bpmn:eventBasedGateway id="onlyGateway" instantiate="true" eventGatewayType="Exclusive"/>
  <bpmn:intermediateCatchEvent id="onlyCatchA"><bpmn:signalEventDefinition signalRef="onlySignalA"/></bpmn:intermediateCatchEvent>
  <bpmn:intermediateCatchEvent id="onlyCatchB"><bpmn:signalEventDefinition signalRef="onlySignalB"/></bpmn:intermediateCatchEvent>
  <bpmn:endEvent id="onlyDoneA"/><bpmn:endEvent id="onlyDoneB"/>
  <bpmn:sequenceFlow id="onlyPathA" sourceRef="onlyGateway" targetRef="onlyCatchA"/>
  <bpmn:sequenceFlow id="onlyPathB" sourceRef="onlyGateway" targetRef="onlyCatchB"/>
  <bpmn:sequenceFlow id="onlyEndA" sourceRef="onlyCatchA" targetRef="onlyDoneA"/>
  <bpmn:sequenceFlow id="onlyEndB" sourceRef="onlyCatchB" targetRef="onlyDoneB"/>
 </bpmn:process>
</bpmn:definitions>)xml";
 const auto only_program=Program::compile(gateway_only,"event-gateway-only-start");
 Execution only(only_program);
 rejects([&] { (void)only.start(); });
 const auto only_armed=only.start_from_event_gateway("onlyGateway");
 check(only_armed.status==Status::waiting && only_armed.work.size()==2 &&
       only_armed.work[0].element=="onlyCatchA",
       "a process with only an instantiated Exclusive Event-Based Gateway is selectable and arms its catches");
 const auto waiting_checkpoint=only.checkpoint();
 check(waiting_checkpoint.races.size()==1 && waiting_checkpoint.races.begin()->first==1 &&
       waiting_checkpoint.races.begin()->second.element=="onlyGateway",
       "the instantiated root gateway race is checkpointed with activation one");
 auto restored_only=Execution::restore(only_program,
  checkpoint_json::decode(checkpoint_json::encode(waiting_checkpoint)));
 const auto restored_waiting=restored_only.snapshot();
 check(restored_waiting.status==Status::waiting && restored_waiting.work.size()==2 &&
       restored_waiting.work[0].element=="onlyCatchA",
       "a gateway-start event race with activation one survives checkpoint restore");
 const auto only_done=restored_only.trigger(restored_waiting.work[0].activation,"onlySignalA");
 check(only_done.status==Status::completed && event(only_done,"activity.catch","onlyCatchA") &&
       event(only_done,"flow.take","onlyEndA") && !event(only_done,"flow.take","onlyEndB"),
       "the restored gateway-start race accepts the winning catch and completes its route");

 auto parallel=source;
 const auto exclusive=parallel.find("id=\"startChoiceB\" instantiate=\"true\" eventGatewayType=\"Exclusive\"");
 check(exclusive!=std::string::npos,"second start gateway has explicit exclusive type");
 parallel.replace(exclusive,std::string("id=\"startChoiceB\" instantiate=\"true\" eventGatewayType=\"Exclusive\"").size(),
                  "id=\"startChoiceB\" instantiate=\"true\" eventGatewayType=\"Parallel\"");
 rejects([&] { (void)Program::compile(parallel,"unsupported-parallel-start-gateway"); });

 auto incoming=source;
 const auto process_close=incoming.find("</bpmn:process>");
 check(process_close!=std::string::npos,"process close tag for invalid incoming test is present");
 incoming.insert(process_close,
                 "<bpmn:sequenceFlow id=\"invalidGatewayIncoming\" sourceRef=\"start\" targetRef=\"startChoiceA\"/>");
 rejects([&] { (void)Program::compile(incoming,"event-gateway-start-with-incoming"); });
}

void complex(const std::filesystem::path& fixture) {
 for (const bool report_remaining : {false,true}) {
  for (const auto first : {0,1,2}) {
   const auto second = (first+1)%3, third = (first+2)%3;
   const std::string flows[] = {"one","two","three"};
   auto process = Execution::load(fixture,"v1");
   const auto started = process.start({{"reportRemaining",report_remaining}});
   check(started.work.size()==3 && started.complex_waiting_for_reset.empty(),"three candidates start");
   const auto one = process.complete(started.work[first].activation);
   check(one.work.size()==2 && one.tokens==std::map<std::string,std::size_t>{{flows[first],1}} &&
         one.complex_waiting_for_reset.empty() && !event(one,"gateway.activate","quorum"),
         "one marked flow is below the complex activation threshold");
   const auto two = process.complete(started.work[second].activation);
   std::vector<std::string> consumed{flows[std::min(first,second)],flows[std::max(first,second)]};
   check(two.status==Status::waiting && two.work.size()==1 && two.tokens.empty() &&
         two.complex_waiting_for_reset.at("quorum")==consumed &&
         event(two,"gateway.activate","quorum") && event(two,"flow.take","reached") &&
         !event(two,"gateway.reset","quorum") && !event(two,"flow.take","reviewed"),
         "two arrivals activate once and remember the consumed incoming flows");
   const auto reset = process.complete(started.work[third].activation);
   check(reset.status==Status::completed && reset.tokens.empty() && reset.work.empty() &&
         reset.complex_waiting_for_reset.empty() && event(reset,"gateway.reset","quorum") &&
         !event(reset,"flow.take","reached") && event(reset,"flow.take","reviewed")==report_remaining,
         "last arrival resets the gateway with phase-specific output and may emit nothing");
  }
 }
}


void complex_default_condition(const std::filesystem::path& fixture) {
 std::ifstream input(fixture,std::ios::binary);
 const std::string original((std::istreambuf_iterator<char>(input)),
                            std::istreambuf_iterator<char>());
 check(!input.bad(),"complex gateway fixture can be read");
 auto source=original;
 const std::string gateway="<bpmn:complexGateway id=\"quorum\">";
 check(source.find(gateway)!=std::string::npos,"complex gateway fixture has target gateway");
 source.replace(source.find(gateway),gateway.size(),
                "<bpmn:complexGateway id=\"quorum\" default=\"reached\">");
 const std::string condition=
   "<bpmn:conditionExpression xsi:type=\"bpmn:tFormalExpression\">$waitingForStart</bpmn:conditionExpression>";
 check(source.find(condition)!=std::string::npos,"default branch has its original condition");
 source.replace(source.find(condition),condition.size(),
                "<bpmn:conditionExpression language=\"urn:unsupported\">true()</bpmn:conditionExpression>");
 const auto program=Program::compile(source,"complex-default-condition-v1");
 for (const bool report_remaining : {false,true}) {
  auto process=Execution(program);
  const auto started=process.start({{"reportRemaining",report_remaining}});
  check(started.work.size()==3,"all complex gateway inputs start");
  const auto one=process.complete(started.work[0].activation);
  check(one.work.size()==2 && !event(one,"gateway.activate","quorum"),
        "complex gateway waits below its activation threshold");
  const auto activated=process.complete(one.work[0].activation);
  check(activated.work.size()==1 && event(activated,"gateway.activate","quorum") &&
        event(activated,"flow.take","reached") && !event(activated,"flow.take","reviewed"),
        "unsupported expression on the default flow is ignored at activation");
  const auto reset=process.complete(activated.work[0].activation);
  check(reset.status==Status::completed && event(reset,"gateway.reset","quorum") &&
        event(reset,"flow.take","reviewed")==report_remaining &&
        event(reset,"flow.take","reached")!=report_remaining,
        "complex gateway reset uses non-default condition first and default only as fallback");
 }
}

void complex_repeat(const std::filesystem::path& fixture) {
 auto process = Execution::load(fixture,"v1");
 const auto started = process.start();
 check(started.work.size()==4 && started.work[0].element=="first" &&
       started.work[1].element=="duplicate" && started.work[2].element=="second" &&
       started.work[3].element=="late","all four inputs are available");
 process.complete(started.work[0].activation);
 const auto activated = process.complete(started.work[2].activation);
 check(event(activated,"gateway.activate","quorum") && event(activated,"flow.take","success"),
       "two distinct flows start the gateway");
 const auto repeated = process.complete(started.work[1].activation);
 const auto one_token = std::map<std::string,std::size_t>{{"one",1}};
 check(repeated.tokens==one_token && !event(repeated,"gateway.reset","quorum"),
       "a repeated mark on an already consumed flow does not satisfy the missing third input");
 const auto reset = process.complete(started.work[3].activation);
 check(reset.status==Status::blocked && reset.work.empty() && reset.tokens==one_token &&
       reset.complex_waiting_for_reset.empty() && event(reset,"gateway.reset","quorum") &&
       !event(reset,"flow.take","success"),"reset consumes only previously unconsumed inputs");
}

void checkpoints(const std::filesystem::path& fixtures) {
 const auto original = Program::load(fixtures/"routing.bpmn","p-1");
 const auto program = Program::compile(original.source(),original.version());
 check(program.process()=="routing" && program.fingerprint().size()==64 &&
       program.fingerprint()==original.fingerprint(),"stored immutable program is reopened by fingerprint");
 auto execution = Execution(original);
 auto empty = execution.checkpoint();
 check(Execution::restore(program,empty).snapshot().status==Status::ready,"unstarted checkpoint");
 empty.next_activation = 2;
 rejects([&] { Execution::restore(program,empty); });
 const auto started = execution.start({{"amount",125.5}});
 const auto saved = execution.checkpoint();
 auto changed = original.source();
 const auto threshold = changed.find("90");
 check(threshold != std::string::npos,"expected example threshold");
 changed.replace(threshold,2,"95");
 const auto modified = Program::compile(changed,original.version());
 check(modified.fingerprint()!=program.fingerprint(),"same version with different source has different fingerprint");
 rejects([&] { Execution::restore(modified,saved); });
 rejects([&] { Execution::restore(Program::compile(original.source(),"p-2"),saved); });
 check(saved.work.at(started.work[0].activation).inputs==Values{{"reviewAmount",125.5}},
       "checkpoint retains captured activity inputs");
 auto reopened = Execution::restore(program,saved);
 auto done = reopened.complete(started.work[0].activation,{{"reviewScore",91.0}});
 check(done.status==Status::completed && event(done,"flow.take","automaticFlow") &&
       done.data.at("score")==Scalar(91.0),"completion after reboot preserves mappings and routing");
 auto completed = Execution::restore(program,reopened.checkpoint());
 rejects([&] { completed.complete(started.work[0].activation,{{"reviewScore",91.0}}); });

 const auto race_program = Program::load(fixtures/"event-based.bpmn","v1");
 auto waiting = Execution(race_program);
 const auto armed = waiting.start();
 const auto race = waiting.checkpoint();
 auto broken = race;
 broken.work.erase(armed.work[0].activation);
 rejects([&] { Execution::restore(race_program,broken); });
 auto race_reopened = Execution::restore(race_program,race);
 const auto winner = race_reopened.trigger(armed.work[1].activation,armed.work[1].trigger);
 check(winner.status==Status::completed && event(winner,"activity.discard","ready") &&
       event(winner,"flow.take","cancelWork"),"reopened event race withdraws the same losing activation");

 const auto complex_program = Program::load(fixtures/"complex.bpmn","v1");
 auto partially_marked = Execution(complex_program);
 const auto ready = partially_marked.start({{"reportRemaining",true}});
 partially_marked.complete(ready.work[0].activation);
 auto marked = partially_marked.checkpoint();
 check(marked.tokens.at("one")==1,"checkpoint retains unconsumed incoming tokens");
 auto unknown = marked;
 unknown.tokens.emplace("unknown",1);
 rejects([&] { Execution::restore(complex_program,unknown); });
 auto first_reopened = Execution::restore(complex_program,marked);
 const auto activation = first_reopened.complete(ready.work[1].activation);
 check(event(activation,"flow.take","reached"),"reopened mark counts toward the complex threshold");
 const auto resetting = first_reopened.checkpoint();
 auto invalid = resetting;
 invalid.resetting["quorum"]={"reached"};
 rejects([&] { Execution::restore(complex_program,invalid); });
 auto second_reopened = Execution::restore(complex_program,resetting);
 const auto reset = second_reopened.complete(ready.work[2].activation);
 check(reset.status==Status::completed && event(reset,"gateway.reset","quorum") &&
       event(reset,"flow.take","reviewed") && !event(reset,"flow.take","reached"),
       "checkpoint keeps consumed flows and the complex gateway phase");
}

void timer(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto armed = execution.start({},100);
 check(armed.work.size()==2 && armed.work[0].trigger=="replySignal" &&
       armed.work[1].due==5350 && event(armed,"activity.timer","deadline"),"absolute timer due is derived at activation");
 const auto deadline = armed.work[1].activation;
 const auto saved = execution.checkpoint();
 auto reopened = Execution::restore(program,saved);
 rejects([&] { reopened.complete(deadline); });
 rejects([&] { reopened.fire_timer(deadline,5349,5350); });
 rejects([&] { reopened.fire_timer(deadline,5350,5349); });
 check(reopened.snapshot().work[1].due==5350,"bad fires leave the original deadline intact");
 const auto elapsed = reopened.fire_timer(deadline,5350,5350);
 check(elapsed.status==Status::completed && event(elapsed,"activity.timeout","deadline") &&
       event(elapsed,"flow.take","expire") && event(elapsed,"activity.discard","reply"),
       "a due timer resumes the deadline path and withdraws the reply");
 rejects([&] { reopened.fire_timer(deadline,5350,5350); });
 auto replied = Execution::restore(program,saved);
 const auto signal = replied.trigger(armed.work[0].activation,"replySignal",200);
 check(signal.status==Status::completed && event(signal,"activity.discard","deadline") &&
       event(signal,"flow.take","fulfil"),"a reply removes the durable timer");
 rejects([&] { replied.fire_timer(deadline,5350,5350); });
}

void correlation(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const std::string order = "R-123";
 const auto started = execution.start({{"order",order},{"attempt",1.0}});
 check(started.work.size()==2 && started.work[1].correlated,
       "reply is already subscribed when the parallel amendment begins");
 const auto armed = execution.complete(started.work[0].activation,{{"newAttempt",2.0}});
 const auto message = "acknowledgement";
 check(armed.status==Status::waiting && armed.work.size()==1 && armed.work[0].correlated &&
       armed.work[0].trigger==message && armed.work[0].activation==started.work[1].activation &&
       armed.data.at("attempt")==Scalar(2.0),
       "correlation uses the updated process data objects");
 const auto id = armed.work[0].activation;
 auto reopened = Execution::restore(program,execution.checkpoint());
 rejects([&] { reopened.trigger(id,message); });
 rejects([&] { reopened.deliver(message,{{"incomingOrder",order}}); });
 rejects([&] { reopened.deliver(message,{{"incomingOrder",order},{"incomingAttempt",1.0}}); });
 rejects([&] { reopened.deliver(message,{{"incomingOrder",order},{"incomingAttempt",std::string("2")}}); });
 rejects([&] { reopened.deliver(message,{{"incomingOrder",std::string("other")},{"incomingAttempt",2.0}}); });
 check(reopened.snapshot().work[0].activation==id,"bad deliveries leave the subscribed activation pending");
 const auto done = reopened.deliver(message,{{"incomingOrder",order},{"incomingAttempt",2.0}});
 check(done.status==Status::completed && event(done,"activity.catch","received") &&
       event(done,"flow.take","fulfilled"),"matching composite key resumes the process");
 rejects([&] { reopened.deliver(message,{{"incomingOrder",order},{"incomingAttempt",2.0}}); });
}

Work pending(const ExecutionStep& step,const std::string& element) {
 const auto found = std::find_if(step.work.begin(),step.work.end(),[&](const Work& task) { return task.element==element; });
 if (found==step.work.end()) throw std::runtime_error("missing pending BPMN work: " + element);
 return *found;
}
void signal_throw_broadcast(const std::filesystem::path& fixture) {
 std::ifstream input(fixture,std::ios::binary);
 check(input.is_open(),"shared Signal fixture can be read as raw XML");
 const std::string source((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto armed = execution.start();
 check(armed.status==Status::waiting && armed.work.size()==5 &&
       pending(armed,"north").trigger=="notice" && pending(armed,"south").trigger=="notice" &&
       pending(armed,"raceCatch").trigger=="notice" && pending(armed,"deadline").due.has_value(),
       "shared Signal Event Definition arms each catch and the event-gateway competitor");
 const auto emitter = pending(armed,"emit").activation;
 auto restored = Execution::restore(program,execution.checkpoint());
 const auto done = restored.complete(emitter);
 check(done.status==Status::completed && done.work.empty() && done.scopes.empty() &&
       event(done,"activity.catch","north") && event(done,"activity.catch","south") &&
       event(done,"activity.catch","raceCatch") && event(done,"activity.discard","deadline") &&
       !event(done,"activity.end","deadline") && event(done,"activity.end","signalThrow") &&
       event(done,"activity.end","join") && event(done,"activity.end","end"),
       "one restored Signal Throw Event broadcasts to all catches, cancels the race loser, and joins once");

 auto invalid=source;
 const auto reference=invalid.find("<bpmn:eventDefinitionRef>SignalDefinition_Notice</bpmn:eventDefinitionRef>");
 check(reference!=std::string::npos,"shared Signal Event Definition reference is present");
 invalid.replace(reference,std::string("<bpmn:eventDefinitionRef>SignalDefinition_Notice</bpmn:eventDefinitionRef>").size(),
                 "<bpmn:eventDefinitionRef>MissingSignalDefinition</bpmn:eventDefinitionRef>");
 rejects([&] { Program::compile(invalid,"missing-shared-signal"); });
 invalid=source;
 const auto declaration=invalid.find("<bpmn:signalEventDefinition id=\"SignalDefinition_Notice\" signalRef=\"notice\" />");
 check(declaration!=std::string::npos,"shared Signal Event Definition declaration is present");
 invalid.replace(declaration,std::string("<bpmn:signalEventDefinition id=\"SignalDefinition_Notice\" signalRef=\"notice\" />").size(),
                 "<bpmn:messageEventDefinition id=\"SignalDefinition_Notice\" messageRef=\"notice\" />");
 rejects([&] { Program::compile(invalid,"wrong-shared-definition-type"); });
 invalid=source;
 const auto close=invalid.find("</bpmn:definitions>");
 check(close!=std::string::npos,"definitions close tag is present");
 invalid.insert(close,"  <bpmn:signalEventDefinition id=\"SignalDefinition_Notice\" signalRef=\"notice\" />\n");
 rejects([&] { Program::compile(invalid,"duplicate-shared-signal"); });
}


void escalation_boundary_noninterrupt(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto started = execution.start({},1000);
 const auto owner = pending(started,"review").activation;
 const auto raise = pending(started,"raise").activation;
 const auto boundary = pending(started,"escalationBoundary");
 check(started.status==Status::waiting && started.work.size()==3 &&
       boundary.attached_to==owner && boundary.trigger=="Escalation_Notice",
       "non-interrupting Escalation Boundary arms on its owning activity");
 const auto checkpoint = execution.checkpoint();
 auto reopened = Execution::restore(program,checkpoint);
 rejects([&] { reopened.trigger(boundary.activation,"Escalation_Notice",1050); });
 const auto escalated = reopened.complete(raise,{},1100);
 check(event(escalated,"activity.catch","escalationBoundary") &&
       event(escalated,"activity.end","escalationThrow") &&
       event(escalated,"flow.take","handlerFlow") &&
       pending(escalated,"review").activation==owner &&
       pending(escalated,"escalationBoundary").attached_to==owner &&
       pending(escalated,"escalationBoundary").activation!=boundary.activation,
       "matching throw runs the boundary handler while retaining and rearming the owner");
 auto afterThrow = Execution::restore(program,reopened.checkpoint());
 const auto completed = afterThrow.complete(owner,{},1200);
 check(completed.status==Status::completed && completed.work.empty() &&
       event(completed,"activity.end","review") && !event(completed,"activity.catch","escalationBoundary"),
       "normal owner completion withdraws the rearmed escalation boundary");
}

void escalation_boundary_interrupt(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto started = execution.start({},1000);
 const auto owner = pending(started,"review").activation;
 const auto raise = pending(started,"raise").activation;
 const auto escalated = execution.complete(raise,{},1100);
 check(escalated.status==Status::completed && escalated.work.empty() &&
       event(escalated,"activity.catch","escalationBoundary") &&
       event(escalated,"activity.discard","review") &&
       !event(escalated,"activity.end","review") &&
       event(escalated,"activity.end","handleEscalation") &&
       event(escalated,"activity.end","raiseEnd"),
       "interrupting escalation cancels the activity and completes the handler path");
 rejects([&] { execution.complete(owner); });
}

void escalation_unhandled(const std::filesystem::path& fixture) {
 auto execution = Execution::load(fixture,"v1");
 const auto started = execution.start();
 const auto raise = pending(started,"raise").activation;
 const auto completed = execution.complete(raise);
 check(completed.status==Status::completed && completed.work.empty() &&
       event(completed,"activity.end","escalationThrow") &&
       event(completed,"flow.take","throwEnd") && !event(completed,"activity.catch","escalationThrow"),
       "an unhandled escalation continues through the throw event's normal outgoing flow");
}

void escalation_ambiguous_handler_refusal(const std::filesystem::path& fixture) {
 auto execution = Execution::load(fixture,"v1");
 const auto started = execution.start();
 check(started.status==Status::waiting && started.work.size()==5,
       "both same-code escalation boundaries and their owners are armed");
 const auto raise = pending(started,"raise").activation;
 const auto before = checkpoint_json::encode(execution.checkpoint());
 rejects([&] { execution.complete(raise); });
 const auto after = checkpoint_json::encode(execution.checkpoint());
 const auto unchanged = execution.snapshot();
 check(before==after && unchanged.status==Status::waiting && unchanged.work.size()==5 &&
       pending(unchanged,"reviewA").activation==pending(started,"reviewA").activation &&
       pending(unchanged,"reviewB").activation==pending(started,"reviewB").activation &&
       pending(unchanged,"catchA").attached_to==pending(started,"catchA").attached_to &&
       pending(unchanged,"catchB").attached_to==pending(started,"catchB").attached_to,
       "ambiguous simultaneous handlers fail closed without changing the case");
}

void escalation_profile_refusals(const std::filesystem::path& fixtures) {
 rejects([&] { Program::load(fixtures/"escalation-invalid-payload.bpmn","v1"); });
 rejects([&] { Program::load(fixtures/"escalation-invalid-catch.bpmn","v1"); });
 rejects([&] { Program::load(fixtures/"escalation-invalid-multiple.bpmn","v1"); });
}

void boundary(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto armed = execution.start({},1000);
 const auto owner = pending(armed,"review").activation;
 const auto reminder = pending(armed,"reminder");
 const auto signal = pending(armed,"status");
 const auto cancel = pending(armed,"cancel");
 const auto deadline = pending(armed,"deadline");
 check(armed.work.size()==5 && reminder.due==3000 && deadline.due==6000 &&
       reminder.attached_to==owner && signal.attached_to==owner &&
       cancel.attached_to==owner && deadline.attached_to==owner,"boundary waits arm with their owner's activation");
 const auto saved = execution.checkpoint();
 auto broken = saved;
 broken.work.at(reminder.activation).attached_to = deadline.activation;
 rejects([&] { Execution::restore(program,broken); });
 broken = saved;
 broken.work.erase(reminder.activation);
 rejects([&] { Execution::restore(program,broken); });
 broken = saved;
 broken.work.at(owner).fired_boundary_timers = {"deadline"};
 rejects([&] { Execution::restore(program,broken); });
 rejects([&] { execution.complete(signal.activation); });
 rejects([&] { execution.fire_timer(reminder.activation,2999,3000); });

 const auto fired = execution.fire_timer(reminder.activation,3000,3000);
 check(pending(fired,"review").activation==owner && event(fired,"flow.take","remind") &&
       !event(fired,"activity.discard","review"),"non-interrupting duration takes the handler without stopping its owner");
 auto restored = Execution::restore(program,execution.checkpoint());
 rejects([&] { restored.fire_timer(reminder.activation,3000,3000); });
 const auto signaled = restored.trigger(signal.activation,"statusUpdate",3100);
 const auto rearmed = pending(signaled,"status");
 check(rearmed.activation!=signal.activation && rearmed.attached_to==owner &&
       pending(signaled,"noticeTask").activation>signal.activation,"non-interrupting signal rearms with a new activation");
 rejects([&] { restored.trigger(signal.activation,"statusUpdate",3200); });
 const auto signaled_again = restored.trigger(rearmed.activation,"statusUpdate",3200);
 check(std::count_if(signaled_again.work.begin(),signaled_again.work.end(),[](const Work& task) {
  return task.element=="noticeTask";
 })==2,"each further signal starts an independent handler");
 const auto normal = restored.complete(owner,{},3300);
 check(normal.work.size()==3 && event(normal,"flow.take","finish") &&
       event(normal,"activity.discard","deadline") && event(normal,"activity.discard","cancel") &&
       std::none_of(normal.work.begin(),normal.work.end(),[](const Work& task) { return task.attached_to!=0; }),
       "normal completion withdraws listeners and preserves handler work");
 rejects([&] { restored.fire_timer(deadline.activation,6000,6000); });
 for (const auto& task : normal.work) restored.complete(task.activation);
 check(restored.snapshot().status==Status::completed,"all parallel boundary handlers have completed");

 auto interrupted = Execution::restore(program,saved);
 interrupted.trigger(signal.activation,"statusUpdate",2000);
 const auto timed_out = interrupted.fire_timer(deadline.activation,6000,6000);
 check(timed_out.work.size()==1 && timed_out.work.front().element=="noticeTask" &&
       event(timed_out,"activity.discard","review") && event(timed_out,"activity.discard","reminder") &&
       event(timed_out,"flow.take","expire") && !event(timed_out,"flow.take","finish"),
       "interrupting duration discards its task and siblings without canceling an outstanding handler");
 rejects([&] { interrupted.complete(owner); });
 rejects([&] { interrupted.trigger(cancel.activation,"cancellation"); });
 auto cancelled = Execution::restore(program,saved);
 const auto by_message = cancelled.trigger(cancel.activation,"cancellation",1500);
 check(by_message.status==Status::completed && event(by_message,"activity.discard","review") &&
       event(by_message,"flow.take","abort") && !event(by_message,"flow.take","finish"),
       "interrupting message follows only its exception flow");

 auto invalid = program.source();
 auto at = invalid.find("attachedToRef=\"review\"");
 invalid.replace(at,std::string("attachedToRef=\"review\"").size(),"attachedToRef=\"start\"");
 rejects([&] { Program::compile(invalid,"bad-owner"); });
 invalid = program.source();
 at = invalid.find("targetRef=\"review\"");
 invalid.replace(at,std::string("targetRef=\"review\"").size(),"targetRef=\"reminder\"");
 rejects([&] { Program::compile(invalid,"bad-incoming-flow"); });
}

void parallel_boundaries(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto armed = execution.start({},1000);
 check(armed.work.size()==4 && armed.work[0].element=="review" && armed.work[2].element=="review" &&
       armed.work[1].attached_to==armed.work[0].activation && armed.work[3].attached_to==armed.work[2].activation,
       "parallel visits of the same activity have separate boundary waits");
 auto reopened = Execution::restore(program,execution.checkpoint());
 const auto first = reopened.fire_timer(armed.work[1].activation,6000,6000);
 check(first.work.size()==2 && first.work[0].activation==armed.work[2].activation &&
       first.work[1].activation==armed.work[3].activation,"interrupting one visit keeps the other activity and deadline");
 rejects([&] { reopened.complete(armed.work[0].activation); });
 const auto done = reopened.complete(armed.work[2].activation,{},6000);
 check(done.status==Status::completed && event(done,"flow.take","finish"),
       "second visit can follow its normal path");
}

void correlated_boundary(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const std::string order = "R-123";
 const auto armed = execution.start({{"order",order}});
 const auto cancel = pending(armed,"cancel");
 check(cancel.correlated && cancel.attached_to==pending(armed,"review").activation,
       "boundary message is bound to the activity and the case correlation key");
 auto reopened = Execution::restore(program,execution.checkpoint());
 rejects([&] { reopened.trigger(cancel.activation,"cancellation"); });
 rejects([&] { reopened.deliver("cancellation",{{"incomingOrder",false}}); });
 rejects([&] { reopened.deliver("cancellation",{{"incomingOrder",std::string("other")}}); });
 check(pending(reopened.snapshot(),"cancel").activation==cancel.activation,"bad messages preserve boundary work");
 const auto done = reopened.deliver("cancellation",{{"incomingOrder",order}});
 check(done.status==Status::completed && event(done,"activity.discard","review") &&
       event(done,"flow.take","abort"),"matched boundary message cancels the scoped activity");
}

void receive_boundary(const std::filesystem::path& fixtures) {
 const auto program = Program::load(fixtures/"boundary-receive.bpmn","v1");
 auto execution = Execution(program);
 const auto armed = execution.start({},1000);
 const auto inbox = pending(armed,"inbox");
 const auto deadline = pending(armed,"deadline");
 check(inbox.trigger=="shipmentResponse" && deadline.attached_to==inbox.activation && deadline.due==3000,
       "an ordinary receive task arms its boundary timer while awaiting a message");
 auto received = Execution::restore(program,execution.checkpoint());
 const auto normal = received.trigger(inbox.activation,"shipmentResponse",1200);
 check(normal.status==Status::completed && event(normal,"flow.take","receive") &&
       event(normal,"activity.discard","deadline"),"a normal receive withdraws its waiting boundary");
 rejects([&] { received.fire_timer(deadline.activation,3000,3000); });
 const auto expired = execution.fire_timer(deadline.activation,3000,3000);
 check(expired.status==Status::completed && event(expired,"flow.take","expire") &&
       event(expired,"activity.discard","inbox"),"a boundary timer withdraws its waiting receive task");
 rejects([&] { execution.trigger(inbox.activation,"shipmentResponse",3100); });
 try {
  Program::load(fixtures/"boundary-event-gateway-invalid.bpmn","invalid");
 } catch(const std::invalid_argument& failure) {
  check(std::string(failure.what()).find("event-based alternatives cannot have boundary events")!=std::string::npos,
        "event-based receive is rejected for its boundary attachment");
  return;
 }
 throw std::runtime_error("event-based receive with a boundary must be rejected");
}

void subprocesses(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto armed = execution.start({},100);
 const auto human = pending(armed,"human"), reply = pending(armed,"reply"), late = pending(armed,"late");
 const auto deadline = pending(armed,"deadline"), observe = pending(armed,"observe");
 const auto outer = human.scope, inner = reply.scope;
 check(armed.status==Status::waiting && armed.scopes.size()==2 && outer!=inner && late.scope==inner &&
       armed.scopes.at(outer).element=="review" && armed.scopes.at(outer).parent==0 &&
       armed.scopes.at(inner).element=="supplier" && armed.scopes.at(inner).parent==outer &&
       deadline.scope==0 && deadline.attached_to==outer && deadline.due==5100,
       "nested work and the outer boundary have distinct execution scopes");
 rejects([&] { execution.complete(inner); });
 const auto first = execution.complete(human.activation,{},200);
 check(first.tokens.empty() && first.scopes.at(outer).marking.tokens==std::map<std::string,std::size_t>{{"humanFinished",1}} &&
       !event(first,"flow.take","accepted"),"parent waits for the nested branch to join");
 const auto partial = execution.checkpoint();
 auto changed = partial;
 changed.scopes.at(inner).parent = 0;
 rejects([&] { Execution::restore(program,changed); });
 changed = partial;
 changed.scopes.at(outer).marking.tokens.emplace("accepted",1);
 rejects([&] { Execution::restore(program,changed); });
 changed = partial;
 changed.races.begin()->second.scope = outer;
 rejects([&] { Execution::restore(program,changed); });
 changed = partial;
 changed.scopes.erase(inner);
 rejects([&] { Execution::restore(program,changed); });

 auto reopened = Execution::restore(program,partial);
 const auto completed = reopened.trigger(reply.activation,"replySignal",300);
 check(completed.status==Status::completed && completed.scopes.empty() && completed.work.empty() &&
       event(completed,"activity.discard","late") && event(completed,"activity.discard","deadline") &&
       event(completed,"flow.take","supplierFinished") && event(completed,"flow.take","reviewFinished") &&
       std::count_if(completed.trace.begin(),completed.trace.end(),[](const auto& entry) {
        return entry.type=="flow.take" && entry.element=="accepted";
       })==1,"nested completion joins once and withdraws the parent's boundaries");
 rejects([&] { reopened.fire_timer(deadline.activation,5100,5100); });
 rejects([&] { reopened.fire_timer(late.activation,20100,20100); });

 auto recovered = Execution::restore(program,partial);
 const auto noticed = recovered.fire_timer(observe.activation,2100,2100);
 const auto observer = pending(noticed,"observer");
 check(observer.scope==0 && noticed.scopes.size()==2 && pending(noticed,"reply").activation==reply.activation,
       "a non-interrupting boundary starts independent work in the containing scope");
 auto after_notice = Execution::restore(program,recovered.checkpoint());
 const auto cancelled = after_notice.fire_timer(deadline.activation,5100,5100);
 check(cancelled.status==Status::waiting && cancelled.scopes.empty() && cancelled.work.size()==1 &&
       cancelled.work[0].activation==observer.activation && event(cancelled,"activity.discard","reply") &&
       event(cancelled,"activity.discard","supplierRace") && event(cancelled,"activity.discard","supplier") &&
       event(cancelled,"flow.take","expired") && !event(cancelled,"flow.take","accepted"),
       "an interrupting boundary removes nested tokens and waits while retaining its separate observer");
 rejects([&] { after_notice.trigger(reply.activation,"replySignal",5200); });
 rejects([&] { after_notice.fire_timer(late.activation,20100,20100); });
 check(after_notice.complete(observer.activation,{},5200).status==Status::completed,
       "the independent branch can finish normally after withdrawal");

 auto crossing = program.source();
 const std::string destination = "targetRef=\"reviewEnd\"";
 const auto target = crossing.find(destination);
 check(target != std::string::npos,"expected scoped fixture flow");
 crossing.replace(target,destination.size(),"targetRef=\"acceptedEnd\"");
 rejects([&] { Program::compile(crossing,"crossing"); });
}

void concurrent_subprocesses(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto armed = execution.start({},100);
 check(armed.scopes.size()==2 && armed.work.size()==8,"two live activations of the same embedded model");
 const auto first = armed.scopes.begin()->first, second = armed.scopes.rbegin()->first;
 const auto scoped = [&](std::uint64_t id, const std::string& element) {
  const auto found = std::find_if(armed.work.begin(),armed.work.end(),[&](const Work& task) {
   return task.element==element && (task.scope==id || task.attached_to==id);
  });
  check(found!=armed.work.end(),"scoped activation must be unique");
  return found->activation;
 };
 execution.complete(scoped(first,"left"),{},200);
 const auto split = execution.complete(scoped(second,"right"),{},300);
 check(split.scopes.at(first).marking.tokens==std::map<std::string,std::size_t>{{"leftDone",1}} &&
       split.scopes.at(second).marking.tokens==std::map<std::string,std::size_t>{{"rightDone",1}} &&
       !event(split,"flow.take","joined"),"sibling subprocess activations cannot join each other's tokens");
 auto restored = Execution::restore(program,execution.checkpoint());
 const auto interrupted = restored.fire_timer(scoped(first,"deadline"),5100,5100);
 check(interrupted.scopes.size()==1 && interrupted.scopes.count(second) &&
       interrupted.work.size()==3 && event(interrupted,"flow.take","expired"),
       "an interrupting boundary withdraws one exact subprocess activation");
 rejects([&] { restored.complete(scoped(first,"right")); });
 const auto joined = restored.complete(scoped(second,"left"),{},5200);
 check(joined.status==Status::waiting && event(joined,"flow.take","joined") &&
       !event(joined,"flow.take","accepted") && joined.scopes.at(second).marking.tokens.empty(),
       "the surviving activation completes its own join and waits for its separate end");
 const auto finished = restored.complete(scoped(second,"audit"),{},5300);
 check(finished.status==Status::completed && event(finished,"flow.take","accepted"),
       "the subprocess completes when its last branch reaches an end");
}

void call_activity(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto waiting = execution.start({},100);
 const auto reviewer = pending(waiting,"review");
 check(waiting.status==Status::waiting && waiting.scopes.size()==1 && reviewer.scope!=0 &&
       waiting.scopes.at(reviewer.scope).element=="invokeReview" &&
       waiting.scopes.at(reviewer.scope).parent==0 && event(waiting,"activity.start","invokeReview") &&
       !event(waiting,"flow.take","callFinished"),
       "a Call Activity executes its referenced local process in an isolated child scope");
 auto reopened = Execution::restore(program,execution.checkpoint());
 const auto completed = reopened.complete(reviewer.activation,{},200);
 check(completed.status==Status::completed && completed.scopes.empty() && completed.work.empty() &&
       event(completed,"activity.end","review") && event(completed,"activity.end","invokeReview") &&
       event(completed,"flow.take","reviewFinished") && event(completed,"flow.take","callFinished"),
       "the called process completes before the Call Activity returns its token to the caller");

 auto non_process = program.source();
 const std::string called = "calledElement=\"Process_Reviewer\"";
 const auto reference = non_process.find(called);
 check(reference!=std::string::npos,"expected Call Activity target");
 non_process.replace(reference,called.size(),"calledElement=\"reviewTask\"");
 const std::string global = "  </bpmn:process>\n  <bpmn:process id=\"Process_Reviewer\"";
 const auto process = non_process.find(global);
 check(process!=std::string::npos,"expected called process boundary");
 non_process.replace(process,global.size(),"  </bpmn:process>\n  <bpmn:globalUserTask id=\"reviewTask\" />\n  <bpmn:process id=\"Process_Reviewer\"");
 try {
  Program::compile(non_process,"global-task-call");
 } catch(const std::invalid_argument& failure) {
  check(std::string(failure.what()).find("Call Activity to a global task requires a separate execution profile")!=std::string::npos,
        "Call Activity to a global task remains explicitly outside this process-call profile");
  return;
 }
 throw std::runtime_error("Call Activity to a global task must be rejected by the process-call profile");
}

void call_activity_standard_loop(const std::filesystem::path& fixture) {
 const auto program=Program::load(fixture,"call-loop-v1");
 Execution execution(program);
 const auto first=execution.start({},100);
 const auto reviewer=pending(first,"review");
 check(first.status==Status::waiting && first.scopes.size()==1 &&
       first.scopes.at(reviewer.scope).element=="invokeReview" &&
       execution.checkpoint().work.at(reviewer.scope).loop_counter==1 &&
       event(first,"activity.start","invokeReview"),
       "post-test Call Activity loop starts the called process at loopCounter one");

 auto recovered=Execution::restore(program,execution.checkpoint());
 const auto second=recovered.complete(reviewer.activation,{},200);
 const auto second_review=pending(second,"review");
 check(second.status==Status::waiting && second_review.activation!=reviewer.activation &&
       second_review.scope!=reviewer.scope &&
       second.scopes.size()==1 && second.scopes.at(second_review.scope).element=="invokeReview" &&
       second.scopes.at(second_review.scope).parent==0 &&
       recovered.checkpoint().work.at(second_review.scope).loop_counter==2 &&
       event(second,"activity.end","invokeReview") && event(second,"activity.start","invokeReview") &&
       !event(second,"flow.take","callFinished"),
       "completed call iteration gets a fresh activation and child scope before the second call");
 const auto done=Execution::restore(program,recovered.checkpoint()).complete(second_review.activation,{},300);
 check(done.status==Status::completed && done.scopes.empty() && done.work.empty() &&
       event(done,"activity.end","invokeReview") && event(done,"flow.take","callFinished"),
       "the bounded loop exits after its condition is false and returns one caller token");

 auto capped_source=program.source();
 const auto cap=capped_source.find("loopMaximum=\"3\"");
 check(cap!=std::string::npos,"fixture has a loop maximum for boundary coverage");
 capped_source.replace(cap,std::string("loopMaximum=\"3\"").size(),"loopMaximum=\"1\"");
 const auto capped_program=Program::compile(capped_source,"call-loop-cap-one");
 Execution capped(capped_program);
 const auto capped_start=capped.start({},400);
 const auto capped_review=pending(capped_start,"review");
 const auto capped_done=Execution::restore(capped_program,capped.checkpoint()).complete(capped_review.activation,{},500);
 check(capped_done.status==Status::completed && event(capped_done,"flow.take","callFinished") &&
       !event(capped_done,"activity.start","invokeReview"),
       "loopMaximum one allows the first call and caps further iterations");

 auto skipped_source=program.source();
 const auto post_test=skipped_source.find("testBefore=\"false\"");
 check(post_test!=std::string::npos && skipped_source.find("$loopCounter &lt; 2")!=std::string::npos,
       "fixture has post-test settings to derive a pre-test boundary case");
 skipped_source.replace(post_test,std::string("testBefore=\"false\"").size(),"testBefore=\"true\"");
 const auto condition=skipped_source.find("$loopCounter &lt; 2");
 check(condition!=std::string::npos,"fixture retains the loop condition after switching test mode");
 skipped_source.replace(condition,std::string("$loopCounter &lt; 2").size(),"$loopCounter &lt; 1");
 const auto skipped_program=Program::compile(skipped_source,"call-loop-pretest-skip");
 Execution skipped(skipped_program);
 const auto skipped_step=skipped.start({},600);
 check(skipped_step.status==Status::completed && skipped_step.work.empty() &&
       skipped_step.scopes.empty() && event(skipped_step,"activity.loop.skip","invokeReview") &&
       event(skipped_step,"flow.take","callFinished"),
       "false pre-test condition skips the local Call Activity without creating a child scope");

 auto unsupported=program.source();
 const auto marker=unsupported.find("<bpmn:standardLoopCharacteristics");
 check(marker!=std::string::npos,"fixture declares standard-loop characteristics");
 unsupported.replace(marker,std::string("<bpmn:standardLoopCharacteristics").size(),
                     "<bpmn:multiInstanceLoopCharacteristics");
 const auto close=unsupported.find("</bpmn:standardLoopCharacteristics>");
 check(close!=std::string::npos,"fixture closes standard-loop characteristics");
 unsupported.replace(close,std::string("</bpmn:standardLoopCharacteristics>").size(),
                     "</bpmn:multiInstanceLoopCharacteristics>");
 rejects([&] { Program::compile(unsupported,"call-mi-unsupported"); });
}

void multiple_call_activities(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto started = execution.start({},100);
 const auto review = pending(started,"review");
 check(started.status==Status::waiting && started.scopes.size()==1 &&
       started.scopes.at(review.scope).element=="invokeReview" &&
       event(started,"activity.start","invokeReview") && !event(started,"flow.take","reviewReturns"),
       "the first distinct Call Activity waits in its own local process scope");

 auto recovered = Execution::restore(program,execution.checkpoint());
 const auto reviewed = recovered.complete(review.activation,{},200);
 const auto archive = pending(reviewed,"archive");
 check(reviewed.status==Status::waiting && reviewed.scopes.size()==1 &&
       reviewed.scopes.at(archive.scope).element=="invokeArchive" &&
       archive.scope!=review.scope && event(reviewed,"activity.end","invokeReview") &&
       event(reviewed,"flow.take","reviewReturns") && event(reviewed,"activity.start","invokeArchive"),
       "checkpoint restore returns the first call before starting a separately scoped second call");

 recovered = Execution::restore(program,recovered.checkpoint());
 const auto finished = recovered.complete(archive.activation,{},300);
 check(finished.status==Status::completed && finished.scopes.empty() && finished.work.empty() &&
       event(finished,"activity.end","invokeArchive") && event(finished,"flow.take","archiveReturns"),
       "the second distinct called process completes and returns the caller token");

 auto repeated = program.source();
 const std::string target="calledElement=\"Process_Archiver\"";
 const auto at=repeated.find(target);
 check(at!=std::string::npos,"expected second Call Activity target");
 repeated.replace(at,target.size(),"calledElement=\"Process_Reviewer\"");
 try {
  Program::compile(repeated,"repeated-call-target");
 } catch(const std::invalid_argument& failure) {
  check(std::string(failure.what()).find("repeated targets and recursion are unsupported")!=std::string::npos,
        "the bounded call profile still rejects repeated static call targets");
  return;
 }
 throw std::runtime_error("repeated static Call Activity targets must be rejected");
}

void replace_fixture_text(std::string& xml, const std::string& original, const std::string& changed) {
 xml.erase(std::remove(xml.begin(),xml.end(),'\r'),xml.end());
 const auto start = xml.find(original);
 if(start==std::string::npos) {
  const auto anchor=xml.find("recoverOrder");
  const auto context=anchor==std::string::npos?xml.substr(0,160):xml.substr(anchor>48?anchor-48:0,240);
  throw std::runtime_error("expected lexical data fixture element: "+original+"; actual: "+context);
 }
 xml.replace(start,original.size(),changed);
}

void scoped_data(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const Values input{{"orderAmount",125.5},{"decision",std::string("pending")}};
 auto invalid = input;
 invalid.emplace("draftCopy",90.0);
 rejects([&] { execution.start(invalid); });
 rejects([&] { execution.start(); });
 check(execution.snapshot().status==Status::ready,"invalid start leaves the case unstarted");

 const auto started = execution.start(input,100);
 const auto stage = pending(started,"stage"), deadline = pending(started,"deadline");
 check(stage.inputs==Values{{"amountInput",125.5}},"nested task captures its ancestor process input");
 const auto staged = execution.complete(stage.activation,{{"stagedOutput",84.0}},200);
 const auto inspect = pending(staged,"inspect");
 check(staged.data==input && staged.scopes.at(stage.scope).data==Values{{"draftScore",84.0}} &&
       staged.scopes.at(inspect.scope).data.empty() && inspect.inputs==Values{{"candidateInput",84.0}},
       "a nested reference maps an ancestor object's value without copying its ownership");
 auto resumed = Execution::restore(program,execution.checkpoint());
 rejects([&] { resumed.complete(inspect.activation,{{"unexpected",90.0}},300); });
 const auto checked = resumed.complete(inspect.activation,{{"checkedOutput",92.0}},300);
 const auto publish = pending(checked,"publish");
 check(publish.inputs==Values{{"scoreInput",92.0}} && checked.data==input &&
       checked.scopes.at(inspect.scope).data==Values{{"checkedScore",92.0}} &&
       event(checked,"flow.take","priorityFlow"),"a local object feeds the nested decision and task inputs");
 const auto checkpoint = resumed.checkpoint();
 auto corrupt = checkpoint;
 corrupt.data.emplace("checkedScore",92.0);
 rejects([&] { Execution::restore(program,corrupt); });
 corrupt = checkpoint;
 corrupt.scopes.at(stage.scope).data.emplace("draftCopy",84.0);
 rejects([&] { Execution::restore(program,corrupt); });
 corrupt = checkpoint;
 corrupt.scopes.at(inspect.scope).data.emplace("orderAmount",125.5);
 rejects([&] { Execution::restore(program,corrupt); });

 auto recovered = Execution::restore(program,checkpoint);
 const auto reported = recovered.complete(publish.activation,{{"decisionOutput",std::string("approved")}},400);
 const auto report = pending(reported,"report");
 check(reported.scopes.empty() && reported.data==Values{{"orderAmount",125.5},{"decision",std::string("approved")}} &&
       report.inputs==Values{{"decisionInput",std::string("approved")}},
       "normal completion disposes local values and delivers an explicit output to the ancestor object");
 check(recovered.complete(report.activation,{},500).status==Status::completed,"report completes the process");
 auto cancelled = Execution::restore(program,checkpoint);
 const auto interrupted = cancelled.fire_timer(deadline.activation,5100,5100);
 check(interrupted.status==Status::completed && interrupted.scopes.empty() && interrupted.data==input &&
       event(interrupted,"activity.discard","publish") && event(interrupted,"flow.take","cancelAssessment"),
       "interrupting the subprocess withdraws private values and the unfinished publisher");
 rejects([&] { cancelled.complete(publish.activation,{{"decisionOutput",std::string("approved")}}); });

 auto hidden = program.source();
 replace_fixture_text(hidden,"<sourceRef>decision</sourceRef>","<sourceRef>checkedScore</sourceRef>");
 rejects([&] { Program::compile(hidden,"hidden-task"); });
 hidden = program.source();
 replace_fixture_text(hidden,"id=\"draftCopy\" dataObjectRef=\"draftScore\"",
                      "id=\"draftCopy\" dataObjectRef=\"checkedScore\"");
 rejects([&] { Program::compile(hidden,"hidden-reference"); });

 auto concurrent = program.source();
 replace_fixture_text(concurrent,"<outgoing>startAssessment</outgoing>",
                      "<outgoing>startAssessment</outgoing><outgoing>startAnother</outgoing>");
 replace_fixture_text(concurrent,"<incoming>startAssessment</incoming>",
                      "<incoming>startAssessment</incoming><incoming>startAnother</incoming>");
 replace_fixture_text(concurrent,"</process>",
                      "<sequenceFlow id=\"startAnother\" sourceRef=\"begin\" targetRef=\"assessment\"/></process>");
 const auto double_program = Program::compile(concurrent,"parallel");
 auto parallel = Execution(double_program);
 const auto both = parallel.start(input,100);
 std::vector<Work> stages;
 for (const auto& task : both.work)
  if (task.element=="stage") stages.push_back(task);
 check(stages.size()==2 && stages[0].scope!=stages[1].scope,"simultaneous subprocess activations");
 parallel.complete(stages[0].activation,{{"stagedOutput",10.0}},200);
 const auto waiting = parallel.complete(stages[1].activation,{{"stagedOutput",20.0}},300);
 auto parallel_recovered = Execution::restore(double_program,parallel.checkpoint());
 const auto after_restore = parallel_recovered.snapshot();
 check(after_restore.scopes.at(stages[0].scope).data==Values{{"draftScore",10.0}} &&
       after_restore.scopes.at(stages[1].scope).data==Values{{"draftScore",20.0}},
       "same-model subprocess activations preserve distinct private values");
 for (const auto& task : after_restore.work) {
  if (task.element!="inspect") continue;
  const auto parent = after_restore.scopes.at(task.scope).parent;
  const auto& own_draft = waiting.scopes.at(parent).data.at("draftScore");
  check(task.inputs==Values{{"candidateInput",own_draft}},"each child captures its own ancestor's object");
 }
}

void typed_scalar_data(const std::filesystem::path& fixture) {
 const auto program=Program::load(fixture,"v1");
 const Values input{
  {"price",std::string("12345678901234567890.123400")},
  {"count",std::string("-922337203685477580812345")},
  {"createdAt",std::string("2026-12-11T08:30:45.123456789Z")},
  {"enabled",true},{"name",std::string("proposal")},{"rate",1.25}
 };
 for (const auto& [key,value] : std::vector<std::pair<std::string,Scalar>>{
      {"price",std::string("1.2.3")},{"count",std::string("1.5")},
      {"createdAt",std::string("2026-02-30T08:30:45Z")},
      {"enabled",std::string("true")},{"name",12.0},{"rate",std::string("1.25")}}) {
  auto invalid=input; invalid[key]=value;
  auto rejected=Execution(program);
  rejects([&] { rejected.start(invalid,100); });
  check(rejected.snapshot().status==Status::ready,"invalid typed start leaves its process unstarted");
 }
 auto execution=Execution(program);
 const auto started=execution.start(input,100);
 const auto& review=pending(started,"review");
 check(review.inputs==Values{
      {"amountInput",std::string("12345678901234567890.123400")},
      {"countInput",std::string("-922337203685477580812345")},
      {"dateInput",std::string("2026-12-11T08:30:45.123456789Z")},
      {"enabledInput",true},{"nameInput",std::string("proposal")},{"rateInput",1.25}},
      "typed BPMN scalar ports preserve exact strings and native numeric/Boolean values");
 auto checkpoint=execution.checkpoint();
 checkpoint.data["price"]=std::string("invalid-decimal");
 rejects([&] { Execution::restore(program,checkpoint); });
 checkpoint=execution.checkpoint();
 checkpoint.work.at(review.activation).inputs["amountInput"]=std::string("not-decimal");
 rejects([&] { Execution::restore(program,checkpoint); });
 checkpoint=execution.checkpoint();
 execution=Execution::restore(program,checkpoint);
 auto untyped_port_source=program.source();
 const std::string typed_amount_input="dataInput id=\"amountInput\" itemSubjectRef=\"ItemDef_decimal\"";
 auto input_at=untyped_port_source.find(typed_amount_input);
 check(input_at!=std::string::npos,"expected typed decimal input port");
 untyped_port_source.replace(input_at,typed_amount_input.size(),"dataInput id=\"amountInput\"");
 const auto untyped_port_program=Program::compile(untyped_port_source,"typed-source-untyped-port");
 auto untyped_port_execution=Execution(untyped_port_program);
 const auto untyped_port_started=untyped_port_execution.start(input,100);
 const auto& untyped_port_review=pending(untyped_port_started,"review");
 auto untyped_port_checkpoint=untyped_port_execution.checkpoint();
 untyped_port_checkpoint.work.at(untyped_port_review.activation).inputs["amountInput"]=std::string("not-decimal");
 rejects([&] { Execution::restore(untyped_port_program,untyped_port_checkpoint); });
 Values invalid_output{
  {"amountOutput",1.0},{"countOutput",std::string("2")},
  {"dateOutput",std::string("2030-01-01T00:00:00Z")},
  {"enabledOutput",false},{"nameOutput",std::string("approved")},{"rateOutput",2.0}
 };
 rejects([&] { execution.complete(review.activation,invalid_output,200); });
 check(execution.snapshot().work.front().activation==review.activation &&
       execution.snapshot().data==input,"invalid typed output leaves the activation and exact values unchanged");
 const Values output{
  {"amountOutput",std::string("9007199254740993.0000000001")},
  {"countOutput",std::string("92233720368547758081234567890")},
  {"dateOutput",std::string("2031-02-28T15:04:05.123456789+01:30")},
  {"enabledOutput",false},{"nameOutput",std::string("approved")},{"rateOutput",2.5}
 };
 const auto completed=execution.complete(review.activation,output,200);
 check(completed.status==Status::completed &&
       completed.data.at("price")==output.at("amountOutput") &&
       completed.data.at("count")==output.at("countOutput") &&
       completed.data.at("createdAt")==output.at("dateOutput") &&
       completed.data.at("enabled")==output.at("enabledOutput") &&
       completed.data.at("name")==output.at("nameOutput") &&
       completed.data.at("rate")==output.at("rateOutput"),
       "completed typed data preserves exact decimal, integer and dateTime lexical values");
 auto mismatch=program.source();
 const std::string typed_port="dataInput id=\"amountInput\" itemSubjectRef=\"ItemDef_decimal\"";
 auto at=mismatch.find(typed_port);
 check(at!=std::string::npos,"expected typed decimal input port");
 mismatch.replace(at,typed_port.size(),"dataInput id=\"amountInput\" itemSubjectRef=\"ItemDef_integer\"");
 rejects([&] { Program::compile(mismatch,"port-mismatch"); });
 auto unsupported=program.source();
 const std::string double_type="id=\"ItemDef_double\" structureRef=\"xsd:double\"";
 at=unsupported.find(double_type);
 check(at!=std::string::npos,"expected supported double ItemDefinition");
 unsupported.replace(at,double_type.size(),"id=\"ItemDef_double\" structureRef=\"xsd:anyURI\"");
 rejects([&] { Program::compile(unsupported,"unsupported-type"); });
 auto collection=program.source();
 const std::string scalar_object="<dataObject id=\"price\" itemSubjectRef=\"ItemDef_decimal\"/>";
 at=collection.find(scalar_object);
 check(at!=std::string::npos,"expected scalar decimal data object");
 collection.replace(at,scalar_object.size(),
                   "<dataObject id=\"price\" itemSubjectRef=\"ItemDef_decimal\" isCollection=\"true\"/>");
 rejects([&] { Program::compile(collection,"collection"); });
 auto typed_alias=program.source();
 const std::string typed_target="<dataObject id=\"name\" itemSubjectRef=\"ItemDef_string\"/>";
 at=typed_alias.find(typed_target);
 check(at!=std::string::npos,"expected typed string data object");
 typed_alias.replace(at,typed_target.size(),"<dataObject id=\"name\"/>");
 const std::string untyped_target="<dataObject id=\"name\"/>";
 at=typed_alias.find(untyped_target);
 check(at!=std::string::npos,"expected newly untyped data object");
 at+=untyped_target.size();
 typed_alias.insert(at,"<dataObjectReference id=\"nameAlias\" dataObjectRef=\"name\" itemSubjectRef=\"ItemDef_string\"/>");
 rejects([&] { Program::compile(typed_alias,"typed-alias-of-untyped-target"); });
}

void terminate_process(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 const Values input{{"reason",std::string("withdrawn")}};
 Execution instance(program), other(program);
 const auto started = instance.start(input,100);
 const auto independent = other.start({},100);
 const auto stage = pending(started,"stage"), abort = pending(started,"abort");
 const auto deadline = pending(started,"deadline"), release = pending(started,"release");
 const auto marked = instance.complete(stage.activation,{},200);
 check(marked.tokens==std::map<std::string,std::size_t>{{"staged",1}} &&
       marked.scopes.count(release.scope)==1 && instance.checkpoint().races.size()==1,
       "root has a parked join and a live nested race before termination");
 auto invalid = instance.checkpoint();
 invalid.terminated = true;
 rejects([&] { Execution::restore(program,invalid); });
 instance = Execution::restore(program,instance.checkpoint());
 const auto ended = instance.complete(abort.activation,{},300);
 check(ended.status==Status::terminated && ended.tokens.empty() && ended.work.empty() &&
       ended.scopes.empty() && ended.complex_waiting_for_reset.empty() && ended.data==input,
       "root termination clears execution state and retains root variables");
 check(event(ended,"scope.terminate","abortEnd") && event(ended,"activity.discard","review") &&
       event(ended,"activity.discard","race") && event(ended,"activity.discard","deadline") &&
       event(ended,"activity.discard","release") && !event(ended,"flow.take","joined"),
       "root termination withdraws the descendants without joining or taking their routes");
 const auto saved = instance.checkpoint();
 check(saved.terminated && saved.races.empty(),"terminal checkpoint has no race");
 auto restored = Execution::restore(program,saved);
 check(restored.snapshot().status==Status::terminated,"root termination is restored explicitly");
 rejects([&] { restored.fire_timer(deadline.activation,5100,5100); });
 rejects([&] { restored.trigger(release.activation,"releaseSignal",400); });
 check(pending(other.snapshot(),"release").activation==pending(independent,"release").activation &&
       event(other.trigger(release.activation,"releaseSignal",400),"flow.take","reviewed"),
       "root termination leaves other instances of the same model active");
}

void error_end(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 Execution instance(program);
 const Values input{{"reason",std::string("denied")}};
 const auto started = instance.start(input,100);
 const auto approve = pending(started,"approve"), observe = pending(started,"observe");
 check(started.status==Status::waiting && approve.activation!=observe.activation,
       "root Error End fixture begins with two independently active branches");
 const auto failed = instance.complete(approve.activation,{},200);
 check(failed.status==Status::failed && failed.error_code=="OrderRejected" &&
       failed.tokens.empty() && failed.work.empty() && failed.scopes.empty() && failed.data==input,
       "unhandled root Error End fails the process, clears active work, and retains root data");
 check(event(failed,"activity.throw","reject") && event(failed,"process.error","OrderRejected") &&
       event(failed,"activity.discard","observe") && !event(failed,"flow.take","joined"),
       "root Error End exposes its error and withdraws active sibling work and the parked join");
 const auto failed_projection = checkpoint_json::projection(failed);
 check(failed_projection.at("errorCode")=="OrderRejected",
       "failed token projection exposes the Error End code for workflow state queries");
 const auto checkpoint = instance.checkpoint();
 check(checkpoint.failed && checkpoint.error_code=="OrderRejected",
       "failed terminal checkpoint stores the error code");
 const auto encoded = checkpoint_json::encode(checkpoint);
 check(encoded.at("format")==4 && encoded.at("failed")==true && encoded.at("errorCode")=="OrderRejected",
       "format-4 adds failed-state fields without changing earlier checkpoint layouts");
 const auto durable = checkpoint_json::decode(encoded);
 auto restored = Execution::restore(program,durable);
 check(restored.snapshot().status==Status::failed &&
       restored.snapshot().error_code=="OrderRejected",
       "encoded checkpoint restores failed terminal status and error code");
 auto wrong = durable;
 wrong.error_code="OtherError";
 rejects([&] { Execution::restore(program,wrong); });
 auto old_format_failure = durable;
 old_format_failure.format = 3;
 rejects([&] { Execution::restore(program,old_format_failure); });
 auto unmarked = durable;
 unmarked.failed=false;
 rejects([&] { Execution::restore(program,unmarked); });
 auto malformed = program.source();
 replace_fixture_text(malformed,"errorRef=\"OrderError\"","errorRef=\"MissingError\"");
 rejects([&] { Program::compile(malformed,"missing-error-ref"); });
 auto payload = program.source();
 replace_fixture_text(payload,"<errorEventDefinition errorRef=\"OrderError\"/>",
  "<errorEventDefinition errorRef=\"OrderError\"><dataOutput id=\"payload\"/></errorEventDefinition>");
 rejects([&] { Program::compile(payload,"error-payload-unsupported"); });
}


void error_boundary(const std::filesystem::path& fixture, const std::filesystem::path& call_fixture) {
 const auto program=Program::load(fixture,"v1");
 Execution instance(program);
 const auto started=instance.start({},1000);
 const auto risky=pending(started,"risky");
 const auto boundary=pending(started,"recoverOrder");
 check(started.status==Status::waiting && boundary.attached_to!=risky.scope &&
       boundary.trigger=="OrderRejected",
       "nested subprocess scopes and their ancestor interrupting Error Boundary are checkpointed together");
 auto direct=Execution::restore(program,instance.checkpoint());
 rejects([&] { direct.trigger(boundary.activation,"OrderRejected",1050); });
 check(pending(direct.snapshot(),"risky").activation==risky.activation &&
       pending(direct.snapshot(),"recoverOrder").activation==boundary.activation,
       "directly triggering an Error Boundary is rejected without changing its owner");
 auto resumed=Execution::restore(program,instance.checkpoint());
 const auto caught=resumed.complete(risky.activation,{},1100);
 const auto handler=pending(caught,"handler");
 check(caught.status==Status::waiting,"caught nested Error leaves the handler waiting");
 check(caught.error_code.empty(),"caught nested Error does not fail the process");
 check(caught.scopes.empty() && caught.work.size()==1,"caught nested Error withdraws child scopes and boundary work");
 check(handler.element=="handler","caught nested Error activates the configured handler");
 check(event(caught,"activity.throw","reject"),"nested Error End is traced as a throw");
 check(event(caught,"process.error","OrderRejected"),"nested Error carries its declared code");
 check(event(caught,"activity.catch","recoverOrder"),"matching Error Boundary catches the nested Error End");
 check(event(caught,"activity.discard","reviewSub"),"Error Boundary interrupts the owning Subprocess");
 check(!event(caught,"flow.take","reviewAccepted"),"Error Boundary does not take the normal Subprocess flow");
 const auto completed=Execution::restore(program,resumed.checkpoint()).complete(handler.activation,{},1200);
 check(completed.status==Status::completed && completed.work.empty() && completed.scopes.empty() &&
       completed.error_code.empty() && event(completed,"activity.end","handler") &&
       event(completed,"flow.take","recoveryDone"),
       "recovered Error Boundary path completes normally after checkpoint restore");
 auto unmatched_source=program.source();
 replace_fixture_text(unmatched_source,
  "    <bpmn:boundaryEvent id=\"recoverOrder\" attachedToRef=\"reviewSub\">\n      <bpmn:errorEventDefinition errorRef=\"OrderError\" />\n    </bpmn:boundaryEvent>\n","");
 replace_fixture_text(unmatched_source,
  "    <bpmn:sequenceFlow id=\"recoverFlow\" sourceRef=\"recoverOrder\" targetRef=\"handler\" />\n","");
 replace_fixture_text(unmatched_source,
  "    <bpmn:userTask id=\"handler\" name=\"Review rejected order\" />\n","");
 replace_fixture_text(unmatched_source,
  "    <bpmn:sequenceFlow id=\"recoveryDone\" sourceRef=\"handler\" targetRef=\"handled\" />\n","");
 replace_fixture_text(unmatched_source,"    <bpmn:endEvent id=\"handled\" />\n","");
 const auto unmatched_program=Program::compile(unmatched_source,"unmatched-nested-error");
 Execution unmatched(unmatched_program);
 const auto unmatched_start=unmatched.start({},1300);
 const auto unmatched_risk=pending(unmatched_start,"risky");
 const auto failed=unmatched.complete(unmatched_risk.activation,{},1400);
 check(failed.status==Status::failed && failed.error_code=="OrderRejected" &&
       failed.work.empty() && failed.scopes.empty(),
       "unmatched nested Error bubbles to the process and fails terminally");
 const auto failed_restore=Execution::restore(unmatched_program,unmatched.checkpoint());
 check(failed_restore.snapshot().status==Status::failed &&
       failed_restore.snapshot().error_code=="OrderRejected",
       "failed nested Error checkpoint restores against its non-root Error End");
 const auto call_program=Program::load(call_fixture,"call-error-v1");
 Execution call_instance(call_program);
 const auto call_started=call_instance.start({},1500);
 const auto call_risky=pending(call_started,"risky");
 const auto call_boundary=pending(call_started,"recoverCall");
 check(call_started.status==Status::waiting && call_boundary.attached_to==call_risky.scope &&
       call_boundary.trigger=="OrderRejected",
       "local Call Activity checkpoint arms its matching interrupting Error Boundary");
 auto call_resumed=Execution::restore(call_program,call_instance.checkpoint());
 const auto call_caught=call_resumed.complete(call_risky.activation,{},1600);
 const auto call_handler=pending(call_caught,"handler");
 check(call_caught.status==Status::waiting && call_caught.scopes.empty() &&
       event(call_caught,"activity.catch","recoverCall") &&
       event(call_caught,"activity.discard","invokeReview") &&
       call_handler.element=="handler",
       "Call Activity Error End is caught and interrupts the called process");
 const auto call_done=Execution::restore(call_program,call_resumed.checkpoint())
  .complete(call_handler.activation,{},1700);
 check(call_done.status==Status::completed && event(call_done,"flow.take","recoveryDone"),
       "Call Activity Error Boundary handler completes after checkpoint recovery");
 auto non_interrupting=program.source();
 replace_fixture_text(non_interrupting,
  "<bpmn:boundaryEvent id=\"recoverOrder\" attachedToRef=\"reviewSub\">",
  "<bpmn:boundaryEvent id=\"recoverOrder\" attachedToRef=\"reviewSub\" cancelActivity=\"false\">");
 rejects([&] { Program::compile(non_interrupting,"noninterrupting-error-boundary"); });
}

void error_boundary_message_collision(const std::filesystem::path& fixture) {
 const auto program=Program::load(fixture,"error-message-collision-v1");
 const std::string order="R-987";
 Execution instance(program);
 const auto started=instance.start({{"order",order},{"attempt",1.0}},1800);
 const auto risky=pending(started,"risky");
 const auto boundary=pending(started,"errorHandler");
 const auto message=pending(started,"received");
 check(boundary.trigger=="acknowledgement" && message.trigger==boundary.trigger,
       "fixture deliberately collides an Error code with a Message ID");
 auto resumed=Execution::restore(program,instance.checkpoint());
 const auto caught=resumed.complete(risky.activation,{},1900);
 check(event(caught,"activity.catch","errorHandler") &&
       pending(caught,"received").activation==message.activation,
       "Error End catches only its Error Boundary while the correlated Message wait remains armed");
 const auto delivered=resumed.deliver("acknowledgement",
  {{"incomingOrder",order},{"incomingAttempt",1.0}},2000);
 check(delivered.status==Status::completed && event(delivered,"activity.catch","received") &&
       event(delivered,"flow.take","fulfilled"),
       "a Message with the same identifier as the Error code is delivered only to the Message catch");
}

void terminate_subprocess(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 Execution instance(program);
 const auto started = instance.start({},100);
 const auto stage = pending(started,"stage"), observe = pending(started,"observe");
 const auto abort = pending(started,"abortReview"), approve = pending(started,"approve");
 instance.complete(stage.activation,{},200);
 const auto marked = instance.complete(pending(started,"prepare").activation,{},300);
 check(marked.tokens==std::map<std::string,std::size_t>{{"staged",1}} &&
       marked.scopes.at(abort.scope).marking.tokens==std::map<std::string,std::size_t>{{"prepared",1}},
       "both containing and embedded scopes have a parked join");
 instance = Execution::restore(program,instance.checkpoint());
 const auto after = instance.complete(abort.activation,{},400);
 check(after.status==Status::waiting && after.scopes.empty() && after.work.size()==2 &&
       pending(after,"observe").activation==observe.activation &&
       pending(after,"report").scope==0 && !instance.checkpoint().terminated,
       "embedded termination preserves the parent's sibling work and join contribution");
 check(event(after,"activity.discard","approve") && event(after,"scope.terminate","abortEnd") &&
       event(after,"flow.take","reviewed") && event(after,"flow.take","joined") &&
       !event(after,"flow.take","reviewJoined"),"only the parent join runs after local termination");
 rejects([&] { instance.complete(approve.activation,{},500); });
 const auto report = pending(after,"report");
 check(instance.complete(report.activation,{},500).status==Status::waiting &&
       instance.complete(observe.activation,{},600).status==Status::completed,
       "the remaining parent work completes the case normally");
}

void choreography_reply_retry(const std::filesystem::path& fixture) {
 const auto program = Program::load(fixture,"v1");
 auto execution = Execution(program);
 const auto prepare = execution.start({},100).work.at(0).activation;
 execution.trigger(prepare,"invite",110);
 const auto first = execution.trigger(prepare,"ready",120);
 check(first.work.size()==2 && first.work[0].element=="quote" && first.work[0].trigger=="requestQuote",
       "choreography selects the initiating flow by direction even when the reply is listed first");
 const auto initial = first.work[0].activation;
 rejects([&] { execution.trigger(initial,"returnQuote",125); });
 const auto first_sent = execution.trigger(initial,"requestQuote",130);
 check(first_sent.work[0].activation==initial && first_sent.work[0].trigger=="returnQuote" &&
       event(first_sent,"choreography.request","requestQuote"),"request and reply share one task activation");
 execution = Execution::restore(program,execution.checkpoint());
 const auto retried = execution.fire_timer(first.work[1].activation,1120,1120);
 const auto current = retried.work.at(0).activation;
 check(retried.work.size()==2 && current>initial && retried.work[0].trigger=="requestQuote" &&
       event(retried,"flow.take","retryQuote"),"interrupting timeout creates a distinct retry activation");
 execution.trigger(current,"requestQuote",1130);
 execution = Execution::restore(program,execution.checkpoint());
 rejects([&] { execution.trigger(initial,"returnQuote",1140); });
 rejects([&] { execution.trigger(current,"requestQuote",1140); });
 check(execution.snapshot().work.at(0).activation==current &&
       execution.snapshot().work.at(0).trigger=="returnQuote","rejected deliveries do not advance the retry");
 const auto completed = execution.trigger(current,"returnQuote",1150);
 check(completed.status==Status::completed && completed.work.empty() &&
       event(completed,"choreography.reply","returnQuote") && event(completed,"flow.take","acceptQuote"),
       "the current reply completes its task and withdraws its timeout");
 rejects([&] { execution.trigger(current,"returnQuote",1151); });
 check(execution.snapshot().status==Status::completed,"a duplicate reply cannot reopen or advance the case");
}
}

int main(int argc, char** argv) {
 if (argc != 2) return 2;
 try {
  const auto fixtures = std::filesystem::u8path(argv[1]);
  routing(fixtures/"routing.bpmn");
  compensation_lifo(fixtures/"compensation-lifo.bpmn");
  compensation_inclusive_join(fixtures/"compensation-inclusive.bpmn");
  standard_loop(fixtures/"standard-loop.bpmn");
  standard_loop_subprocess(fixtures/"standard-loop-subprocess.bpmn");
  sequential_multi_instance(fixtures/"multi-instance-sequential.bpmn");
  sequential_subprocess_multi_instance(fixtures/"multi-instance-sequential-subprocess.bpmn");
  parallel(fixtures/"parallel.bpmn");
  inclusive(fixtures/"inclusive.bpmn");
  event_based(fixtures/"event-based.bpmn");
  event_gateway_start_sources(fixtures/"event-based.bpmn");
  signal_throw_broadcast(fixtures/"signal-throw.bpmn");
  escalation_boundary_noninterrupt(fixtures/"escalation-boundary-noninterrupt.bpmn");
  escalation_boundary_interrupt(fixtures/"escalation-boundary-interrupt.bpmn");
  escalation_unhandled(fixtures/"escalation-unhandled.bpmn");
  escalation_ambiguous_handler_refusal(fixtures/"escalation-ambiguous-handlers.bpmn");
  escalation_profile_refusals(fixtures);
  complex(fixtures/"complex.bpmn");
  complex_default_condition(fixtures/"complex.bpmn");
  complex_repeat(fixtures/"complex-repeat.bpmn");
  checkpoints(fixtures);
  timer(fixtures/"timer.bpmn");
  correlation(fixtures/"correlation.bpmn");
  boundary(fixtures/"boundary.bpmn");
  parallel_boundaries(fixtures/"boundary-parallel.bpmn");
  correlated_boundary(fixtures/"boundary-correlation.bpmn");
  receive_boundary(fixtures);
  subprocesses(fixtures/"subprocess.bpmn");
  concurrent_subprocesses(fixtures/"subprocess-concurrent.bpmn");
  call_activity(fixtures/"call-activity.bpmn");
  call_activity_standard_loop(fixtures/"call-activity-standard-loop.bpmn");
  multiple_call_activities(fixtures/"call-activity-multiple.bpmn");
  scoped_data(fixtures/"subprocess-data.bpmn");
  typed_scalar_data(fixtures/"typed-scalar-data.bpmn");
  terminate_process(fixtures/"terminate-process.bpmn");
  error_end(fixtures/"error-end-root.bpmn");
  error_boundary(fixtures/"error-boundary-subprocess.bpmn",fixtures/"error-boundary-call.bpmn");
  error_boundary_message_collision(fixtures/"error-boundary-message-collision.bpmn");
  terminate_subprocess(fixtures/"terminate-subprocess.bpmn");
  choreography_reply_retry(fixtures/"choreography-reply-retry.bpmn");
 } catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
 }
}
