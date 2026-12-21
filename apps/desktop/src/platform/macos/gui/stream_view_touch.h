#pragma once

#import <AppKit/AppKit.h>

namespace crossdesk {

// Main thread only. Share the per-view subclass with the stream cursor so
// either feature can be enabled or removed independently on a winit view.
using StreamTouchHandler = void (^)(NSEvent* event, bool cancelled);
bool SetStreamTouchHandler(NSView* view, StreamTouchHandler handler);

}  // namespace crossdesk
