// Settings and saved lists on disk. Chats use the same line format as the panel's SD card
// (src/core/chatlog.h) so a copy of that folder can be read here.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/model.h"

namespace store {

struct PiCfg {
  st::Settings s;
  std::string tz = "CST6CDT,M3.2.0,M11.1.0";
  std::string listen = "0.0.0.0";
  int port = 8787;
  std::string password;          // empty: no login
  std::string transport = "auto";  // auto | serial | ble
  std::string chatterScope = "all";  // all | radio | area
  int traceMin = 10;                 // map path lines fade after this many minutes; 0 keeps them
  int64_t traceClearAt = 0;          // map lines at or before this Pi clock (ms) stay hidden
  int64_t pktClearAt = 0;            // packet-log rows at or before this Pi clock stay hidden
  int64_t nodeClearAt = 0;           // node markers last heard at or before this stay hidden until heard again
  std::string serialDevice;      // empty: probe ACM devices
  std::string radioAddr;         // last BLE radio, AA:BB:CC:DD:EE:FF
  std::vector<std::pair<std::string, std::string>> myNodes, mentions;
  uint8_t groupMask = 0x1F;
  bool wxOn = false;
  std::string wxSource = "http";
  std::string wxLocation;
  std::string wxMqtt;
  std::string wxDb;
  std::string wxCall = "KA7KDX";
  std::string wxTemplate = "{call} WX {temp} {rh} {baro} {wind} R{rain}";
  std::string wxUnits = "us";
  std::string wxChannel = "#weather";
  int wxEvery = 15;
};

void setDir(const std::string &dir);
const std::string &dir();
bool load(PiCfg &c);
bool save(const PiCfg &c);
// Known stations, next to settings.json. Atomic replace. Returns how many were loaded.
int loadNodes(st::Model &model);
bool saveNodes(const st::Model &model);

std::string chatPath(const std::string &radioKey);
std::string readFile(const std::string &path);
bool appendFile(const std::string &path, const std::string &data);

}  // namespace store
