#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include <remote_action.h>

namespace crossdesk {

// Distances on the host's 120 x 75 mm precision touchpad. Use the same
// units in both axes so rotating a pair doesn't look like a pinch.
inline double TouchpadSpan(const std::vector<TouchContact>& pair) {
  return std::hypot(120.0 * (pair[0].x - pair[1].x), 75.0 * (pair[0].y - pair[1].y));
}

// Opt-in compatibility route for applications which ignore PT_TOUCHPAD zoom.
// A touchpad contact never becomes a screen tap. Wait for definite spreading
// or pinching, then keep the two screen contacts centred on the cursor.
class TouchscreenPinch {
 public:
  struct Target {
    int display;
    float x, y;
  };

  bool OnScreen() const { return screen_; }

  template <typename Send>
  bool Forward(const RemoteAction& frame, std::optional<Target> target, int display,
               const Send& send) {
    const auto& pair = frame.contacts;
    if (pair.empty()) {
      const bool screen = screen_;
      const int original_display = target_ ? target_->display : 0;
      *this = {};
      if (!screen) return send(frame);
      RemoteAction cancel{};
      cancel.type = ControlType::touch_frame;
      cancel.touch_display = original_display;
      return send(cancel);
    }
    const auto phase = pair.front().phase;
    if (phase == TouchPhase::down) {
      *this = {};
      if (target && target->display >= 0 && pair.size() == 2) {
        initial_ = TouchpadSpan(pair);
        if (initial_ >= 4) {
          target_ = target;
          center_x_ = (pair[0].x + pair[1].x) * .5;
          center_y_ = (pair[0].y + pair[1].y) * .5;
        }
      }
      return send(frame);
    }
    if (!target_) return send(frame);
    // Returning false makes TouchpadSender cancel the active route.
    if (target_->display != display || pair.size() != 2) return false;
    const double span = TouchpadSpan(pair);
    if (!screen_) {
      if (phase == TouchPhase::up) {
        target_.reset();
        return send(frame);
      }
      const double travel = std::hypot(120 * ((pair[0].x + pair[1].x) * .5 - center_x_),
                                         75 * ((pair[0].y + pair[1].y) * .5 - center_y_));
      const double change = std::abs(span - initial_);
      if (change < std::max(2.0, initial_ * .04) || travel > change) {
        // Once panning is established, finger drift must not cause a zoom.
        if (travel > 3.0 && travel > change) target_.reset();
        return send(frame);
      }
      RemoteAction stop{};
      stop.type = ControlType::touchpad_frame;
      if (!send(stop)) return false;
      screen_ = true;
      if (!send(ScreenFrame(TouchPhase::down, 1.0))) return false;
    }
    if (!send(ScreenFrame(phase, span / initial_))) return false;
    if (phase == TouchPhase::up) *this = {};
    return true;
  }

 private:
  RemoteAction ScreenFrame(TouchPhase phase, double scale) const {
    RemoteAction action{};
    action.type = ControlType::touch_frame;
    action.touch_display = target_->display;
    // Use the vertical axis near the sides so a pinch can still expand.
    const bool vertical = (target_->x < .12f || target_->x > .88f) &&
                          target_->y >= .16f && target_->y <= .84f;
    const float center = vertical ? target_->y : target_->x;
    const float room = std::min(center, 1.f - center);
    const float radius = std::min(vertical ? .09f : .055f, std::max(.025f, room * .5f));
    const float offset = radius * static_cast<float>(std::clamp(scale, .15, 2.0));
    const float middle = std::clamp(center, 2 * radius, 1 - 2 * radius);
    for (int id = 0; id != 2; ++id) {
      const float value = std::clamp(middle + (id ? offset : -offset), 0.f, 1.f);
      action.contacts.push_back({id, phase, vertical ? target_->x : value,
                                 vertical ? value : target_->y});
    }
    return action;
  }

  std::optional<Target> target_;
  double initial_ = 0, center_x_ = 0, center_y_ = 0;
  bool screen_ = false;
};

}  // namespace crossdesk
