// SteamVR's two files that decide which lighthouse driver it runs once openhouse is a driver of
// its own ("openhouse", platform.hpp) beside SteamVR's:
//   openvrpaths.vrpath   "external_drivers": the driver folders SteamVR loads besides those in its
//                        own folder; what `vrpathreg adddriver` and `removedriver` edit.
//   steamvr.vrsettings   "driver_<name>": {"enable", "blocked_by_safe_mode"}: SteamVR's switch for
//                        every driver, its own lighthouse driver included (Settings > Startup /
//                        Shutdown > Manage Add-Ons), read once when SteamVR starts.
// Text in, text out: the installer, the overlay's session check, the driver and the tests share
// this one reading of them, and whoever calls reads and writes the files.
#pragma once
#include <nlohmann/json.hpp>

#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "platform/platform.hpp"

namespace lh::steamvr {

inline constexpr const char* kStockSection = "driver_lighthouse";
inline std::string OwnSection() { return std::string("driver_") + lh::platform::kRegisteredDriverName; }

// One folder spelled two ways compares equal: either separator and any letter case on Windows,
// a separator at the end or not.
inline std::string FolderKey(std::string folder) {
#ifdef _WIN32
  for (char& c : folder) {
    if (c == '\\') c = '/';
    else if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  }
#endif
  while (folder.size() > 1 && folder.back() == '/') folder.pop_back();
  return folder;
}

inline bool Blank(const std::string& text) { return text.find_first_not_of(" \t\r\n") == std::string::npos; }

// A file as text; false when it can't be read (missing, held by another program, or named by a
// path that isn't UTF-8, which no filesystem path can be made of).
inline bool ReadText(const std::string& file, std::string* out) {
  try {
    std::ifstream in(lh::platform::FsPath(file), std::ios::binary);
    if (!in) return false;
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
  } catch (const std::exception&) {
    return false;
  }
}
// Whether there is such a file at all (one that is there and can't be read is another matter than
// none).
inline bool Exists(const std::string& file) {
  try {
    std::error_code ec;
    return std::filesystem::exists(lh::platform::FsPath(file), ec);
  } catch (const std::exception&) {
    return false;
  }
}

// Bytes that aren't UTF-8 carried through the JSON library. Windows' vrpathreg stores a folder
// name in the system's code page, not UTF-8 ("C:\Users\Иван" comes out as four bytes no JSON
// reader accepts), and one such entry of another driver would keep these files from being read
// or edited at all. Guard() turns each such byte into a private-use character (U+F780..U+F7FF),
// Unguard() turns those back into the bytes they were. Text that already has those characters
// is left as it is (and then reads as broken, as before).
inline size_t Utf8Length(const std::string& text, size_t i) {
  const auto at = [&](size_t k) { return k < text.size() ? static_cast<unsigned char>(text[k]) : 0u; };
  const auto tail = [&](size_t k, unsigned low = 0x80, unsigned high = 0xBF) { return at(k) >= low && at(k) <= high; };
  const unsigned c = at(i);
  if (c < 0x80) return 1;
  if (c >= 0xC2 && c <= 0xDF) return tail(i + 1) ? 2 : 0;
  if (c == 0xE0) return tail(i + 1, 0xA0) && tail(i + 2) ? 3 : 0;
  if (c == 0xED) return tail(i + 1, 0x80, 0x9F) && tail(i + 2) ? 3 : 0;
  if (c >= 0xE1 && c <= 0xEF) return tail(i + 1) && tail(i + 2) ? 3 : 0;
  if (c == 0xF0) return tail(i + 1, 0x90) && tail(i + 2) && tail(i + 3) ? 4 : 0;
  if (c >= 0xF1 && c <= 0xF3) return tail(i + 1) && tail(i + 2) && tail(i + 3) ? 4 : 0;
  if (c == 0xF4) return tail(i + 1, 0x80, 0x8F) && tail(i + 2) && tail(i + 3) ? 4 : 0;
  return 0;
}
inline bool IsGuard(const std::string& text, size_t i) {
  return i + 2 < text.size() && static_cast<unsigned char>(text[i]) == 0xEF &&
         (static_cast<unsigned char>(text[i + 1]) & 0xFE) == 0x9E && (static_cast<unsigned char>(text[i + 2]) & 0xC0) == 0x80;
}
inline std::string Guard(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  bool guarded = false;
  for (size_t i = 0; i < text.size();) {
    if (IsGuard(text, i)) return text;   // its own use of those characters: nothing we can tell apart
    const size_t n = Utf8Length(text, i);
    if (n) {
      out.append(text, i, n);
      i += n;
      continue;
    }
    const unsigned c = static_cast<unsigned char>(text[i++]);   // 0x80..0xFF
    out += char(0xEF);
    out += char(0x9C | (c >> 6));
    out += char(0x80 | (c & 0x3F));
    guarded = true;
  }
  return guarded ? out : text;
}
inline std::string Unguard(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (!IsGuard(text, i)) { out += text[i]; continue; }
    out += char(((static_cast<unsigned char>(text[i + 1]) & 0x03) << 6) | (static_cast<unsigned char>(text[i + 2]) & 0x3F));
    i += 2;
  }
  return out;
}
// A file's text as JSON, and JSON back as that file's text: bytes that aren't UTF-8 survive.
struct Parsed {
  nlohmann::json json;
  bool guarded = false;   // Guard() changed the text: what's written back goes through Unguard()
};
inline Parsed Parse(const std::string& text) {
  Parsed p;
  const std::string safe = Guard(text);
  p.guarded = safe != text;
  p.json = nlohmann::json::parse(safe, nullptr, false, true);
  return p;
}
inline std::string Text(const nlohmann::json& value, bool guarded) {
  const std::string s = value.is_string() ? value.get<std::string>() : std::string();
  return guarded ? Unguard(s) : s;
}

// Written as SteamVR writes these files: Windows line ends when the text it replaces had them
// (a new file on Windows too), and a line break at the end. Nothing for a value JSON can't hold
// (a string that isn't UTF-8): the file is then left as it is.
inline std::optional<std::string> Dump(const Parsed& p, int indent, char with, const std::string& replaces) {
  std::string text;
  try {
    text = p.json.dump(indent, with);
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
  if (p.guarded) text = Unguard(text);
  text += '\n';
#ifdef _WIN32
  const bool windowsLines = Blank(replaces) || replaces.find("\r\n") != std::string::npos;
#else
  const bool windowsLines = replaces.find("\r\n") != std::string::npos;
#endif
  if (!windowsLines) return text;
  std::string out;
  out.reserve(text.size() + text.size() / 16);
  for (const char c : text) {
    if (c == '\n') out += '\r';
    out += c;
  }
  return out;
}

// ---- openvrpaths.vrpath ----

// The driver folders SteamVR loads besides its own. Nothing when the text isn't the object SteamVR
// writes (a file caught half written, say), which is not the same as none listed.
inline std::optional<std::vector<std::string>> ReadExternalDrivers(const std::string& vrpaths) {
  const Parsed p = Parse(vrpaths);
  if (!p.json.is_object()) return std::nullopt;
  std::vector<std::string> out;
  const auto list = p.json.find("external_drivers");
  if (list == p.json.end() || !list->is_array()) return out;   // null when SteamVR has none
  for (const auto& e : *list)
    if (e.is_string()) out.push_back(Text(e, p.guarded));
  return out;
}
inline std::vector<std::string> ExternalDrivers(const std::string& vrpaths) {
  return ReadExternalDrivers(vrpaths).value_or(std::vector<std::string>{});
}

inline bool HasExternalDriver(const std::string& vrpaths, const std::string& folder) {
  for (const auto& d : ExternalDrivers(vrpaths))
    if (FolderKey(d) == FolderKey(folder)) return true;
  return false;
}

// The file's text with `folder` in external_drivers (once, at the end) or out of it: what
// vrpathreg does, for when it can't be run. Every other entry stays. Nothing when the text isn't
// the object SteamVR writes.
inline std::optional<std::string> WithExternalDriver(const std::string& vrpaths, const std::string& folder, bool present) {
  Parsed p = Parse(vrpaths);
  if (!p.json.is_object()) return std::nullopt;
  nlohmann::json kept = nlohmann::json::array();
  if (const auto list = p.json.find("external_drivers"); list != p.json.end() && list->is_array())
    for (const auto& e : *list)
      if (!e.is_string() || FolderKey(Text(e, p.guarded)) != FolderKey(folder)) kept.push_back(e);
  if (present) kept.push_back(folder);
  p.json["external_drivers"] = std::move(kept);
  return Dump(p, 1, '\t', vrpaths);
}

// The "name" of the driver in a folder (its driver.vrdrivermanifest), "" when there's none.
inline std::string DriverNameIn(const std::string& folder) {
  std::string text;
  if (!ReadText(folder + "/driver.vrdrivermanifest", &text)) return {};
  const Parsed p = Parse(text);
  if (!p.json.is_object()) return {};
  const auto name = p.json.find("name");
  return name != p.json.end() ? Text(*name, p.guarded) : std::string();
}

// ---- steamvr.vrsettings ----

// The folder SteamVR keeps its settings file in, where SteamVR itself says: VR_CONFIG_PATH (its own
// override), else the first "config" of openvrpaths.vrpath. "" when neither says. The installer,
// the overlay and the driver all ask here, so that they mean the same file: one that reads
// openvrpaths.vrpath another way gives up on it where this doesn't (bytes that aren't UTF-8, above),
// and then switches SteamVR's drivers in a file SteamVR never reads.
inline std::string ListedConfigDirectory() {
  if (auto dir = lh::platform::Env("VR_CONFIG_PATH"); !dir.empty()) return dir;
  std::string paths;
  if (!ReadText(lh::platform::OpenVRPathsFile(), &paths)) return {};
  const Parsed p = Parse(paths);
  if (p.json.is_object()) {
    const auto list = p.json.find("config");
    if (list != p.json.end() && list->is_array())
      for (const auto& e : *list)
        if (e.is_string())
          if (std::string dir = Text(e, p.guarded); !dir.empty()) return dir;
    return {};
  }
  // Not the object SteamVR writes (caught half written): what can still be made out of it.
  for (const auto& dir : lh::platform::JsonStringList(paths, "config"))
    if (!dir.empty()) return dir;
  return {};
}
// That folder, Steam's own "config" when SteamVR doesn't say.
inline std::string ConfigDirectory() {
  if (auto dir = ListedConfigDirectory(); !dir.empty()) return dir;
  return lh::platform::SteamRoot() + "/config";
}
inline std::string SettingsFile() { return ConfigDirectory() + "/steamvr.vrsettings"; }

struct DriverSwitches {
  bool stock = true;       // SteamVR's own lighthouse driver is on (driver_lighthouse.enable isn't false)
  bool openhouse = true;   // the driver "openhouse" isn't turned off (driver_openhouse.enable)
  bool blocked = false;    // SteamVR's safe mode blocked it after a crash at start (blocked_by_safe_mode)
  // SteamVR runs lighthouse devices with openhouse's driver, given that it is registered.
  bool OpenhouseInUse() const { return !stock && openhouse && !blocked; }
};

// From the settings' text; "" (no file yet) is everything as SteamVR defaults it. Nothing when the
// text isn't the object SteamVR writes, such as a file caught half written.
inline std::optional<DriverSwitches> ReadDriverSwitches(const std::string& settings) {
  DriverSwitches s;
  if (Blank(settings)) return s;
  const Parsed p = Parse(settings);
  const nlohmann::json& j = p.json;
  if (!j.is_object()) return std::nullopt;
  const auto flag = [&j](const std::string& section, const char* key, bool fallback) {
    const auto in = j.find(section);
    if (in == j.end() || !in->is_object()) return fallback;
    const auto value = in->find(key);
    if (value == in->end()) return fallback;
    if (value->is_boolean()) return value->get<bool>();
    if (value->is_number()) return value->get<double>() != 0;   // as SteamVR reads a number there
    return fallback;
  };
  s.stock = flag(kStockSection, "enable", true);
  s.openhouse = flag(OwnSection(), "enable", true);
  s.blocked = flag(OwnSection(), "blocked_by_safe_mode", false);
  return s;
}

// The settings' text with SteamVR's own lighthouse driver off and openhouse's on (`openhouse`), or
// with both back as SteamVR defaults them, its own on. Only those keys change, a section left
// empty goes, and text that needs no change comes back as it is. Nothing when the text isn't the
// object SteamVR writes.
inline std::optional<std::string> WithDriverSwitches(const std::string& settings, bool openhouse) {
  Parsed p;
  p.json = nlohmann::json::object();
  if (!Blank(settings)) {
    p = Parse(settings);
    if (!p.json.is_object()) return std::nullopt;
  }
  nlohmann::json& j = p.json;
  const std::string own = OwnSection();
  for (const std::string& section : {std::string(kStockSection), own})
    if (j.contains(section) && !j[section].is_object()) return std::nullopt;
  const nlohmann::json before = j;
  if (openhouse) {
    j[kStockSection]["enable"] = false;
  } else if (j.contains(kStockSection)) {
    // An "enable": true someone wrote there stays: it says the same as no key.
    if (const auto e = j[kStockSection].find("enable"); e != j[kStockSection].end() && *e != true) j[kStockSection].erase(e);
  }
  // openhouse's own two: on and not blocked are what its default.vrsettings says without them.
  // Turning it on takes out only what says otherwise; going back takes out both.
  if (j.contains(own)) {
    nlohmann::json& section = j[own];
    if (const auto e = section.find("enable"); e != section.end() && (!openhouse || *e != true)) section.erase(e);
    if (const auto b = section.find("blocked_by_safe_mode"); b != section.end() && (!openhouse || *b != false)) section.erase(b);
  }
  for (const std::string& section : {std::string(kStockSection), own})
    if (j.contains(section) && j[section].empty()) j.erase(section);
  if (j == before) return settings;
  return Dump(p, 3, ' ', settings);
}

}  // namespace lh::steamvr
