#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>

#include <remote_action.h>

#include "touchscreen_pinch.h"

namespace crossdesk {

// One window owns one sender. Only suppress AppKit's wheel stream after
// transport accepts the corresponding touchpad down frame.
class TouchpadSender {
 public:
  using Send = std::function<bool(const RemoteAction&)>;
  explicit TouchpadSender(Send send) : send_(std::move(send)) {}

  bool Active() const { return !points_.empty(); }
  bool Magnifying() const { return pinch_.has_value(); }
  bool RawEnded() const { return raw_end_ms_.has_value(); }

  void Sample(std::vector<TouchContact> points, uint32_t ms) {
    // Once fallback has moved the pair, switching coordinates mid-pinch
    // would inject a jump. Until then the real fingers always win.
    if (Magnifying() || RawEnded()) return;
    const bool moved = Active() && !std::equal(
        points.begin(), points.end(), points_.begin(), points_.end(),
        [](const auto& a, const auto& b) { return a.x == b.x && a.y == b.y; });
    Submit(std::move(points), ms);
    if (!Active()) return;
    if (points_.size() != 2) pending_.reset();
    if (moved) scroll_since_.reset();
    if (pending_) {
      if (moved) pending_->raw_motion = true;
      const double span = TouchpadSpan(points_);
      if (!moved && !pending_->span) pending_->span = span;
      if (moved && std::abs(span - pending_->span) >= .1) {
        // Only a change in finger separation can cover magnification.
        // Translation and sub-millimetre noise must not starve the fallback.
        pending_->span = span;
        pending_->delta = 0;
        pending_->span_changed = true;
        pending_->since = pending_->last_event = ms;
      }
    }
  }

  // The last touch snapshot and the end of a recognized pinch need not
  // coincide. A resting thumb can leave the snapshot halfway through a
  // pinch. Retain the pair until AppKit ends or continues the gesture.
  void EndSamples(uint32_t ms) {
    if (!Active() || Magnifying() || RawEnded()) return;
    if (pending_) raw_end_ms_ = ms;
    else End(ms);
  }

  // AppKit can report a magnification before, after, or instead of the
  // corresponding touch callbacks. Only the fallback waits for raw motion.
  bool Magnify(TouchPhase phase, double delta, uint32_t ms) {
    if (phase == TouchPhase::down) {
      if (pending_ || Magnifying() || points_.size() > 2 || !std::isfinite(delta)) return false;
      pending_ = PendingPinch{ms, ms, Active() ? TouchpadSpan(points_) : 0.0};
    }
    if (!pending_ && !Magnifying()) return false;
    if (phase == TouchPhase::cancel || !std::isfinite(delta)) {
      pending_.reset();
      if (Magnifying() || RawEnded()) Cancel();
      return true;
    }
    if (RawEnded() && phase == TouchPhase::move) {
      raw_end_ms_ = ms;
      if (pending_ && delta != 0) {
        // Continue at the existing span, never replaying a delta that the
        // last raw motion already covered or creating a second down.
        if (!pending_->span_changed) delta += pending_->delta;
        pending_.reset();
        pinch_.emplace(points_[0], points_[1]);
      }
    }
    if (pending_) {
      // After a pause the next magnify can arrive just before its raw
      // sample. Do not switch an established raw stream on that first event.
      if (pending_->raw_motion && Expired(ms, pending_->last_event)) {
        pending_->since = ms;
        pending_->delta = 0;
      }
      pending_->last_event = ms;
      pending_->delta += delta;
      if (!ResolvePinch(ms, phase == TouchPhase::up)) return false;
    } else if (delta != 0) {
      Submit(pinch_->Move(delta), ms);
      if (!Active()) return false;
    }
    if (phase == TouchPhase::up && (Magnifying() || RawEnded())) End(ms);
    return true;
  }

  void Refresh(uint32_t ms) {
    if (raw_end_ms_) {
      const uint32_t elapsed = ms - *raw_end_ms_;
      if (elapsed >= 180 && elapsed < 0x80000000u) {
        End(ms);
        return;
      }
    } else if (pending_ && !pending_->raw_motion) {
      ResolvePinch(ms, false);
    }
    if (Active() && ms - last_ms_ >= 100) Submit(points_, ms);
  }

  void End(uint32_t ms) {
    raw_end_ms_.reset();
    // A short pinch can finish before the fallback deadline. Only flush
    // unmatched magnification when no raw movement covered the gesture.
    if (pending_ && Active() && !ResolvePinch(ms, true)) return;
    pending_.reset();
    pinch_.reset();
    scroll_since_.reset();
    if (!Active()) return;
    for (auto& p : points_) p.phase = TouchPhase::up;
    if (!Transmit(points_, ms)) Cancel();
    points_.clear();
    // The Mac can send momentum long after the fingers lift.
  }

  void Cancel() {
    raw_end_ms_.reset();
    pending_.reset();
    pinch_.reset();
    scroll_since_.reset();
    if (Active()) {
      points_.clear();
      Transmit({}, 0);
    }
    suppress_ = false;
  }

  bool ConsumeScroll(bool precise, bool phased, bool new_gesture, bool momentum,
                     std::optional<uint32_t> movement_ms = std::nullopt) {
    if (!precise || (!phased && !momentum)) return false;
    if (!Active() && new_gesture && !momentum) suppress_ = false;
    // Some devices provide only an initial pair, followed by wheel events.
    // Do not swallow a whole scroll when no corresponding motion arrives.
    if (movement_ms && !momentum && Active() && !Magnifying() && !pending_) {
      if (!scroll_since_) scroll_since_ = *movement_ms;
      if (Expired(*movement_ms, *scroll_since_)) Cancel();
    }
    return suppress_;
  }

 private:
  struct PendingPinch {
    uint32_t since;
    uint32_t last_event;
    double span;
    double delta = 0;
    bool span_changed = false;
    bool raw_motion = false;
  };

  static bool Expired(uint32_t ms, uint32_t since) {
    // Allow several sampling intervals for either AppKit event order.
    // A queued event may predate the last callback. Handle clock wrap too.
    const uint32_t elapsed = ms - since;
    return elapsed >= 48 && elapsed <= 0x7fffffffu;
  }

  bool ResolvePinch(uint32_t ms, bool ending) {
    const auto pending = *pending_;
    if (!ending && (pending.delta == 0 || !Expired(ms, pending.since))) return true;
    pending_.reset();
    if (pending.delta == 0 || (ending && pending.span_changed)) return true;
    if (!Active()) {
      // A 40 mm initial span on the host's 120 mm pad leaves room to spread.
      Submit({{0, TouchPhase::down, 1.f / 3, .5f},
              {1, TouchPhase::down, 2.f / 3, .5f}}, pending.since);
      if (!Active()) return false;
    }
    pinch_.emplace(points_[0], points_[1]);
    Submit(pinch_->Move(pending.delta), ms);
    return Active();
  }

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
  std::optional<PendingPinch> pending_;
  std::optional<uint32_t> raw_end_ms_;
  std::optional<uint32_t> scroll_since_;
  std::optional<Pinch> pinch_;
  std::vector<TouchContact> points_;
  uint32_t last_ms_ = 0;
  bool suppress_ = false;
};

}  // namespace crossdesk
