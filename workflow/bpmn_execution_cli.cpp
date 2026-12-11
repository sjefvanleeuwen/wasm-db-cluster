#include "bpmn_execution.hpp"
#include "publication_bundle.hpp"
#include <charconv>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <sstream>

namespace {
using namespace raftdb::workflow::bpmn;

std::string json(const std::string& value) {
 constexpr char hex[] = "0123456789abcdef";
 std::string encoded = "\"";
 for (unsigned char ch : value) {
  if (ch == '"' || ch == '\\') encoded += '\\';
  if (ch < 32) {
   encoded += "\\u00";
   encoded += hex[ch >> 4];
   encoded += hex[ch & 15];
  } else encoded += static_cast<char>(ch);
 }
 return encoded + "\"";
}

void values(const Values& input) {
 bool first = true;
 std::cout << '{';
 for (const auto& [key,value] : input) {
  if (!first) std::cout << ',';
  first = false;
  std::cout << json(key) << ':';
  if (const auto* flag = std::get_if<bool>(&value)) std::cout << (*flag ? "true" : "false");
  else if (const auto* number = std::get_if<double>(&value)) std::cout << *number;
  else std::cout << json(std::get<std::string>(value));
 }
 std::cout << '}';
}

const char* status_name(Status status) {
 switch (status) {
 case Status::ready: return "ready";
 case Status::waiting: return "waiting";
 case Status::blocked: return "blocked";
 case Status::completed: return "completed";
 case Status::terminated: return "terminated";
 case Status::failed: return "failed";
 }
 throw std::logic_error("unrecognized execution status");
}

void tokens(const std::map<std::string,std::size_t>& marking) {
 std::cout << '{';
 bool first = true;
 for (const auto& [flow,count] : marking) {
  if (!first) std::cout << ',';
  first = false;
  std::cout << json(flow) << ':' << count;
 }
 std::cout << '}';
}

void resetting(const std::map<std::string,std::vector<std::string>>& marking) {
 std::cout << '{';
 bool first = true;
 for (const auto& [id,flows] : marking) {
  if (!first) std::cout << ',';
  first = false;
  std::cout << json(id) << ":[";
  bool first_flow = true;
  for (const auto& flow : flows) {
   if (!first_flow) std::cout << ',';
   first_flow = false;
   std::cout << json(flow);
  }
  std::cout << ']';
 }
 std::cout << '}';
}

void print(const Execution& engine, const ExecutionStep& step) {
 std::cout << "{\"process\":" << json(engine.process()) << ",\"version\":" << json(engine.version())
           << ",\"state\":" << json(status_name(step.status));
 if (!step.error_code.empty()) std::cout << ",\"errorCode\":" << json(step.error_code);
 std::cout << ",\"data\":";
 values(step.data);
 std::cout << ",\"tokens\":";
 tokens(step.tokens);
 std::cout << ",\"work\":[";
 bool first = true;
 for (const auto& task : step.work) {
  if (!first) std::cout << ',';
  first = false;
  std::cout << "{\"activation\":" << task.activation << ",\"element\":" << json(task.element)
            << ",\"inputs\":";
  values(task.inputs);
  if (!task.trigger.empty()) std::cout << ",\"trigger\":" << json(task.trigger);
  if (task.due) std::cout << ",\"due\":" << *task.due;
  if (task.correlated) std::cout << ",\"correlated\":true";
  if (task.attached_to) std::cout << ",\"attachedTo\":" << task.attached_to;
  if (task.scope) std::cout << ",\"scope\":" << task.scope;
  std::cout << '}';
 }
 std::cout << "],\"complexWaitingForReset\":";
 resetting(step.complex_waiting_for_reset);
 if (!step.scopes.empty()) {
  std::cout << ",\"scopes\":[";
  first = true;
  for (const auto& [id,scope] : step.scopes) {
   if (!first) std::cout << ',';
   first = false;
   std::cout << "{\"id\":" << id << ",\"node\":" << json(scope.element) << ",\"parent\":" << scope.parent
             << ",\"tokens\":";
   tokens(scope.marking.tokens);
   std::cout << ",\"resetting\":";
   resetting(scope.marking.resetting);
   if (!scope.data.empty()) {
    std::cout << ",\"data\":";
    values(scope.data);
   }
   std::cout << '}';
  }
  std::cout << ']';
 }
 std::cout << ",\"trace\":[";
 first = true;
 for (const auto& event : step.trace) {
  if (!first) std::cout << ',';
  first = false;
  std::cout << "{\"type\":" << json(event.type) << ",\"element\":" << json(event.element)
            << ",\"activation\":" << event.activation << '}';
 }
 std::cout << "]}" << std::endl;
}

Scalar scalar(const std::string& value) {
 if (value == "true") return true;
 if (value == "false") return false;
 if (value.compare(0,2,"s:") == 0) return value.substr(2);
 std::istringstream input(value);
 input.imbue(std::locale::classic());
 double number;
 if ((input >> number) && input.eof() && std::isfinite(number)) return number;
 throw std::invalid_argument("use true, false, a number, or s:TEXT");
}

void add(Values& values, const std::string& binding) {
 const auto split = binding.find('=');
 if (split == std::string::npos) throw std::invalid_argument("expected NAME=VALUE");
 auto name = binding.substr(0,split);
 auto value = scalar(binding.substr(split+1));
 if (!values.emplace(std::move(name),std::move(value)).second)
  throw std::invalid_argument("duplicate BPMN variable");
}

Values bindings(std::istream& command) {
 Values result;
 std::string argument;
 while (command >> std::ws && !command.eof()) {
  if (!(command >> std::quoted(argument))) throw std::invalid_argument("invalid scalar argument");
  add(result,argument);
 }
 return result;
}

std::uint64_t activation(const std::string& value) {
 std::uint64_t id;
 const auto* end = value.data()+value.size();
 const auto result = std::from_chars(value.data(),end,id);
 if (result.ec != std::errc{} || result.ptr != end)
  throw std::invalid_argument("expected an activation number");
 return id;
}
Instant instant(const std::string& value) {
 Instant time;
 const auto* end = value.data()+value.size();
 const auto result = std::from_chars(value.data(),end,time);
 if (result.ec != std::errc{} || result.ptr != end)
  throw std::invalid_argument("expected an integer time in milliseconds");
 return time;
}
}

int main(int argc, char** argv) {
 if (argc < 3) {
  std::cerr << "usage: workflow_bpmn_execute BPMN_FILE VERSION [NAME=VALUE ...]\n"
            << "       workflow_bpmn_execute --package BPMN_FILE VERSION\n";
  return 2;
 }
 try {
  if (std::string(argv[1]) == "--package") {
   if (argc != 4) throw std::invalid_argument("expected --package BPMN_FILE VERSION");
   namespace publication = raftdb::workflow::publication;
   const auto file = std::filesystem::u8path(argv[2]);
   const auto program = Program::load(file,argv[3]);
   const auto entry = file.filename().generic_u8string();
   if (!publication::path(entry)) throw std::invalid_argument("invalid workflow entry name");
   const auto source = json(publication::base64(program.source()));
   const auto package = "{\"format\":" + json(publication::token_format) + ",\"source\":{\"entry\":" +
    json(entry) + ",\"files\":{" + json(entry) + ":" + source + "}}}";
   if (package.size() > publication::max_bytes) throw std::invalid_argument("BPMN package exceeds publication limit");
   std::cout << package << '\n';
   return 0;
  }
  auto engine = Execution::load(std::filesystem::u8path(argv[1]),argv[2]);
  std::cout.imbue(std::locale::classic());
  std::cout << std::setprecision(std::numeric_limits<double>::max_digits10);
  Values inputs;
  for (int i = 3; i < argc; ++i) add(inputs,argv[i]);
  print(engine,engine.start(inputs));
  std::string line;
  while (std::getline(std::cin,line)) {
   try {
    std::istringstream command(line);
    std::string verb, argument;
    if (!(command >> verb)) continue;
    if (!(command >> argument)) throw std::invalid_argument("expected a BPMN command argument");
    if (verb == "deliver") {
     print(engine,engine.deliver(argument,bindings(command)));
     continue;
    }
    const auto id = activation(argument);
    if (verb == "trigger") {
     std::string extra;
     if (!(command >> argument) || command >> extra)
      throw std::invalid_argument("expected trigger ACTIVATION REF");
     print(engine,engine.trigger(id,argument));
     continue;
    }
    if (verb == "fire") {
     std::string extra;
     if (!(command >> argument) || command >> extra)
      throw std::invalid_argument("expected fire ACTIVATION TIME");
     const auto effective = instant(argument);
     print(engine,engine.fire_timer(id,effective,effective));
     continue;
    }
    if (verb != "complete") throw std::invalid_argument("expected complete, trigger, fire or deliver");
    print(engine,engine.complete(id,bindings(command)));
   } catch (const std::exception& failure) {
    std::cout << "{\"error\":" << json(failure.what()) << "}" << std::endl;
   }
  }
 } catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
 }
}
