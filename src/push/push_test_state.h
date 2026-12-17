#pragma once
#include <stdint.h>

namespace PushTestState {
constexpr uint32_t kCooldownMs = 15000;
constexpr uint32_t kRetentionMs = 120000;
enum class State : uint8_t { Unknown, Queued, Running, Accepted, Failed };
enum class Admission : uint8_t { Ok, Busy, Cooldown };

inline const char* name(State state) {
  switch (state) {
    case State::Queued: return "queued";
    case State::Running: return "running";
    case State::Accepted: return "accepted";
    case State::Failed: return "failed";
    default: return "unknown";
  }
}

class Jobs {
  struct Result {
    uint32_t id = 0;
    uint32_t doneAt = 0;
    State state = State::Unknown;
  };
  Result records_[4]{};
  uint32_t active_ = 0;
  uint32_t serial_ = 0;
  uint32_t startedAt_ = 0;
  unsigned cursor_ = 0;
  bool haveStarted_ = false;

public:
  Admission start(uint32_t now, uint32_t& id) {
    if (active_) return Admission::Busy;
    if (haveStarted_ && now - startedAt_ < kCooldownMs) return Admission::Cooldown;
    if (++serial_ == 0) ++serial_;
    id = active_ = serial_;
    startedAt_ = now;
    haveStarted_ = true;
    auto& slot = records_[cursor_++ % 4];
    slot.id = id;
    slot.doneAt = 0;
    slot.state = State::Queued;
    return Admission::Ok;
  }

  void running(uint32_t id) {
    if (!id || id != active_) return;
    for (auto& item : records_) if (item.id == id) item.state = State::Running;
  }

  void complete(uint32_t id, bool accepted, uint32_t now) {
    if (!id || id != active_) return;
    for (auto& item : records_) {
      if (item.id == id) {
        item.state = accepted ? State::Accepted : State::Failed;
        item.doneAt = now;
      }
    }
    active_ = 0;
  }

  State get(uint32_t id, uint32_t now) const {
    if (!id) return State::Unknown;
    for (const auto& item : records_) {
      if (item.id == id &&
          (item.state == State::Queued || item.state == State::Running ||
           now - item.doneAt < kRetentionMs)) return item.state;
    }
    return State::Unknown;
  }
};
} // namespace PushTestState
