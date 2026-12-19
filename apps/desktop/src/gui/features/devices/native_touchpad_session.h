#pragma once

#include <algorithm>
#include <chrono>
#include <string>

#include "device_controller.h"
#include "features/input/input_outcome.h"

namespace crossdesk {

// Serialized by SessionDeviceManager's mouse lock. A late move or release
// cannot start a gesture or end another controller's gesture.
class NativeTouchpadSession {
 public:
  using Clock = std::chrono::steady_clock;

  void Cancel(MouseController* mouse, const std::string& id = {}) {
    if (owner_.empty() || (!id.empty() && owner_ != id)) return;
    if (mouse) mouse->CancelTouchpad();
    owner_.clear();
  }

  void Expire(MouseController* mouse, Clock::time_point now) {
    // The sender refreshes stationary fingers. Recover a lost terminal frame
    // even when the transport never reports a disconnect.
    if (now - last_frame_ >= std::chrono::seconds(2)) Cancel(mouse);
  }

  InputOutcome Apply(MouseController& mouse, const std::string& id,
                     const RemoteAction& frame, Clock::time_point now = Clock::now()) {
    if (id.empty() || (!owner_.empty() && owner_ != id) ||
        !ValidTouchpadFrame(frame.contacts)) return InputOutcome::ignored;
    if (frame.contacts.empty()) {
      Cancel(&mouse, id);
      return InputOutcome::applied;
    }
    const auto phase = frame.contacts.front().phase;
    if (phase == TouchPhase::down) {
      Cancel(&mouse);
      owner_ = id;
      fingers_ = frame.contacts.size();
    } else if (owner_.empty() || fingers_ != frame.contacts.size()) {
      return InputOutcome::ignored;
    }
    // Keep finger velocity independent of network jitter. Unsigned subtraction
    // handles wraparound. Never feed a remote clock directly into User32.
    // A queued event can predate the most recent stationary refresh.
    const uint32_t delta = frame.touchpad_ms - last_sample_;
    const uint32_t elapsed = phase == TouchPhase::down || delta > 0x7fffffffu
        ? 1u : std::clamp(delta, 1u, 1000u);
    if (!mouse.InjectTouchpad(frame.contacts, elapsed)) {
      Cancel(&mouse);
      return InputOutcome::failed;
    }
    last_sample_ = frame.touchpad_ms;
    last_frame_ = now;
    if (phase == TouchPhase::up) owner_.clear();
    return InputOutcome::applied;
  }

 private:
  std::string owner_;
  std::size_t fingers_ = 0;
  uint32_t last_sample_ = 0;
  Clock::time_point last_frame_{};
};

}  // namespace crossdesk
