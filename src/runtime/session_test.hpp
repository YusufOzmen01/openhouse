#pragma once

#include "lh/session.hpp"
#include "room_map.hpp"
#include "room_solver.hpp"

namespace lh::runtime {

// Exercise a stopped session without a transport or a solver thread.
struct SessionRoomTestAccess {
  static std::optional<double> LastData(Session& session, const DeviceId& id);
  static RoomMap& Map(Session& session);
  static KeyframeStore& Store(Session& session);
  static bool Due(Session& session);
  static void Apply(Session& session, const RoomSolveOutput& out);
};

}  // namespace lh::runtime
