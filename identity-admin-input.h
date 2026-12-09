#pragma once

#include "identity-lifecycle.h"
#include <charconv>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace raft_identity {

inline unsigned admin_slot(const nlohmann::json& value) {
    if (!value.is_number_integer() || value < 0 || value >= slots) {
        throw std::runtime_error("Invalid identity slot");
    }
    return value.get<unsigned>();
}

inline std::uint64_t admin_epoch(const nlohmann::json& value) {
    const auto& text = value.get_ref<const std::string&>();
    if (text.empty() || text.size() > 20 || (text.size() > 1 && text.front() == '0')) {
        throw std::runtime_error("Invalid identity epoch");
    }
    std::uint64_t result = 0;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        throw std::runtime_error("Invalid identity epoch");
    }
    return result;
}

inline Action admin_proof_action(const nlohmann::json& value) {
    if (value == "enroll") return Action::enroll;
    if (value == "stage") return Action::stage;
    throw std::runtime_error("Invalid identity proof action");
}

}
