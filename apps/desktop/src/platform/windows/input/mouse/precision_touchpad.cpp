#include "mouse_controller.h"

#include <cmath>

#include "interactive_desktop.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

// Local ABI for SDKs predating SYNTHETIC_DEVICE_CREATION_PARAMS. The
// Windows 11 API is optional even when compiling against a recent SDK.
struct TouchpadParams {
  POINTER_INPUT_TYPE pointer_type;
  ULONG max_count;
  POINTER_FEEDBACK_MODE feedback;
  HMONITOR monitor;
  ULONG width;
  ULONG height;
  DWORD options;
};
using CreateDevice = HSYNTHETICPOINTERDEVICE(WINAPI*)(const TouchpadParams*);
constexpr DWORD kPhysicalSize = 0x1;
constexpr DWORD kGestureOnly = 0x2;
// 120 x 75 mm virtual surface, in hundredths of a millimeter. The cursor
// selects the target window. Touchpad positions are never display pixels.
constexpr TouchpadParams kPad{PT_TOUCHPAD, kMaxTouchpadContacts, POINTER_FEEDBACK_NONE,
                              nullptr, 12000, 7500, kPhysicalSize | kGestureOnly};

const auto user32 = GetModuleHandleW(L"user32.dll");
const auto inject = reinterpret_cast<decltype(&InjectSyntheticPointerInput)>(
    GetProcAddress(user32, "InjectSyntheticPointerInput"));
const auto destroy = reinterpret_cast<decltype(&DestroySyntheticPointerDevice)>(
    GetProcAddress(user32, "DestroySyntheticPointerDevice"));

CreateDevice FindTouchpadApi() {
  auto address = GetProcAddress(user32, "CreateSyntheticPointerDevice2");
  if (!address) {
    // Some Windows 11 builds only export the documented ordinal.
    // https://learn.microsoft.com/windows/win32/input-precisiontouchpad/createsyntheticpointerdevice2
    OSVERSIONINFOEXW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    version.dwBuildNumber = 22000;
    if (VerifyVersionInfoW(&version, VER_BUILDNUMBER,
                           VerSetConditionMask(0, VER_BUILDNUMBER, VER_GREATER_EQUAL)))
      address = GetProcAddress(user32, MAKEINTRESOURCEA(2690));
  }
  return reinterpret_cast<CreateDevice>(address);
}
}  // namespace

bool PlatformMouseController::ProbeNativeTouchpad() {
  static const auto create = FindTouchpadApi();
  if (touchpad_failed_ || !create || !inject || !destroy) return false;
  if (touchpad_device_) return true;
  // Advertise support only after a real gesture-only device can be created.
  touchpad_device_ = create(&kPad);
  if (!touchpad_device_) {
    const auto error = GetLastError();
    touchpad_failed_ = !IsDesktopTransitionInputError(error);
    LOG_WARN("Precision touchpad creation failed, error={}", error);
    return false;
  }
  return true;
}

void PlatformMouseController::CancelTouchpad() {
  if (touchpad_device_) destroy(touchpad_device_);
  touchpad_device_ = nullptr;
  touchpad_time_ = 0;
}

bool PlatformMouseController::InjectTouchpad(const std::vector<TouchContact>& frame,
                                             uint32_t elapsed_ms) {
  if (frame.empty() || !ValidTouchpadFrame(frame) ||
      !IsCurrentSessionUserDesktopActive() || !ProbeNativeTouchpad()) return false;

  // User32 derives transitions from the contact bits for PT_TOUCHPAD.
  // Do not use the PT_TOUCH DOWN/UPDATE/UP sequence or promote to mouse.
  POINTER_TYPE_INFO pointers[kMaxTouchpadContacts]{};
  touchpad_time_ += elapsed_ms;
  if (!touchpad_time_) ++touchpad_time_;
  for (size_t i = 0; i < frame.size(); ++i) {
    const auto& point = frame[i];
    pointers[i].type = PT_TOUCHPAD;
    auto& info = pointers[i].touchInfo.pointerInfo;
    info.pointerType = PT_TOUCHPAD;
    info.pointerId = static_cast<UINT32>(point.id);
    info.pointerFlags = POINTER_FLAG_CONFIDENCE;
    if (point.phase != TouchPhase::up)
      info.pointerFlags |= POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
    info.ptHimetricLocation = {std::lround(point.x * kPad.width),
                               std::lround(point.y * kPad.height)};
    info.dwTime = touchpad_time_;
  }
  if (inject(touchpad_device_, pointers, static_cast<UINT32>(frame.size()))) return true;
  const auto error = GetLastError();
  CancelTouchpad();
  // Withdraw the capability at the next device poll. Reconnect to retry a
  // rejected stream, but allow transient desktop changes to recover in place.
  touchpad_failed_ = !IsDesktopTransitionInputError(error);
  LOG_WARN("Precision touchpad injection failed, error={}", error);
  return false;
}

}  // namespace crossdesk
