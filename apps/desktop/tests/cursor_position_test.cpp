#include <iostream>
#include <vector>

#include <remote_action.h>

#include "captured_cursor_image.h"
#include "cursor_image.h"
#include "cursor_position.h"
#include "cursor_presentation.h"
#include "display_info.h"
#include "features/input/pointer_motion.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  const std::vector<crossdesk::DisplayInfo> displays = {
      crossdesk::DisplayInfo("Test Display", 0, 0, 1920, 1080)};
  crossdesk::CursorState normalized_cursor{};
  bool ok = Expect(
      crossdesk::NormalizeCursorPosition(960.0, 540.0, displays, 0,
                                         &normalized_cursor) &&
          normalized_cursor.position_valid &&
          normalized_cursor.x == 0.5f && normalized_cursor.y == 0.5f,
      "cursor position should use continuous display extents");
  crossdesk::CursorImageCache<int> images;
  for (int id = 1; id <= 64; ++id) images.Insert(id, id);
  ok &= Expect(images.Touch(1), "the existing cursor image should be reusable");
  images.Insert(65, 65);
  ok &= Expect(images.Find(1) && !images.Find(2) && images.Find(65),
               "eviction must follow wire reference order");
  images.Clear();
  ok &= Expect(!images.Find(1) && !images.Find(65),
               "a new connection must start with an empty cursor cache");
  ok &= Expect(crossdesk::StraightCursorChannel(64, 128) == 128 &&
                   crossdesk::StraightCursorChannel(32, 128) == 64 &&
                   crossdesk::StraightCursorChannel(255, 0) == 0,
               "premultiplied cursor channels must convert to straight RGBA");

  using Mode = crossdesk::CursorRenderMode;
  using Shape = crossdesk::RemoteCursorShape;
  using Reason = crossdesk::CursorHiddenReason;
  using Platform = crossdesk::HostPlatform;
  using Presentation = crossdesk::CursorPresentation;
  normalized_cursor.visible = true;
  normalized_cursor.render_mode = Mode::embedded;
  ok &= Expect(Presentation::SuppressCursor(normalized_cursor, Shape::default_cursor),
               "embedded must suppress the local pointer even with an arrow selected");

  normalized_cursor.visible = false;
  normalized_cursor.render_mode = Mode::hidden;
  normalized_cursor.hidden_reason = Reason::no_pointing_device;
  Presentation windows;
  windows.Observe(normalized_cursor, 100);
  ok &= Expect(Presentation::SuppressCursor(normalized_cursor, windows.Resolve(100, Platform::Windows)),
               "Windows without a pointing device should wait for input before showing a fallback");
  windows.NoteInput(200);
  const auto windows_shape = windows.Resolve(200, Platform::Windows);
  ok &= Expect(windows_shape == Shape::default_cursor &&
                   !Presentation::SuppressCursor(normalized_cursor, windows_shape),
               "Windows without a pointing device must show its fallback arrow during input");

  normalized_cursor.render_mode = Mode::separate;
  normalized_cursor.visible = true;
  normalized_cursor.shape = Shape::default_cursor;
  Presentation mac;
  mac.Observe(normalized_cursor, 100);
  normalized_cursor.render_mode = Mode::hidden;
  normalized_cursor.visible = false;
  normalized_cursor.hidden_reason = Reason::system_hidden;
  mac.Observe(normalized_cursor, 200);
  const auto mac_shape = mac.Resolve(200, Platform::MacOS);
  ok &= Expect(mac_shape == Shape::default_cursor &&
                   !Presentation::SuppressCursor(normalized_cursor, mac_shape),
               "macOS hiding its cursor after typing must retain its local locator");

  const auto frame = crossdesk::ContainedVideoBounds(1280, 720, 1024, 768);
  if (!Expect(frame && frame->left == 160 && frame->right == 1120 &&
                  !frame->Normalize({1120, 360}) && !frame->Normalize({640, 720}),
              "normalization must exclude the right and bottom edges of the video")) {
    return 1;
  }
  crossdesk::PointerMotion motion;
  motion.Start({640, 360}, *frame);
  for (int i = 0; i < 4; ++i) motion.Move(0.25, 0.25, *frame, 50);
  ok &= Expect(motion.Position().x == 640.5f && motion.Position().y == 360.5f,
               "fractional raw movement must accumulate at low sensitivity");
  auto point = motion.Move(1000, 800, *frame, 50);
  ok &= Expect(frame->Contains(point) && point.x == frame->LastPoint().x &&
                   point.y == frame->LastPoint().y && motion.BeyondEdge() &&
                   !frame->Contains(motion.ProjectedPosition()),
               "relative capture must reach the last point of the entire video");
  point = motion.Move(-1, -1, *frame, 200);
  ok &= Expect(point.x < frame->LastPoint().x && point.y < frame->LastPoint().y &&
                   !motion.BeyondEdge(),
               "reversing at a clamped edge must respond immediately");
  motion.Start({1118, 360}, *frame);
  motion.Move(2, 0, *frame, 200);
  ok &= Expect(!motion.BeyondEdge(), "initial contact must not release capture");
  motion.Move(4, 0, *frame, 200);
  ok &= Expect(motion.BeyondEdge(), "continued outward motion must release capture");

  motion.Start({640, 360}, *frame);
  point = motion.Update({1279, 719}, *frame, 200);
  ok &= Expect(frame->Normalize(point) && point.x == frame->LastPoint().x &&
                   point.y == frame->LastPoint().y,
               "absolute fallback must clamp the adjusted hotspot inside the contained video");
  return ok ? 0 : 1;
}
