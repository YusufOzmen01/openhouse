// Serves the driver's live state and log to local viewers (lh/telemetry.hpp).
//
// The driver thread hands it snapshots and log lines; a thread of its own accepts
// clients and writes to them, so a slow or stuck viewer never stalls tracking (a
// client more than kMaxQueued behind is dropped).
#pragma once
#include <nlohmann/json.hpp>
#include <atomic>
#include <set>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/net.hpp"
#include "lh/log_level.hpp"
#include "runtime/driver_session.hpp"
#include "lh/telemetry.hpp"

namespace lh::openvr {

// The OpenXR helper sends only the headset and devices registered with its parent driver.
struct HeadposePeer {
  bool hello = false, modern = false;
  std::set<std::string> keys;

  bool Accept(const nlohmann::json& message, int parent) {
    if (!message.is_object() || !message.contains("type")) return false;
    const auto& type = message.at("type");
    if (!hello) {
      hello = type == "hello" && message.contains("name") && message.at("name") == "openhouse" &&
              message.contains("protocol") && message.at("protocol") == telemetry::kProtocolVersion &&
              message.contains("pid") && message.at("pid") == parent;
      return hello;
    }
    if (type == "state") {
      keys.clear();
      const auto settings = message.find("settings");
      if (settings == message.end() || !settings->is_object()) return true;
      const auto ids = settings->find("headposeSerials");
      modern |= ids != settings->end() || settings->contains("roleDetection") || settings->contains("trackerRoleSources");
      if (ids != settings->end() && ids->is_array()) {
        for (const auto& id : *ids)
          if (id.is_string() && id != "") keys.insert(id.dump() + ":");
      } else if (!modern && settings->contains("live") && settings->at("live") == true) {
        // Older protocol-1 parents advertise only their radio serials.
        const auto devices = message.find("devices");
        if (devices == message.end() || !devices->is_array()) return true;
        for (const auto& d : *devices) {
          if (!d.contains("connected") || d.at("connected") != true || !d.contains("enabled") || d.at("enabled") != true ||
              !d.contains("state") || !d.at("state").is_string() || d.at("state") == "disconnected" ||
              !d.contains("serial") || !d.at("serial").is_string()) continue;
          const auto& serial = d.at("serial").get_ref<const std::string&>();
          if (serial.size() == 12 && serial.starts_with("LHR-") && serial.find_first_not_of("0123456789ABCDEF", 4) == std::string::npos)
            keys.insert(d.at("serial").dump() + ":");
        }
      }
    }
    return type != "hello";
  }
};

struct RoomStatus {
  bool settled = false;
  unsigned long long epoch = 0;
  double settleSigma = 0;  // m: what a base needs to count as placed
  unsigned long long resets = 0;  // room resets this session
};

class TelemetryServer {
 public:
  TelemetryServer() = default;
  TelemetryServer(const TelemetryServer&) = delete;
  TelemetryServer& operator=(const TelemetryServer&) = delete;
  ~TelemetryServer() { Stop(); }

  // false (and *error) when the port can't be opened; the driver runs on without it.
  bool Start(int port, std::string host, std::string* error = nullptr);
  void Stop();
  bool Listening() const { return listener_ != net::kInvalid; }

  void Log(double time, LogLevel level, const std::string& serial, const std::string& text);
  void PublishState(double time, const SessionSnapshot& snapshot, const std::vector<DeviceUpdate>& updates,
                    const std::vector<Session::Receiver>& receivers, const RoomStatus& room,
                    const std::vector<DoormanRepeaterStatus>& doormanDongles,
                    const runtime::DriverSession& session);
  // The driver's settings as the overlay shows them: a JSON object, sent in every state.
  void SetSettings(const nlohmann::json& settings);

  // Commands from clients (openhouse-overlay): one JSON object per line,
  // {"type":"command","id":N,"cmd":"...", ...}. The driver takes them on its own thread
  // and answers each with Reply(): {"type":"reply","id":N,"ok":B,"error":"..."}.
  struct Command {
    uint64_t client = 0;
    std::string json;
  };
  std::vector<Command> TakeCommands();
  void Reply(uint64_t client, const std::string& json);

  static constexpr std::size_t kMaxPending = 256;        // commands not taken yet
  static constexpr std::size_t kBacklog = 2000;            // log lines a new client gets
  static constexpr std::size_t kMaxQueued = 8 << 20;       // bytes

 private:
  struct Client {
    net::Socket socket = net::kInvalid;
    std::string out;
    std::string in;  // a command line still arriving
    uint64_t id = 0;
  };
  static constexpr std::size_t kMaxCommand = 64 << 10;  // bytes: longer lines drop the client
  void Main();
  void Broadcast(const std::string& line);  // under mutex_

  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<Client> clients_;
  std::deque<std::string> backlog_;
  std::vector<Command> commands_;
  std::string settings_ = "{}";
  uint64_t nextClient_ = 1;
  net::Socket listener_ = net::kInvalid;
  std::string hello_;
  size_t backlogBytes_ = 0;
  std::thread thread_;
  std::atomic<bool> stop_{true};
};

}  // namespace lh::openvr
