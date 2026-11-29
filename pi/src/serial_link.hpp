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
// Lower rank is a better default: /dev/meshtop, then a Heltec-like by-id path, then any by-id, then ttyACM/ttyUSB.
int portRank(const std::string &path);
// Openable ports, best first. `preferred` stays first when it can be opened.
std::vector<std::string> candidates(const std::string &preferred);
// by-id names, /dev/meshtop, and ttyACM/ttyUSB that exist, best first. Does not require write access.
std::vector<std::string> listPorts();

}  // namespace seriallink
