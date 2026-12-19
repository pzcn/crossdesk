#include <chrono>
#include <iostream>
#include <limits>

#include "features/devices/native_touchpad_session.h"
#include "features/input/remote_input_dispatcher.h"
#include "features/input/touchpad_sender.h"

using namespace crossdesk;
using namespace std::chrono_literals;

namespace {
struct Device final : MouseController {
  int Init(std::vector<DisplayInfo>) override { return 0; }
  int Destroy() override { return 0; }
  int SendMouseCommand(RemoteAction, int, uint64_t) override { return -1; }
  unsigned ReleasePressedButtons(unsigned mask) override { return mask; }
  bool InjectTouchpad(const std::vector<TouchContact>& contacts, uint32_t ms) override {
    samples.push_back(contacts);
    elapsed.push_back(ms);
    return !fail;
  }
  void CancelTouchpad() override { ++cancelled; }
  bool fail = false;
  int cancelled = 0;
  std::vector<std::vector<TouchContact>> samples;
  std::vector<uint32_t> elapsed;
};
}  // namespace

#define CHECK(test) do { if (!(test)) { std::cerr << __LINE__ << ": " #test "\n"; return 1; } } while (0)

int main() {
  std::vector<RemoteAction> sent;
  bool writable = true;
  TouchpadSender sender([&](const RemoteAction& frame) {
    RemoteAction decoded{};
    if (!writable || !decoded.from_json(frame.to_json())) return false;
    sent.push_back(decoded);
    return true;
  });
  std::vector<TouchContact> fingers{{0, TouchPhase::down, .25f, .4f},
                                    {1, TouchPhase::down, .75f, .4f}};
  sender.Sample({fingers.front()}, 0);
  CHECK(sent.empty());
  sender.Sample(fingers, UINT32_MAX - 3);
  CHECK(sent.size() == 1 && sent.front().type == ControlType::touchpad_frame);
  CHECK(sender.ConsumeScroll(true, true, true, false));
  CHECK(!sender.ConsumeScroll(false, true, false, false));
  CHECK(!sender.ConsumeScroll(true, false, false, false));
  fingers[0].x += .05f;
  fingers[1].x -= .05f;
  fingers[0].y += .0005f;
  fingers[1].y += .0005f;
  sender.Sample(fingers, 4);
  sender.Refresh(103);
  CHECK(sent.size() == 2);
  sender.Refresh(104);
  sender.End(112);
  CHECK(sent.size() == 4 && !sender.Active());
  CHECK(sender.ConsumeScroll(true, false, false, true));
  CHECK(!sender.ConsumeScroll(true, true, true, false));
  writable = false;
  sender.Sample(fingers, 120);
  CHECK(!sender.ConsumeScroll(true, true, false, false) && !sender.Active());
  writable = true;
  sender.Sample(fingers, 126);
  sender.Cancel();
  CHECK(sent.size() == 6 && sent.back().contacts.empty());

  Device device;
  NativeTouchpadSession session;
  const auto now = NativeTouchpadSession::Clock::now();
  CHECK(session.Apply(device, "a", sent[1]) == InputOutcome::ignored);
  CHECK(session.Apply(device, "a", sent[0]) == InputOutcome::applied);
  CHECK(session.Apply(device, "b", sent[0]) == InputOutcome::ignored);
  CHECK(session.Apply(device, "b", sent.back()) == InputOutcome::ignored);
  CHECK(session.Apply(device, "a", sent[1]) == InputOutcome::applied);
  CHECK(device.elapsed.back() == 8 && device.samples.back()[0].x == fingers[0].x &&
        device.samples.back()[1].y == fingers[1].y);
  CHECK(session.Apply(device, "a", sent[2]) == InputOutcome::applied);
  auto delayed = sent[1];
  delayed.touchpad_ms = sent[2].touchpad_ms - 1;
  CHECK(session.Apply(device, "a", delayed) == InputOutcome::applied);
  CHECK(device.elapsed.back() == 1);
  CHECK(session.Apply(device, "a", sent[3]) == InputOutcome::applied);
  CHECK(device.samples.back()[0].phase == TouchPhase::up);
  CHECK(session.Apply(device, "b", sent[4], now) == InputOutcome::applied);
  session.Expire(&device, now + 1s);
  CHECK(!device.cancelled);
  session.Expire(&device, now + 2s);
  CHECK(device.cancelled == 1);
  device.fail = true;
  CHECK(session.Apply(device, "b", sent[4]) == InputOutcome::failed);
  CHECK(device.cancelled == 2);
  device.fail = false;

  // The reliable cursor position must precede the gesture and defeat a
  // delayed hover on the other channel.
  std::vector<ControlType> order;
  RemoteInputDispatcher dispatcher(
      [&](const auto& id, const auto& frame) {
        order.push_back(frame.type);
        if (frame.type == ControlType::mouse) return InputOutcome::applied;
        return session.Apply(device, id, frame);
      },
      [&](const auto& id) { session.Cancel(&device, id); return InputOutcome::applied; });
  dispatcher.Connect("a");
  RemoteAction position{};
  position.type = ControlType::mouse;
  position.m = {};
  position.m.flag = MouseFlag::move;
  position.pointer_sequence = 2;
  CHECK(dispatcher.Push("a", position) == RemoteInputDispatcher::Result::queued);
  CHECK(dispatcher.Push("a", sent[0]) == RemoteInputDispatcher::Result::queued);
  position.pointer_sequence = 1;
  CHECK(dispatcher.Push("a", position) == RemoteInputDispatcher::Result::rejected);
  dispatcher.WaitIdle();
  CHECK(order.size() == 2 && order[0] == ControlType::mouse && order[1] == ControlType::touchpad_frame);
  CHECK(device.samples.back().front().phase == TouchPhase::down);
  dispatcher.Disconnect("a");
  dispatcher.WaitIdle();
  CHECK(device.cancelled == 3);

  RemoteAction invalid{};
  for (const auto* body : {
      R"({"type":24,"sample_ms":-1,"contacts":[]})",
      R"({"type":24,"sample_ms":4294967296,"contacts":[]})",
      R"({"type":24,"sample_ms":0,"contacts":[[0,0,0,1]]})",
      R"({"type":24,"sample_ms":0,"contacts":[[0,0,0,1],[0,0,1,1]]})",
      R"({"type":24,"sample_ms":0,"contacts":[[0,0,0,1],[1,2,1,1]]})",
      R"({"type":24,"sample_ms":0,"contacts":[[0,0,0,1],[1,0,1,2]]})",
      R"({"type":24,"sample_ms":0,"contacts":[[0,0,0,0],[1,0,0,0],[2,0,0,0],[3,0,0,0],[4,0,0,0],[5,0,0,0]]})"})
    CHECK(!invalid.from_json(body));
  auto bad = sent[0];
  bad.contacts.front().x = std::numeric_limits<float>::quiet_NaN();
  CHECK(bad.to_json().empty());
  bad = sent[0];
  bad.contacts.front().pen = PenSample{};
  CHECK(bad.to_json().empty());
  return 0;
}
