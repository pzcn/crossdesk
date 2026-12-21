#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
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
  bool Magnifying() const { return pinch_.has_value(); }

  void Sample(std::vector<TouchContact> points, uint32_t ms) {
    if (!Magnifying()) Submit(std::move(points), ms);
  }

  // A recognized AppKit pinch may arrive without raw touches, or take over
  // after the initial pair. Drive just one pair until the gesture ends.
  bool Magnify(TouchPhase phase, double delta, uint32_t ms) {
    if (phase == TouchPhase::down) {
      if (Magnifying() || points_.size() > 2 || !std::isfinite(delta)) return false;
      if (!Active()) {
        // A 40 mm initial span on the host's 120 mm pad leaves room to spread.
        Submit({{0, TouchPhase::down, 1.f / 3, .5f},
                {1, TouchPhase::down, 2.f / 3, .5f}}, ms);
        if (!Active()) return false;
      }
      pinch_.emplace(points_[0], points_[1]);
    }
    if (!Magnifying()) return false;
    if (phase == TouchPhase::cancel || !std::isfinite(delta)) {
      Cancel();
      return true;
    }
    if (delta != 0) {
      Submit(pinch_->Move(delta), ms);
      if (!Active()) return false;
    }
    if (phase == TouchPhase::up) End(ms);
    return true;
  }

  void Refresh(uint32_t ms) {
    if (Active() && ms - last_ms_ >= 100) Submit(points_, ms);
  }

  void End(uint32_t ms) {
    pinch_.reset();
    if (!Active()) return;
    for (auto& p : points_) p.phase = TouchPhase::up;
    if (!Transmit(points_, ms)) Cancel();
    points_.clear();
    // The Mac can send momentum long after the fingers lift.
  }

  void Cancel() {
    pinch_.reset();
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
  struct Pinch {
    Pinch(const TouchContact& a, const TouchContact& b)
        : x((static_cast<double>(a.x) + b.x) / 2), y((static_cast<double>(a.y) + b.y) / 2),
          dx(a.x - x), dy(a.y - y) {
      // Stop both fingers together when either one reaches a pad edge.
      if (dx != 0) limit = std::min(limit, std::min(x, 1 - x) / std::abs(dx));
      if (dy != 0) limit = std::min(limit, std::min(y, 1 - y) / std::abs(dy));
    }

    std::vector<TouchContact> Move(double delta) {
      // Magnification is incremental. Scale both contacts around a fixed
      // midpoint so Windows sees a zoom with no simultaneous pan.
      scale = std::clamp(scale + delta, 0.1, limit);
      const auto coord = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
      return {{0, TouchPhase::move, coord(x + dx * scale), coord(y + dy * scale)},
              {1, TouchPhase::move, coord(x - dx * scale), coord(y - dy * scale)}};
    }
    double x, y, dx, dy, scale = 1, limit = 3;
  };

  void Submit(std::vector<TouchContact> points, uint32_t ms) {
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

  bool Transmit(const std::vector<TouchContact>& points, uint32_t ms) {
    RemoteAction frame{};
    frame.type = ControlType::touchpad_frame;
    frame.contacts = points;
    frame.touchpad_ms = ms;
    return send_(frame);
  }
  Send send_;
  std::optional<Pinch> pinch_;
  std::vector<TouchContact> points_;
  uint32_t last_ms_ = 0;
  bool suppress_ = false;
};

}  // namespace crossdesk
