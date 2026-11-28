// USB serial transport for a MeshCore companion (Companion Radio USB firmware).
// One thread reads the byte stream; frames are handed to the app thread. Writes are mutexed.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace seriallink {

struct Event {
  enum Type { FRAME, STATUS } type = STATUS;
  std::vector<uint8_t> data;
  std::string text;
  bool up = false;
};

void configure(bool on, const std::string &device);
void write(const std::vector<uint8_t> &frame);
bool poll(Event &e);
// Devices that look like a USB companion: ttyACM plus /dev/serial/by-id.
std::vector<std::string> candidates(const std::string &preferred);

}  // namespace seriallink
