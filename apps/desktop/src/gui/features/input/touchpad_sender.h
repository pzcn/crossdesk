#pragma once

#include <functional>
#include <utility>

#include <remote_action.h>

namespace crossdesk {

// One window owns one sender. Only suppress AppKit's wheel stream after
// transport accepts the corresponding touchpad down frame.
class TouchpadSender {
 public:
  using Send = std::function<bool(const RemoteAction&)>;
  explicit TouchpadSender(Send send) : send_(std::move(send)) {}

  bool Active() const { return !points_.empty(); }

  void Sample(std::vector<TouchContact> points, uint32_t ms) {
    const bool start = !Active();
    if (!start && points.size() != points_.size()) {
      Cancel();
      return;
    }
    for (auto& p : points) p.phase = start ? TouchPhase::down : TouchPhase::move;
    if (!ValidTouchpadFrame(points) || points.empty() || !Transmit(points, ms)) {
      Cancel();
      return;
    }
    points_ = std::move(points);
    last_ms_ = ms;
    suppress_ = true;
  }

  void Refresh(uint32_t ms) {
    if (Active() && ms - last_ms_ >= 100) Sample(points_, ms);
  }

  void End(uint32_t ms) {
    if (!Active()) return;
    for (auto& p : points_) p.phase = TouchPhase::up;
    if (!Transmit(points_, ms)) Cancel();
    points_.clear();
    // The Mac can send momentum long after the fingers lift.
  }

  void Cancel() {
    if (Active()) {
      points_.clear();
      Transmit({}, 0);
    }
    suppress_ = false;
  }

  bool ConsumeScroll(bool precise, bool phased, bool new_gesture, bool momentum) {
    if (!precise || (!phased && !momentum)) return false;
    if (!Active() && new_gesture && !momentum) suppress_ = false;
    return suppress_;
  }

 private:
  bool Transmit(const std::vector<TouchContact>& points, uint32_t ms) {
    RemoteAction frame{};
    frame.type = ControlType::touchpad_frame;
    frame.contacts = points;
    frame.touchpad_ms = ms;
    return send_(frame);
  }
  Send send_;
  std::vector<TouchContact> points_;
  uint32_t last_ms_ = 0;
  bool suppress_ = false;
};

}  // namespace crossdesk
