#include "bpmn_message.hpp"
#include <iostream>
#include <map>

namespace {
using namespace raftdb::workflow::bpmn;

struct Wait {
 bool awaiting_reply;
};

struct Case {
 std::map<std::uint64_t,Wait> pending;

 void deliver(std::uint64_t activation, std::string_view reference) {
  const auto found = pending_trigger(pending,activation,reference,[](const Wait& active) {
   return PendingTrigger{"quote",expected_message("requestQuote","returnQuote",active.awaiting_reply)};
  });
  if (found->second.awaiting_reply) pending.erase(found);
  else pending.at(activation).awaiting_reply = true;
 }
};

bool rejects(Case& exchange, std::uint64_t activation) {
 try { exchange.deliver(activation,"returnQuote"); }
 catch (const std::invalid_argument&) { return true; }
 return false;
}
}

int main() {
 Case example{{{2,{false}}}};
 example.deliver(2,"requestQuote");
 example.pending.erase(2);
 example.pending.emplace(4,Wait{false});
 example.deliver(4,"requestQuote");
 Case resumed{example.pending};
 if (!rejects(resumed,2) || !resumed.pending.at(4).awaiting_reply) return 1;
 resumed.deliver(4,"returnQuote");
 if (!resumed.pending.empty() || !rejects(resumed,4)) return 1;
 std::cout << "Choreography reply matching preserves the current iteration\n";
}
