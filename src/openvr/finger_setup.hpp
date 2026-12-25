#pragma once
#include <future>
#include <memory>
#include "finger_profiles.hpp"
#include "hand_skeleton.hpp"

namespace lh::openvr {

// A mapping change or any failed free-hand submission invalidates the last captured frame.
struct FingerFrame {
  uint64_t sequence = 0;
  double time = -1;
  std::optional<FingerProfile> profile{};
  bool pending = false, reconnect = false, wantJoints = false;

  void SetProfile(std::optional<FingerProfile> next) {
    profile = next;
    pending = true;
    time = -1;
  }
  void Reset() {
    reconnect = true;
    time = -1;
  }
  // Activation may still be loading the skeleton. Apply changes only at submission.
  void Apply(HandSkeleton& hand, bool ready) {
    if (!pending && !reconnect) return;
    hand.SetProfile(ready ? profile : std::nullopt, reconnect);
    pending = reconnect = false;
  }

  void Submit(double now, bool captured, bool success) {
    wantJoints = false;
    if (!success) time = -1;
    else if (captured) { time = now; ++sequence; }
  }
  bool Fresh(double now) const { return time >= 0 && now >= time && now - time <= .25; }
};

// Driver thread only. The overlay can request transitions, never supply endpoints.
struct FingerSetup {
  using json = nlohmann::json;
  std::string serial;
  uint64_t client = 0, generation = 1;
  double renewed = 0, lastPreview = 0;
  FingerCalibration hold{};

  std::future<FingerSnapshot> write;
  std::shared_ptr<std::atomic_flag> claimed;
  std::string editing;
  uint64_t writer = 0;

  void Persist(const std::filesystem::path& path, FingerEdit edit, uint64_t sender) {
    claimed = std::make_shared<std::atomic_flag>();
    editing = edit.serial;
    writer = sender;
    write = std::async(std::launch::async, [path, edit, flag = claimed] {
      return ReadFingerProfiles(path, &edit, flag.get());
    });
  }

  void Discard(const FingerProfiles& profiles, FingerFrame* frame) {
    if (hold.preview && frame) frame->SetProfile(ProfileFor(profiles, serial));
    hold = {};
    ++generation;
  }

  void Cancel(runtime::FingerSource& source, const FingerProfiles& profiles, FingerFrame* frame) {
    if (write.valid()) claimed->test_and_set();
    source.SelectFingers({}, 0);
    Discard(profiles, frame);
    serial.clear();
    client = 0;
  }

  void Poll(runtime::FingerSource& source, double now, double clock, const FingerProfiles& profiles, FingerFrame& frame) {
    if (!client) return;
    if (hold.preview) {
      // Allow a brief handoff, but keepAlive cannot sustain a preview without free-hand output.
      if (frame.Fresh(now)) lastPreview = frame.time;
      if (now < lastPreview || now - lastPreview >= .5) return Cancel(source, profiles, &frame);
    }
    runtime::FingerBatch batch;
    if (clock < renewed || clock - renewed >= 3 || !source.TakeFingers(serial, batch) ||
        batch.overflow || now < hold.last) return Cancel(source, profiles, &frame);
    for (size_t i = 0; i < batch.count; ++i)
      if (!hold.Receive(batch.reports[i])) return Cancel(source, profiles, &frame);
    hold.Tick(now);
  }

  static const std::string* CommandSerial(const json& j) {
    auto it = j.find("serial");
    return it == j.end() ? nullptr : it->get_ptr<const std::string*>();
  }

  bool Command(const json& j, uint64_t sender, double now, double clock, bool enabled,
               runtime::FingerSource& source, const std::filesystem::path& path, const FingerProfiles& profiles,
               FingerFrame& frame, const runtime::FingerConnection& connection, bool active,
               const FingerOverridesBySerial& overrides = {}, std::string* error = nullptr) {
    auto reject = [&](const char* reason) { if (error) *error = reason; return false; };
    const auto* name = CommandSerial(j);
    if (!name || name->empty() || !j.contains("generation") || !j.at("generation").is_number_unsigned() ||
        j.at("generation") != generation || !j.contains("action")) return reject("Calibration state changed; refresh and retry.");
    const auto& id = *name;
    const auto& action = j.at("action");
    if (!sender) return reject("No calibration client.");
    if (!active && action != "reset") return reject("Controller is not active.");
    if (write.valid() && action != "keepAlive" && action != "cancel") return reject("Profile write in progress.");
    if (!connection.attached || source.Fingers(id) != connection) return reject("Controller attachment changed; reconnect and retry.");
    if (!client) {
      if (!j.contains("epoch") || !j.at("epoch").is_number_unsigned() || j.at("epoch") != connection.epoch) return reject("Controller attachment changed; refresh and retry.");
      if (action == "overrides" && active && connection.ready && j.contains("value")) {
        const auto next = ParseFingerOverrides(j.at("value"));
        if (!next) return reject("Invalid sensor overrides.");
        Persist(path, {id, {}, {}, FingerOverrideChange{OverridesFor(overrides, id), *next}}, sender);
        return true;
      } else if (action == "reset" && profiles.count(id)) {
        Persist(path, {id, profiles.at(id), {}}, sender);
        return true;
      } else if (action == "start") {
        if (!j.contains("workflow") || !j.at("workflow").is_number_integer() || j.at("workflow") != finger_calibration_protocol::kWorkflow)
          return reject("Driver and overlay calibration workflows do not match.");
        if (!enabled) return reject("Experimental finger tracking is disabled.");
        if (!frame.Fresh(now)) return reject("Free-hand skeleton frame is stale; retry with a live preview.");
        if (!source.SelectFingers(id, connection.epoch)) return reject("Raw finger reports are unavailable; reconnect the controller.");
        serial = id;
        hold.ignoreTriggerTouch = OverridesFor(overrides, id).ignoreTriggerTouch;
        client = sender;
        renewed = clock;
      } else return reject("Calibration action is not available.");
      ++generation;
      return true;
    }
    if (client != sender || serial != id || clock < renewed || clock - renewed >= 3) return reject("Calibration session is busy or expired.");
    if (action == "cancel") {
      if (write.valid() && claimed->test_and_set()) return false;
      Cancel(source, profiles, &frame);
      return true;
    }
    if (!enabled) return false;
    if (action == "keepAlive") { renewed = clock; return true; }
    if (!j.contains("step") || !j.at("step").is_number_unsigned()) return false;
    // A hold can finish while Start over is in flight. It still targets the same draft.
    if (action == "retry" && (j.at("step") == hold.step || (hold.step && j.at("step") == hold.step - 1))) {
      Discard(profiles, &frame);
      hold.ignoreTriggerTouch = OverridesFor(overrides, id).ignoreTriggerTouch;
      renewed = clock;
    } else if (j.at("step") != hold.step) return false;
    else if (action == "capture" && !hold.measuring && hold.step < hold.kVerified) {
      hold.Begin(now);
    } else if (action == "preview" && hold.step == hold.kVerified && !hold.preview) {
      frame.SetProfile(hold.candidate);
      frame.wantJoints = true;  // The previous telemetry request may already have been consumed.
      lastPreview = now;
      hold.preview = true;
    } else if (action == "save" && hold.preview && frame.Fresh(now)) {
      Persist(path, {serial, ProfileFor(profiles, serial), hold.candidate}, sender);
      renewed = clock;
    } else return false;
    return true;
  }

  json Status(const std::string& id, double now, bool saved, bool fileError, const FingerFrame& frame = {}) const {
    json status{{"saved", saved}, {"fileError", fileError}, {"workflow", finger_calibration_protocol::kWorkflow}, {"generation", generation}, {"busy", client != 0 || write.valid()}};
    if (id != serial || !client) return status;
    status["step"] = hold.step;
    status["preview"] = hold.preview && frame.Fresh(now);
    status["previewPending"] = hold.preview && !frame.Fresh(now);
    status["measuring"] = hold.measuring;
    status["count"] = hold.count;
    status["elapsed"] = hold.measuring ? std::clamp(now - hold.start, 0., 4.) : 0;
    status["error"] = hold.error;
    status["failedFinger"] = hold.failedFinger;
    status["neighbours"] = hold.neighbours;
    if (hold.haveRaw && now >= hold.rawTime && now - hold.rawTime <= .25) status["raw"] = hold.raw;
    return status;
  }
};

}  // namespace lh::openvr
