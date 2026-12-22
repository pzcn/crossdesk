#include "mac_touchpad.h"

#include <algorithm>
#include <optional>

#include "rd_log.h"
#include "stream_view_touch.h"

namespace crossdesk {
namespace {
uint32_t Milliseconds(NSTimeInterval uptime) {
  return static_cast<uint32_t>(static_cast<uint64_t>(uptime * 1000));
}
}  // namespace

struct MacTouchpad::Monitor {
  __weak NSView* view;
  id token = nil;
  __weak NSEvent* monitored_magnify = nil;
  std::optional<uint32_t> unphased_ms;
  bool magnify_sequence = false;
  NSArray* identities = nil;
  NSTouchTypeMask old_types;
  TouchpadSender sender;
  bool installed = false;
  bool reported_raw = false;
  bool reported_pinch = false;

  Monitor(NSView* target, TouchpadSender::Send send)
      : view(target), old_types(target.allowedTouchTypes), sender(std::move(send)) {
    // Read the view's touch callbacks, including those delivered alongside
    // recognized gestures. A magnify event alone has no reliable contact set.
    installed = SetStreamTouchHandler(target, ^(NSEvent* event, SEL selector) {
      if (selector == @selector(magnifyWithEvent:)) {
        // The local monitor may already have handled this exact event.
        if (this->monitored_magnify != event) this->Handle(event);
        return;
      }
      if (this->sender.Magnifying()) return;
      if (!this->Accepts(event)) {
        if (this->sender.Active()) this->Cancel();
        return;
      }
      if (selector == @selector(touchesCancelledWithEvent:)) {
        if (!this->sender.Active()) return;
        // AppKit can take the pair away just as it starts a magnify.
        // Let the next native delta start the fallback in this window.
        this->magnify_sequence = false;
        this->Cancel();
        return;
      }
      this->Samples(event);
    });
    target.allowedTouchTypes = old_types | NSTouchTypeMaskIndirect;
    NSEventMask mask = NSEventMaskMagnify | NSEventMaskScrollWheel;
    // Retain the local monitor for views that can't be subclassed.
    if (!installed) mask |= NSEventMaskGesture;
    token = [NSEvent addLocalMonitorForEventsMatchingMask:mask
        handler:^NSEvent*(NSEvent* event) {
          return this->Handle(event);
        }];
  }

  ~Monitor() {
    if (token) [NSEvent removeMonitor:token];
    NSView* target = view;
    if (installed) SetStreamTouchHandler(target, nil);
    if (target && !(old_types & NSTouchTypeMaskIndirect))
      target.allowedTouchTypes = target.allowedTouchTypes & ~NSTouchTypeMaskIndirect;
    Cancel();
  }

  void Cancel() {
    identities = nil;
    if (unphased_ms) magnify_sequence = false;
    unphased_ms.reset();
    sender.Cancel();
  }

  void Refresh(uint32_t ms) {
    if (unphased_ms && ms - *unphased_ms >= 180 && ms - *unphased_ms < 0x80000000u) {
      sender.Magnify(TouchPhase::up, 0, ms);
      magnify_sequence = false;
      unphased_ms.reset();
    }
    sender.Refresh(ms);
    CheckFallback();
  }

  bool Accepts(NSEvent* event) const {
    NSWindow* window = view.window;
    return window && window.isKeyWindow && NSApp.isActive &&
           (!event.window || event.window == window);
  }

  void CheckFallback() {
    if (!sender.Active()) identities = nil;
    if (!sender.Magnifying()) return;
    identities = nil;
    if (!reported_pinch) {
      LOG_INFO("Using macOS magnification fallback for the precision touchpad");
      reported_pinch = true;
    }
  }

  NSEvent* Handle(NSEvent* event) {
    if (!Accepts(event)) return event;
    if (event.type == NSEventTypeScrollWheel) {
      const bool fresh = event.phase & (NSEventPhaseBegan | NSEventPhaseMayBegin);
      std::optional<uint32_t> movement;
      if (event.scrollingDeltaX != 0 || event.scrollingDeltaY != 0)
        movement = Milliseconds(event.timestamp);
      if (sender.ConsumeScroll(event.hasPreciseScrollingDeltas, event.phase != NSEventPhaseNone,
                               fresh, event.momentumPhase != NSEventPhaseNone, movement)) return nil;
      if (!sender.Active()) identities = nil;
      return event;
    }
    if (event.type == NSEventTypeMagnify) {
      monitored_magnify = event;
      const auto phase = event.phase;
      const uint32_t ms = Milliseconds(event.timestamp);
      TouchPhase step;
      if (phase & NSEventPhaseCancelled) step = TouchPhase::cancel;
      else if (phase & NSEventPhaseEnded) step = TouchPhase::up;
      else if (phase & NSEventPhaseBegan) step = TouchPhase::down;
      else if ((phase & NSEventPhaseChanged) || phase == NSEventPhaseNone) {
        // Some event streams start with a delta. Never restart on the tail
        // of a gesture whose raw fingers have already lifted.
        step = magnify_sequence ? TouchPhase::move : TouchPhase::down;
      } else return event;
      magnify_sequence = step == TouchPhase::down || step == TouchPhase::move;
      if (phase == NSEventPhaseNone) unphased_ms = ms;
      else unphased_ms.reset();
      if (!sender.Magnify(step, event.magnification, ms)) return event;
      CheckFallback();
      // Let AppKit dispatch any associated raw callbacks to our view.
      return sender.Magnifying() ? nil : event;
    }
    // Raw touch endings can precede the last magnify delta.
    if (!sender.Magnifying()) Samples(event);
    return event;
  }

  void Samples(NSEvent* event) {
    // The view filter includes stationary fingers but excludes other views.
    // NSSet order changes between samples. Keep slots by NSTouch.identity.
    NSMutableArray<NSTouch*>* touches = [NSMutableArray array];
    bool began = false;
    NSSet<NSTouch*>* snapshot = installed
        ? [event touchesMatchingPhase:NSTouchPhaseTouching inView:view]
        : event.allTouches;
    for (NSTouch* touch in snapshot) {
      if (touch.type != NSTouchTypeIndirect) continue;
      if (touch.phase == NSTouchPhaseCancelled) {
        Cancel();
        return;
      }
      if (!(touch.phase & NSTouchPhaseTouching) || touch.isResting) continue;
      if (touches.count && touches.firstObject.device != touch.device) {
        Cancel();
        return;
      }
      began |= touch.phase == NSTouchPhaseBegan;
      [touches addObject:touch];
    }
    const uint32_t ms = Milliseconds(event.timestamp);
    if (touches.count < 2) {
      sender.EndSamples(ms);
      identities = nil;
      return;
    }
    if (touches.count > kMaxTouchpadContacts) {
      Cancel();
      return;
    }
    if (sender.RawEnded()) {
      if (!began) return;
      sender.End(ms);
      identities = nil;
    }
    bool changed = identities.count != touches.count;
    for (NSTouch* touch in touches)
      if (![identities containsObject:touch.identity]) changed = true;
    if (changed) {
      // Do not claim a gesture that started outside the session or before
      // a capability change. A finger joining/leaving closes the old group.
      if (!sender.Active() && !began) return;
      if (sender.Active()) Cancel();
      NSMutableArray* slots = [NSMutableArray array];
      for (NSTouch* touch in touches) [slots addObject:touch.identity];
      identities = [slots copy];
    }
    std::vector<TouchContact> points(touches.count);
    for (NSTouch* touch in touches) {
      const auto slot = [identities indexOfObject:touch.identity];
      if (slot >= points.size()) {
        Cancel();
        return;
      }
      const NSPoint p = touch.normalizedPosition;
      points[slot] = {static_cast<int>(slot), TouchPhase::move,
                      static_cast<float>(std::clamp(p.x, 0.0, 1.0)),
                      static_cast<float>(std::clamp(1.0 - p.y, 0.0, 1.0))};
    }
    const bool continuing = sender.Active();
    sender.Sample(std::move(points), ms);
    if (!sender.Active()) identities = nil;
    else if (continuing && !reported_raw) {
      LOG_INFO("Forwarding macOS trackpad contacts to the precision touchpad");
      reported_raw = true;
    }
  }
};

MacTouchpad::MacTouchpad(void* view, TouchpadSender::Send send)
    : monitor_(std::make_unique<Monitor>((__bridge NSView*)view, std::move(send))) {}

MacTouchpad::~MacTouchpad() = default;
void MacTouchpad::Cancel() { monitor_->Cancel(); }
void MacTouchpad::Refresh() {
  monitor_->Refresh(Milliseconds(NSProcessInfo.processInfo.systemUptime));
}

}  // namespace crossdesk
