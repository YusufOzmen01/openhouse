#pragma once
#include "lh/session.hpp"
#include <functional>
#include <optional>
#include <nlohmann/json.hpp>

namespace lh::runtime {

// The driver owns device edits and supplies the same baseline it uses for other preferences.
class DriverSession : public Session {
 public:
  using SettingsReader = std::function<std::optional<nlohmann::json>(const std::string&)>;
  struct Preferences { bool imuDisabled, holdCovered; };
  virtual Preferences DevicePreferences(const std::string& serial) const = 0;
  virtual bool FinishRecording() = 0;
  static std::unique_ptr<DriverSession> Create(const SessionOptions&, SettingsReader);
  std::function<void()> onPreinitForTest;
};

}  // namespace lh::runtime
