#pragma once

#include "openvr/pairing_mailbox.hpp"
#include <cstdio>
#include <cstring>
#include <deque>
#include <nlohmann/json.hpp>

namespace {
struct FakeMailbox : lh::openvr::IVRMailbox {
  int reads = 0;
  std::deque<std::string> inbox;
  std::vector<nlohmann::json> sent;
  int RegisterMailbox(const char*, uint64_t* handle, char* address, uint32_t size) override {
    *handle = 1;
    std::snprintf(address, size, "lighthouse_pairing/1");
    return 0;
  }
  int UndoRegisterMailbox(uint64_t) override { return 0; }
  int SendMessage(uint64_t, const char*, const char* message) override {
    sent.push_back(nlohmann::json::parse(message));
    return 0;
  }
  int ReadMessage(uint64_t, char* buffer, uint32_t size, uint32_t* needed) override {
    ++reads;
    *needed = 0;
    if (inbox.empty()) return 1;
    *needed = uint32_t(inbox.front().size() + 1);
    if (*needed > size) return 1;
    std::memcpy(buffer, inbox.front().c_str(), *needed);
    inbox.pop_front();
    return 0;
  }
  std::vector<std::string> Results() const {
    std::vector<std::string> results;
    for (const auto& m : sent)
      if (m.value("type", "") == "pairing_result") results.push_back(m.value("result", ""));
    return results;
  }
};
}  // namespace
