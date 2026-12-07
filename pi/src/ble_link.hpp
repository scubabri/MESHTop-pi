// BlueZ central for a MeshCore companion (Nordic UART, the same service the phone app uses).
// Pairing uses the radio's PIN: this process registers a KeyboardOnly agent and answers RequestPasskey.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace blelink {

struct Event {
  enum Type { FRAME, STATUS, ADDR } type = STATUS;
  std::vector<uint8_t> data;
  std::string text;
  bool up = false;
};

void configure(bool on, uint32_t pin, const std::string &nameFilter, const std::string &savedAddr);
void write(const std::vector<uint8_t> &frame);
void forget();
bool poll(Event &e);

}  // namespace blelink
