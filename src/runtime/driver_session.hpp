#pragma once
#include "lh/session.hpp"

namespace lh::runtime {

// Keep the checked result private to the driver without changing Session's virtual interface.
class DriverSession : public Session {
 public:
  virtual bool FinishRecording() = 0;
  static std::unique_ptr<DriverSession> Create(const SessionOptions&);
};

}  // namespace lh::runtime
