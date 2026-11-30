// A MeshCore companion that speaks the real frame format, for demo mode and tests.
// Same replies the desktop simulator uses (sim/sim_main.cpp), aimed at a Heltec-shaped radio.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

class FakeRadio {
 public:
  void arm(std::function<int64_t()> now);
  void write(const std::vector<uint8_t> &frame);  // host -> radio; queues replies
  bool pending() const { return !out_.empty(); }
  bool take(std::vector<uint8_t> &frame);
  void tick();  // occasional incoming traffic

 private:
  std::function<int64_t()> now_ = [] { return (int64_t)0; };
  std::deque<std::vector<uint8_t>> out_;
  std::deque<std::vector<uint8_t>> pendingMsgs_;
  struct Slot {
    std::string name;
    uint8_t sec[16];
  };
  Slot slots_[8];
  int64_t lastMsg_ = 0;
  bool armed_ = false;
  int64_t now() const { return now_ ? now_() : 0; }
};
