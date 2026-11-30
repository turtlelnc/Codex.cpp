#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace codex::agent {

// Hosts supply model I/O, policy, tool execution and persistence. A host may
// request the model again only after every tool call in the response resolves.
class Turn {
public:
    explicit Turn(std::optional<std::uint64_t> max_steps) : max_steps_(max_steps) {}

    std::uint64_t begin_model() {
        if (phase_ != Phase::model_ready || (max_steps_ && steps_ >= *max_steps_)) return 0;
        phase_ = Phase::model_pending;
        return ++steps_;
    }

    bool accept_response(std::vector<std::string> ids, std::optional<std::size_t> max_calls = {}) {
        if (phase_ != Phase::model_pending || (max_calls && ids.size() > *max_calls)) return false;
        std::unordered_set<std::string_view> unique_ids;
        for (const auto& id : ids) {
            if (id.empty() || !unique_ids.insert(id).second) return false;
        }
        ids_ = std::move(ids);
        index_ = 0;
        phase_ = ids_.empty() ? Phase::answer : Phase::tool_ready;
        return true;
    }

    std::optional<std::size_t> begin_tool() {
        if (phase_ != Phase::tool_ready) return std::nullopt;
        phase_ = Phase::tool_pending;
        return index_;
    }

    bool record_tool(std::string_view id) {
        if (phase_ != Phase::tool_pending || id != ids_[index_]) return false;
        phase_ = ++index_ == ids_.size() ? Phase::model_ready : Phase::tool_ready;
        return true;
    }

    // Desktop may add user steering or a review request after an answer.
    bool continue_after_answer() {
        if (phase_ != Phase::answer) return false;
        phase_ = Phase::model_ready;
        return true;
    }

    void cancel() { phase_ = Phase::cancelled; }

private:
    enum class Phase { model_ready, model_pending, tool_ready, tool_pending, answer, cancelled };
    const std::optional<std::uint64_t> max_steps_;
    std::uint64_t steps_ = 0;
    Phase phase_ = Phase::model_ready;
    std::vector<std::string> ids_;
    std::size_t index_ = 0;
};

} // namespace codex::agent
