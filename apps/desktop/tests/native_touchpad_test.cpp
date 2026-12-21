#include <chrono>
#include <cmath>
#include <future>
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

  const auto span = [](const RemoteAction& frame) {
    return frame.contacts[1].x - frame.contacts[0].x;
  };
  const auto close = [](double a, double b) { return std::abs(a - b) < 1e-5; };

  // Raw movement wins, including asymmetric pinch + pan. A recognized
  // gesture can end before the fingers lift, with raw motion still to come.
  sent.clear();
  sender.Sample(fingers, 200);
  CHECK(sender.Magnify(TouchPhase::down, .2, 201));
  for (int i = 1; i <= 10; ++i) {
    fingers[0].x -= .01f;
    fingers[1].y += .02f;
    const uint32_t ms = 200 + 10 * i;
    CHECK(sender.Magnify(TouchPhase::move, .15, ms));
    sender.Sample(fingers, ms);
    CHECK(!sender.Magnifying() && sent.size() == static_cast<size_t>(i + 1));
    CHECK(sent.back().contacts[0].x == fingers[0].x &&
          sent.back().contacts[1].y == fingers[1].y && sent.back().touchpad_ms == ms);
    CHECK(sender.ConsumeScroll(true, true, false, false, ms));
  }
  CHECK(sender.Magnify(TouchPhase::up, .3, 301));
  CHECK(sender.Active() && sent.size() == 11);
  sender.Sample(fingers, 310);
  sender.End(320);
  CHECK(sent.size() == 13 && sent.back().contacts[0].phase == TouchPhase::up);

  // Block the worker on down. All buffered touchpad moves must still reach
  // the injector in order, with the original sample intervals and geometry.
  {
    Device host;
    NativeTouchpadSession receiver;
    std::promise<void> resume;
    auto gate = resume.get_future().share();
    RemoteInputDispatcher queued(
        [&](const auto& id, const auto& frame) {
          gate.wait();
          return receiver.Apply(host, id, frame);
        },
        [&](const auto& id) { receiver.Cancel(&host, id); return InputOutcome::applied; });
    queued.Connect("mac");
    bool accepted = true;
    for (const auto& frame : sent)
      if (queued.Push("mac", frame) != RemoteInputDispatcher::Result::queued) accepted = false;
    resume.set_value();
    queued.WaitIdle();
    CHECK(accepted && host.samples.size() == sent.size());
    for (size_t i = 0; i < sent.size(); ++i) {
      CHECK(host.elapsed[i] == (i ? 10u : 1u));
      CHECK(host.samples[i][0].x == sent[i].contacts[0].x);
      CHECK(host.samples[i][1].y == sent[i].contacts[1].y);
    }
  }

  // AppKit can deliver magnification first, even across a clock wrap.
  sent.clear();
  CHECK(sender.Magnify(TouchPhase::down, .15, UINT32_MAX - 8));
  sender.Refresh(0);
  CHECK(sent.empty());
  sender.Sample(fingers, 1);
  fingers[1].x += .04f;
  sender.Sample(fingers, 6);
  CHECK(sender.Magnify(TouchPhase::move, .25, 7));
  CHECK(sender.Magnify(TouchPhase::cancel, 0, 9));
  CHECK(sender.Active() && !sender.Magnifying() && sent.size() == 2);
  sender.End(10);
  CHECK(sent.size() == 3 && sent[2].contacts[1].x == fingers[1].x);

  // Preserve all contacts in larger gestures. Magnify cannot replace them.
  for (int count = 3; count <= kMaxTouchpadContacts; ++count) {
    auto group = fingers;
    for (int i = 2; i < count; ++i) group.push_back({i, TouchPhase::down, i * .1f, .1f});
    sent.clear();
    sender.Sample(group, 11);
    CHECK(!sender.Magnify(TouchPhase::down, .1, 12));
    group.back().y = .9f;
    sender.Sample(group, 13);
    sender.End(14);
    CHECK(sent.size() == 3 && sent[1].contacts.size() == group.size());
    CHECK(sent[1].contacts.back().y == .9f);
    for (const auto& frame : sent) CHECK(session.Apply(device, "mac", frame) == InputOutcome::applied);
  }

  // Magnify-only delivery: give a late raw pair a chance, then replay
  // the accumulated deltas exactly once around a stable midpoint.
  sent.clear();
  CHECK(!sender.Magnify(TouchPhase::move, .1, 190));
  CHECK(sender.Magnify(TouchPhase::down, .05, 200));
  CHECK(sender.Magnify(TouchPhase::move, .25, 210));
  sender.Refresh(247);
  CHECK(sent.empty());
  sender.Refresh(248);
  CHECK(sender.Magnifying() && sent.size() == 2);
  CHECK(sent[0].contacts[0].phase == TouchPhase::down);
  CHECK(close(span(sent[1]), span(sent[0]) * 1.30));
  sender.Sample(fingers, 255);
  CHECK(sent.size() == 2);
  sender.Refresh(348);
  CHECK(sender.Magnifying() && close(span(sent.back()), span(sent[0]) * 1.30));
  CHECK(sender.Magnify(TouchPhase::move, -.5, 350));
  CHECK(close(span(sent.back()), span(sent[0]) * .80));
  CHECK(sender.Magnify(TouchPhase::up, -.1, 360));
  CHECK(!sender.Active() && !sender.Magnifying());
  CHECK(sent.back().contacts[0].phase == TouchPhase::up);
  CHECK(close(span(sent.back()), span(sent[0]) * .70));
  CHECK(!sender.ConsumeScroll(true, true, true, false));
  for (const auto& frame : sent) {
    CHECK(session.Apply(device, "mac", frame) == InputOutcome::applied);
    const auto& pair = device.samples.back();
    CHECK(pair.size() == 2 && pair[0].id == 0 && pair[1].id == 1);
    CHECK(close(pair[0].x + pair[1].x, 1) && pair[0].y == .5f && pair[1].y == .5f);
  }

  // An initial pair without motion must not block the old pinch fallback.
  sent.clear();
  auto pair = fingers;
  pair[0].x = .125f;
  pair[0].y = .25f;
  pair[1].x = .625f;
  pair[1].y = .75f;
  sender.Sample(pair, 400);
  CHECK(sender.Magnify(TouchPhase::down, 0, 401));
  sender.Sample(pair, 430);  // Stationary touches don't count as motion.
  CHECK(sender.Magnify(TouchPhase::move, 10, 450));
  CHECK(sender.Magnifying() && sent.size() == 3 && sent.back().contacts[0].phase == TouchPhase::move);
  CHECK(close(sent.back().contacts[0].x, 0) && close(sent.back().contacts[1].x, .75));
  CHECK(close(sent.back().contacts[0].y + sent.back().contacts[1].y, 1));
  CHECK(sender.Magnify(TouchPhase::move, -10, 460));
  CHECK(span(sent.back()) > 0 && span(sent.back()) < span(sent.front()));
  CHECK(sender.Magnify(TouchPhase::cancel, 0, 470));
  CHECK(!sender.Active() && !sender.Magnifying() && sent.back().contacts.empty());
  CHECK(!sender.Magnify(TouchPhase::move, .2, 480));
  CHECK(!sender.ConsumeScroll(true, true, false, false));

  // A quick lift can precede the last recognized event. No extra pair.
  sent.clear();
  sender.Sample(fingers, 500);
  CHECK(sender.Magnify(TouchPhase::down, .1, 501));
  sender.End(520);
  CHECK(!sender.Magnify(TouchPhase::up, .1, 521));
  CHECK(sent.size() == 3 && close(span(sent[1]), span(sent[0]) * 1.1));
  CHECK(!sender.Active());
  CHECK(sender.Magnify(TouchPhase::down, 0, 530));
  CHECK(sender.Magnify(TouchPhase::up, -.1, 540));
  CHECK(sent.size() == 6 && close(span(sent[4]), span(sent[3]) * .9));

  // A stalled raw stream releases the wheel path. Keepalives are not motion.
  sender.Sample(fingers, 600);
  CHECK(sender.ConsumeScroll(true, true, true, false, 601));
  sender.Refresh(700);
  CHECK(!sender.ConsumeScroll(true, true, false, false, 701));
  CHECK(!sender.Active() && sent.back().contacts.empty());
  CHECK(!sender.ConsumeScroll(true, false, false, true));

  // Pausing a healthy pinch does not hand it to the fallback. If the raw
  // stream then stops, resume from its last pair with only uncovered deltas.
  sent.clear();
  sender.Sample(fingers, 100);
  CHECK(sender.Magnify(TouchPhase::down, .1, 101));
  fingers[0].x -= .01f;
  sender.Sample(fingers, 102);
  CHECK(sender.Magnify(TouchPhase::move, .12, 103));
  sender.Refresh(400);
  CHECK(sender.Magnify(TouchPhase::move, .2, 600));
  CHECK(!sender.Magnifying());
  fingers[0].x -= .01f;
  sender.Sample(fingers, 601);
  const auto last_raw_span = span(sent.back());
  CHECK(sender.Magnify(TouchPhase::move, .1, 610));
  CHECK(sender.Magnify(TouchPhase::move, .1, 635));
  CHECK(sender.Magnify(TouchPhase::move, .1, 650));
  CHECK(sender.Magnifying() && close(span(sent.back()), 1.3 * last_raw_span));
  CHECK(sender.Magnify(TouchPhase::up, 0, 660));
  CHECK(sent.size() == 6 && !sender.Active());

  CHECK(sender.Magnify(TouchPhase::down, .1, 710));
  writable = false;
  CHECK(!sender.Magnify(TouchPhase::move, .1, 760));
  CHECK(!sender.Magnifying() && !sender.ConsumeScroll(true, true, true, false));
  writable = true;
  CHECK(sender.Magnify(TouchPhase::down, .1, 800));
  sender.Refresh(850);
  writable = false;
  CHECK(!sender.Magnify(TouchPhase::move, .1, 860));
  CHECK(!sender.Magnifying() && !sender.Active());
  writable = true;
  CHECK(sender.Magnify(TouchPhase::down, .1, 900));
  sender.Cancel();  // Window lost focus during the grace period.
  const auto before = sent.size();
  sender.Refresh(1000);
  CHECK(!sender.Magnify(TouchPhase::up, .1, 1010) && sent.size() == before);
  return 0;
}
