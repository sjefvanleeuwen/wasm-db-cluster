#pragma once
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace raftdb::workflow {
struct Step {
    bool terminal = false;
    std::map<std::string, std::string> transitions;
};
struct Definition {
    std::string id, version, initial;
    std::map<std::string, Step> steps;
    void validate() const {
        if (id.empty() || version.empty() || !steps.count(initial))
            throw std::invalid_argument("invalid workflow identity or initial step");
        for (const auto& [name, step] : steps) {
            if (name.empty() || step.terminal != step.transitions.empty())
                throw std::invalid_argument("invalid step");
            for (const auto& [event, target] : step.transitions)
                if (event.empty() || !steps.count(target))
                    throw std::invalid_argument("invalid transition");
        }
    }
};
struct Event {
    std::string instance, command, name;
    std::uint64_t expected_revision = 0;
};
struct Record {
    std::string instance, definition, version, command, event, from, to;
    std::uint64_t revision = 0;
    bool terminal = false;
};
enum class Status { applied, duplicate, conflict, invalid, missing, finished };
struct Result {
    Status status;
    std::optional<Record> record;
};
// Implementations MUST atomically enforce per-instance revision and command uniqueness.
// load() returns a consistent snapshot; commit() checks again within its transaction.
// A production adapter must derive transaction time from the authoritative DB,
// and persist the record, current projection and any outbox entries atomically.
class Store {
public:
    virtual ~Store() = default;
    virtual std::vector<Record> load(const std::string& instance) = 0;
    virtual Status commit(const Record& record, std::uint64_t expected_revision) = 0;
};
class Engine {
    const Definition definition_;
    Store& store_;
public:
    Engine(Definition definition, Store& store)
        : definition_(definition), store_(store) { definition_.validate(); }
    Result start(const std::string& instance, const std::string& command) {
        return apply({instance, command, "", 0}, true);
    }
    Result signal(const Event& event) { return apply(event, false); }
private:
    Result apply(const Event& event, bool starting) {
        if (event.instance.empty() || event.command.empty() ||
            (!starting && event.name.empty())) return {Status::invalid, {}};
        auto history = store_.load(event.instance);
        if (!history.empty() && (history.back().definition != definition_.id ||
                                 history.back().version != definition_.version))
            return {Status::invalid, {}};
        for (const auto& old : history)
            if (old.command == event.command) {
                if (old.event != event.name || old.revision - 1 != event.expected_revision)
                    return {Status::conflict, {}};
                return {Status::duplicate, old};
            }
        if (starting && !history.empty()) return {Status::conflict, {}};
        if (!starting && history.empty()) return {Status::missing, {}};
        const auto revision = history.empty() ? 0 : history.back().revision;
        if (revision != event.expected_revision ||
            revision == std::numeric_limits<std::uint64_t>::max())
            return {Status::conflict, {}};
        std::string from, to = definition_.initial;
        if (!starting) {
            if (history.back().terminal) return {Status::finished, {}};
            from = history.back().to;
            const auto& step = definition_.steps.at(from);
            const auto next = step.transitions.find(event.name);
            if (next == step.transitions.end()) return {Status::invalid, {}};
            to = next->second;
        }
        Record record{event.instance, definition_.id, definition_.version,
                      event.command, event.name, from, to, revision + 1,
                      definition_.steps.at(to).terminal};
        const auto status = store_.commit(record, revision);
        if (status == Status::duplicate) {
            for (const auto& old : store_.load(event.instance))
                if (old.command == event.command && old.event == event.name &&
                    old.revision - 1 == revision && old.definition == definition_.id &&
                    old.version == definition_.version) return {Status::duplicate, old};
            return {Status::conflict, {}};
        }
        return {status, status == Status::applied ? std::optional<Record>(record) : std::nullopt};
    }
};
} // namespace raftdb::workflow
