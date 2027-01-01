#pragma once

#include "lh/session.hpp"
#include "room_map.hpp"
#include "room_solver.hpp"

namespace lh::runtime {

// Inject solver results into a stopped session without a transport or a solver thread.
struct SessionRoomTestAccess {
  static RoomMap& Map(Session& session);
  static KeyframeStore& Store(Session& session);
  static bool Due(Session& session);
  static void Apply(Session& session, const RoomSolveOutput& out);
};

}  // namespace lh::runtime
