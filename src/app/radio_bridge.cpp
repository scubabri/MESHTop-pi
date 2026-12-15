#include "radio_bridge.h"

#include <algorithm>
#include <cstdio>
#include <functional>

namespace st {

static const char *roleFor(uint8_t t) {
  switch (t) {
    case 1: return "companion";
    case 2: return "repeater";
    case 3: return "room";
    case 4: return "sensor";
    default: return "";
  }
}

static uint64_t contactsSig = 0;

bool bridgeContacts(Model &m, Companion &r, bool force) {
  uint64_t sig = (uint64_t)r.contacts.size() * 1000003ULL;
  for (auto &c : r.contacts) sig = sig * 31 + (uint64_t)(c.lastAdvert / 1000) + (c.hasLoc ? 7 : 0) + c.name.size() + c.type;
  sig = sig * 31 + std::hash<std::string>()(r.selfKey) + (r.hasSelfLoc ? 1 : 0) + (uint64_t)(m.center.lat * 1000);
  if (!force && sig == contactsSig) return false;
  contactsSig = sig;
  for (auto &c : r.contacts) {
    if (c.key.empty()) continue;
    // last_advert / lastmod are the radio's clock (seconds since its RTC). That clock is
    // often unset or running fast, which used to leave the node newer than Clear nodes.
    int64_t now = m.nowMs ? m.nowMs() : 0;
    auto plausible = [&](int64_t t) { return t > 0 && (now <= 0 || t <= now + 120000); };
    int64_t heard = c.lastAdvert;
    if (!plausible(heard) && plausible(c.lastMod)) heard = c.lastMod;
    else if (heard <= 0) heard = c.lastMod;
    // The contact list is not an advert the radio just received. Name and position
    // are useful for resolving a path; they do not make the node radio-heard.
    Node *n = m.upsertNode(c.key.str(), c.name.str(), roleFor(c.type), c.hasLoc, c.lat, c.lon, m.heardStamp(c.key.str(), heard), 0);
    // A contact is a position the radio already stored. It is not a packet heard now,
    // so heardRadio stays clear and listedAt is not moved forward after Clear nodes.
    if (n && !n->fromContact) {
      n->fromContact = true;
      if (n->listedAt <= 0 && m.nodeHideAt <= 0) {
        int64_t stamp = m.nowMs ? m.nowMs() : 0;
        if (stamp > 0) n->listedAt = stamp;
      }
      if (m.onNodes) m.onNodes();
    }
  }
  if (!r.selfKey.empty()) {
    // your own radio, so streaks end at you; with no position set on the radio the area centre stands in
    bool own = r.hasSelfLoc && !(r.selfLat == 0 && r.selfLon == 0);
    // The companion is this station, not a node that has to be heard again.
    // A zero timestamp made Heard: 15 min hide BK until the map was panned.
    int64_t now = m.nowMs ? m.nowMs() : 0;
    m.upsertNode(r.selfKey, r.selfName.empty() ? "Your radio" : r.selfName, "companion", true, own ? r.selfLat : m.center.lat,
                 own ? r.selfLon : m.center.lon, now > 0 ? now : 0, 1);
  }
  return true;
}

void bridgeHeard(Model &m, Companion &r, const HeardPkt &h) {
  static const char *names[16] = {"REQ",  "RESPONSE", "TXT_MSG",   "ACK",     "ADVERT", "GRP_TXT", "GRP_DATA", "ANON_REQ",
                                  "PATH", "TRACE",    "MULTIPART", "CONTROL", "TYPE12", "TYPE13",  "TYPE14",   "RAW"};
  PacketIn p;
  p.typeName = names[h.type & 15];
  char idb[12];
  snprintf(idb, sizeof idb, "%08x", (unsigned)h.id);
  p.hash = idb;
  p.hops = h.hops;
  p.hasSnr = true;
  p.snr = h.snr;
  p.observerId = r.selfKey;
  p.observerName = "Your radio";
  p.origin = "radio";
  p.rawHex = h.raw;
  p.hasRssi = true;
  p.rssi = h.rssi;
  // Stamp the noise floor we last read from the radio, not a guess and not a later reading.
  if (r.stats.radio && r.stats.noiseValid) {
    p.hasNoise = true;
    p.noiseFloor = r.stats.noiseFloor;
  }
  if (h.type == 4) {
    p.pubKey = h.key;
    p.name = h.name;
    p.hasLoc = h.hasLoc;
    p.lat = h.lat;
    p.lon = h.lon;
    r.noteAdvert(h.key, h.name, h.role ? h.role : 1, h.hasLoc, h.lat, h.lon, nullptr, 0);
  } else if (h.type == 5) {
    p.channel = h.channel;
    p.sender = h.sender;
    p.text = h.text;
    p.noChatter = true;  // CHATTER is hidden (MESH shows your radio's chats); keyword and @mention alerts still run
    if (p.text.empty() && p.channel.empty()) {
      char b[40];
      if (h.chanPrefix >= 0) std::snprintf(b, sizeof b, "channel (no key) %02x", h.chanPrefix & 0xFF);
      else std::snprintf(b, sizeof b, "channel (no key)");
      p.sender = b;
    }
  } else if (h.type == 2 && h.srcHash >= 0) {
    // a direct message: name the sender when exactly one contact has that 1-byte hash
    char hx[8];
    snprintf(hx, sizeof hx, "%02x", h.srcHash & 0xFF);
    const RContact *who = nullptr;
    int count = 0;
    for (auto &c : r.contacts)
      if (c.key.size() >= 2 && strncmp(c.key.c_str(), hx, 2) == 0) {
        who = &c;
        count++;
      }
    if (count == 1) {
      p.name = who->name.str();
      p.pubKey = who->key.str();
    }
  }
  m.handlePacket(p);
  if (h.type == 4 && !h.key.empty() && h.role) m.upsertNode(h.key, "", roleFor(h.role), false, 0, 0, 0, 1);
}

void radioOnlyCards(Model &m) {
  int64_t now = m.nowMs ? m.nowMs() : 0;
  std::vector<MyNodeCard> cards;
  for (auto &k : m.myKeys) {
    Node *n = m.findKey(k);
    MyNodeCard c;
    c.key = k;
    c.name = n ? n->name.str() : k.substr(0, 8);
    c.role = n ? n->role : ROLE_UNKNOWN;
    c.last = std::max(n ? n->last : 0, m.lastHeardMine(k));
    c.status = c.last && now - c.last < (int64_t)m.cfg.silentHours * 3600000LL ? 0 : 2;
    if (n && n->hasLoc) {
      c.hasLoc = true;
      c.lat = n->lat;
      c.lon = n->lon;
    }
    cards.push_back(c);
  }
  m.setMyCards(cards);
}

void clearForSourceSwitch(Model &m) {
  m.nodes.clear();
  m.nodeIndex.clear();
  m.feed.clear();
  m.channels.clear();
  m.messages.clear();
  m.observers.clear();
  m.myCards.clear();
  m.directoryReady = false;
  m.resetLive();
  m.forgetHeardStamps();
  contactsSig = 0;
}

}  // namespace st
