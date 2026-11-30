// Read-only CoreScope client (HTTPS GET + WebSocket /ws). Radio-only and demo never open a socket.
// This module does not see the companion radio. Packets it parses are CoreScope's public feed.
#pragma once
#include <string>
#include <vector>

#include "core/model.h"

namespace corescope {

struct Health {
  std::string key, name, role;
  int64_t last = 0;
  bool hasSnr = false;
  float snr = 0;
  int today = -1, observers = -1;
  bool hasLoc = false;
  double lat = 0, lon = 0;
};

enum Type : int {
  EV_OBSERVERS = 1,
  EV_NODES,
  EV_DIR_DONE,
  EV_PACKET,
  EV_CHANNELS,
  EV_HISTORY,
  EV_HEALTH,
  EV_CENTER,
  EV_STATUS,
  EV_SEARCH
};

struct Event {
  Type type = EV_STATUS;
  std::vector<st::Observer> observers;
  std::vector<st::Node> nodes;
  st::PacketIn pkt;
  std::vector<st::ChannelInfo> channels;
  std::string text;
  std::vector<st::ChatMsg> msgs;
  std::vector<Health> health;
  bool ok = false;
  double lat = 0, lon = 0;
  int conn = 0;  // st::ConnState, or -1 when CoreScope is switched off
  std::string status;
};

struct Config {
  bool use = true;
  bool demo = false;
  std::string server = "https://corescope.chicagolandmesh.org";
  std::string area = "Chicago, IL";
};

struct Counters {
  int refused = 0;   // calls stopped by the privacy gate
  int connects = 0;  // TCP connections actually opened
};

void start();
void stop();
void configure(const Config &c);
void requestChannels();
void requestHistory(const std::string &name, const std::string &hash);
void requestHealth(const std::vector<std::string> &keys);
void requestSearch(const std::string &q);
bool poll(Event &e);
Counters counters();

}  // namespace corescope
