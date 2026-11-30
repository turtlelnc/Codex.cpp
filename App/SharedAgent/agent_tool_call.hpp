#pragma once

#include <optional>
#include <string>
#include <utility>

namespace codex::agent {

struct ToolReply {
    std::string call_id;
    std::string output;
};

class ToolCall {
public:
    enum class State { awaiting_approval, ready, denied, executing, finished };

    ToolCall(std::string id, bool requires_approval)
        : id_(std::move(id)),
          state_(requires_approval ? State::awaiting_approval : State::ready) {}

    State state() const { return state_; }

    bool decide(bool approved) {
        if (state_ != State::awaiting_approval) return false;
        state_ = approved ? State::ready : State::denied;
        return true;
    }

    bool begin() {
        if (state_ != State::ready) return false;
        state_ = State::executing;
        return true;
    }

    std::optional<ToolReply> finish(std::string output) {
        if (state_ != State::executing && state_ != State::denied) return std::nullopt;
        state_ = State::finished;
        return ToolReply{id_, std::move(output)};
    }

private:
    const std::string id_;
    State state_;
};

} // namespace codex::agent
