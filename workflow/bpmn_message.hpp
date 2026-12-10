#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace raftdb::workflow::bpmn {

inline std::string_view expected_message(std::string_view request, std::string_view reply, bool awaiting_reply) {
 return awaiting_reply ? reply : request;
}

struct PendingTrigger {
 std::string_view element, reference;
};

template<class Work, class Reference>
auto pending_trigger(const Work& work, std::uint64_t activation, std::string_view reference, Reference expected) {
 const auto pending = work.find(activation);
 if (pending == work.end()) throw std::invalid_argument("unknown or withdrawn BPMN activation");
 const auto match = expected(pending->second);
 if (match.reference.empty() || match.reference != reference)
  throw std::invalid_argument("unexpected trigger for " + std::string(match.element));
 return pending;
}

}
