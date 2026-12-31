// SteamVR room compatibility: our rooms as SteamVR universes.
//
// SteamVR keeps Room Setup (the chaperone: standing origin, play area) per universe in
// chaperone_info.vrchap, and launches Room Setup when the universe a device reports has
// none ("calibration state 201"). Our own rooms' universes ("room-<unix time>") existed
// only in our room map, never in lighthousedb.json, and SteamVR asked for Room Setup on
// every start, even with the user's old SteamVR room set up for the same base stations.
//
// So, by default under SteamVR:
//  - a room that shares a base station with a SteamVR universe that has Room Setup done
//    (in chaperone_info.vrchap) uses that universe: its ID and its frame (RawAlignment),
//    and the old Room Setup keeps working;
//  - any other room of ours is written into lighthousedb.json as a universe of its own,
//    its bases in the host frame we report, so a Room Setup done on it has a universe
//    to belong to, and tools reading lighthousedb.json see where the bases are.
// Universes we write carry "openhouse": true: they're our rooms, never imported back as
// SteamVR's, and the only ones we ever rewrite. SteamVR's own universes are never changed.
#pragma once
#include <Eigen/Geometry>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace lh::openvr {

// Universe IDs with Room Setup in a chaperone_info.vrchap (empty when unreadable).
std::set<std::string> ChaperoneUniverses(const std::string& vrchapPath);

// lighthousedb.json text reduced to the universes in `keep` that we didn't write: what
// RawAlignment may align to. The base calibrations are kept whole.
std::string ForeignUniverses(const std::string& lighthousedb, const std::set<std::string>& keep);

struct UniverseBase {
  uint32_t serial = 0;
  Eigen::Isometry3d rawFromBase = Eigen::Isometry3d::Identity();
  double variance = 0;  // m^2
};

// Writes (or replaces) our universe `id` in the lighthousedb.json at `path`, keeping
// everything else in the file; saves `path`.openhouse-backup first if there is none yet.
// The file is replaced in one step (temp file + rename). Only bases in the file's own base_stations list are named,
// those SteamVR's driver has seen: with any other it rejects the whole file.
// `named`: how many of `bases` are listed. Nothing is written unless that is more than `moreThan`.
bool WriteUniverse(const std::string& path, const std::string& id, const std::vector<UniverseBase>& bases,
                   std::string* error, size_t* named = nullptr, size_t moreThan = 0);

// Writes our room's universe when it changes, at most every 30 s. While SteamVR doesn't list all of its bases, it
// looks again every 30 s, and writes once it lists more of them.
class UniverseWriter {
 public:
  bool Due(double now) const { return now - last_ >= 30; }
  // Whether Write would touch the file: it reads and writes it, so the driver has that done on another thread.
  bool Wants(double now, const std::string& key, size_t bases) const {
    return Due(now) && bases && !(key == key_ && written_ == bases);
  }
  // `key` stands for the room and its base poses: the same one again has nothing new. The number of bases written
  // now (0: the file was left alone; `error` says why if something failed).
  size_t Write(double now, const std::string& path, const std::string& id, const std::string& key,
               const std::vector<UniverseBase>& bases, std::string* error);

 private:
  std::string key_;
  size_t written_ = 0;   // of key_'s bases
  double last_ = -1e300;
};

// Takes the bases SteamVR's driver doesn't list out of the universes we wrote (older versions named them all), before
// it reads the file. How many it took out.
int RemoveUnlistedBases(const std::string& path, std::string* error);

// The universe the devices were last in (0: none saved), kept between sessions at `path`: reported from the
// start, before a base station is seen (StartUniverse in the driver).
uint64_t LoadLastUniverse(const std::string& path);
bool SaveLastUniverse(const std::string& path, uint64_t universe);

}  // namespace lh::openvr
