/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CONTROLLER_PROTOCOL_H_
#define _CONTROLLER_PROTOCOL_H_

#include "../../../libs/controller/include/mobile_controller_protocol.h"
#include <stream_names.h>
#include <string_view>
namespace crossdesk::android_controller {
using mobile_controller::SecureAttentionMessage;
using mobile_controller::PrivacyMessage;
using mobile_controller::VideoSettingsMessage;
using mobile_controller::NetworkReport;
using mobile_controller::RelativeMouseMessage;

// State uses the mouse stream; images use their own reliable stream. Also
// accept the legacy mouse-stream image route supported by the desktop receiver.
inline bool IsCursorStream(std::string_view stream) {
  return stream == kMouseStream || stream == kCursorImageStream;
}
inline bool IsCursorMessage(std::string_view stream, ControlType type) {
  return (stream == kMouseStream && type == ControlType::cursor_state) ||
         (IsCursorStream(stream) && type == ControlType::cursor_image);
}
}

#endif
