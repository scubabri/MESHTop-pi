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
  // FIRMWARE_VER_CODE. 9 is companion 1.10 (no path hash field). 10+ is 1.14 and reports pathHashMode.
  int fwCode = 9;
  std::string fwVersion = "v1.10.0";
  int pathHashMode = 0;       // 0/1/2 once the firmware is new enough to store it
  int autoaddConfig = 0x1F;   // overwrite oldest + all four types (CMD 58/59, fw 10+)
  int autoaddMaxHops = 2;     // 0 = no limit, 1 = direct, N = up to N-1 hops
  bool rejectPathHash = false;
  bool pending() const { return !out_.empty(); }
  bool take(std::vector<uint8_t> &frame);
  void tick();  // occasional incoming traffic
  // A handful of radio-heard frames so the demo has real RSSI to compare with the noise floor.
  void seedSignal();
  // 0: ack at once. 1: never ack. 2: ack once the 1-based attempt reaches dmAckFrom.
  int pathScript = 0;  // 0: answer with a route. 1: sent, then no path comes back
  int pathEstMs = 30000;
  int dmScript = 0;
  int lastChIdx = -1;   // channel index on the last CMD_SEND_CHANNEL_TXT_MSG
  int lastChLen = 0;
  std::vector<uint8_t> lastScope;  // last CMD_SET_FLOOD_SCOPE_KEY
  std::string defaultScopeName;
  uint8_t defaultScopeKey[16] = {};
  bool defaultScopeSet = false;
  int dmAckFrom = 2;
  int dmEstMs = 4000;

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
