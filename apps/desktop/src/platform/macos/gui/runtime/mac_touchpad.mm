#include "mac_touchpad.h"

#import <AppKit/AppKit.h>

#include <algorithm>

#include "rd_log.h"

namespace crossdesk {
namespace {
uint32_t Milliseconds(NSTimeInterval uptime) {
  return static_cast<uint32_t>(static_cast<uint64_t>(uptime * 1000));
}
}  // namespace

struct MacTouchpad::Monitor {
  __weak NSView* view;
  id token = nil;
  NSArray* identities = nil;
  NSTouchTypeMask old_types;
  TouchpadSender sender;
  bool reported_pinch = false;

  Monitor(NSView* target, TouchpadSender::Send send)
      : view(target), old_types(target.allowedTouchTypes), sender(std::move(send)) {
    // winit owns this view. Observe indirect touches without replacing its
    // responder or interfering with the ordinary click and pointer paths.
    target.allowedTouchTypes = old_types | NSTouchTypeMaskIndirect;
    token = [NSEvent addLocalMonitorForEventsMatchingMask:
        NSEventMaskGesture | NSEventMaskMagnify | NSEventMaskScrollWheel
        handler:^NSEvent*(NSEvent* event) {
          return this->Handle(event);
        }];
  }

  ~Monitor() {
    if (token) [NSEvent removeMonitor:token];
    NSView* target = view;
    if (target && !(old_types & NSTouchTypeMaskIndirect))
      target.allowedTouchTypes = target.allowedTouchTypes & ~NSTouchTypeMaskIndirect;
    Cancel();
  }

  void Cancel() {
    identities = nil;
    sender.Cancel();
  }

  NSEvent* Handle(NSEvent* event) {
    NSWindow* window = view.window;
    if (!window || !window.isKeyWindow || !NSApp.isActive ||
        (event.window && event.window != window)) return event;
    if (event.type == NSEventTypeScrollWheel) {
      const bool fresh = event.phase & (NSEventPhaseBegan | NSEventPhaseMayBegin);
      if (sender.ConsumeScroll(event.hasPreciseScrollingDeltas, event.phase != NSEventPhaseNone,
                               fresh, event.momentumPhase != NSEventPhaseNone)) return nil;
      return event;
    }
    if (event.type == NSEventTypeMagnify) {
      const auto phase = event.phase;
      TouchPhase step;
      if (phase & NSEventPhaseCancelled) step = TouchPhase::cancel;
      else if (phase & NSEventPhaseEnded) step = TouchPhase::up;
      else if (phase & NSEventPhaseBegan) step = TouchPhase::down;
      else if (phase & NSEventPhaseChanged) step = TouchPhase::move;
      else return event;
      if (!sender.Magnify(step, event.magnification, Milliseconds(event.timestamp)))
        return event;
      identities = nil;
      if (!reported_pinch && step == TouchPhase::move) {
        LOG_INFO("Forwarded macOS magnification as a precision touchpad gesture");
        reported_pinch = true;
      }
      return nil;
    }
    // Raw touch endings can precede the last magnify delta.
    if (!sender.Magnifying()) Samples(event);
    return event;
  }

  void Samples(NSEvent* event) {
    // allTouches includes stationary and ending fingers. NSSet enumeration
    // order changes between samples, so preserve slots by NSTouch.identity.
    NSMutableArray<NSTouch*>* touches = [NSMutableArray array];
    bool began = false;
    for (NSTouch* touch in event.allTouches) {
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
    if (touches.count < 2 || touches.count > kMaxTouchpadContacts) {
      sender.End(ms);
      identities = nil;
      return;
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
    sender.Sample(std::move(points), ms);
    if (!sender.Active()) identities = nil;
  }
};

MacTouchpad::MacTouchpad(void* view, TouchpadSender::Send send)
    : monitor_(std::make_unique<Monitor>((__bridge NSView*)view, std::move(send))) {}

MacTouchpad::~MacTouchpad() = default;
void MacTouchpad::Cancel() { monitor_->Cancel(); }
void MacTouchpad::Refresh() {
  monitor_->sender.Refresh(Milliseconds(NSProcessInfo.processInfo.systemUptime));
}

}  // namespace crossdesk
