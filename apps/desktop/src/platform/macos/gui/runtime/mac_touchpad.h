#pragma once

#include <memory>

#include "features/input/touchpad_sender.h"

namespace crossdesk {

// Created, polled and removed on the AppKit main thread.
class MacTouchpad {
 public:
  MacTouchpad(void* view, TouchpadSender::Send send);
  ~MacTouchpad();
  void Cancel();
  void Refresh();

 private:
  struct Monitor;
  std::unique_ptr<Monitor> monitor_;
};

}  // namespace crossdesk
