// Weather beacon inputs. This file may open a socket (weewx HTTP or MQTT). It never touches the radio.
#pragma once
#include <cstdint>
#include <string>

#include "json.hpp"

namespace weather {

struct Cfg {
  bool on = false;
  std::string source = "http";  // http | file | mqtt | sqlite
  std::string location;         // http(s) URL or a JSON file path
  std::string mqtt;             // mqtt://[user:pass@]host[:port]/topic
  std::string db;               // weewx archive.sdb, read only
  std::string callsign = "KA7KDX";
  std::string templ = "{call} WX {temp} {rh} {baro} {wind} R{rain}";
  std::string units = "us";  // us | metric
  std::string channel = "#weather";
  int everyMin = 15;
};

void setCfg(const Cfg &c);
void requestSend();
void tick(int64_t nowMs);
// A line is due and the observation is fresh. False if stale, empty, or not yet time.
bool takeSend(int64_t nowMs, std::string &channel, std::string &line);
void noteResult(bool ok, const std::string &text);
Json statusJson(int64_t nowMs);

// Test hooks.
bool parseObservation(const std::string &body, int64_t nowMs);
std::string formatLine();
bool observationFresh(int64_t nowMs);

}  // namespace weather
