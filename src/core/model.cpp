#include "core/model.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace st {

static const double MAX_HOP_MILES = 800;  // Idaho to the coast still draws; a wrong-continent match does not
static const double RADIO_RF_MILES = 50.0 / 1.609344;  // ~50 km, one LoRa hop from the radio or the previous hop
static const int MAX_ROUTES_PER_SEC = 40;

Role parseRole(const std::string &r0) {
  std::string r = lower(r0);
  if (r == "repeater") return ROLE_REPEATER;
  if (r == "companion" || r == "chat" || r == "client") return ROLE_COMPANION;
  if (r == "room" || r == "room_server" || r == "roomserver") return ROLE_ROOM;
  if (r == "sensor") return ROLE_SENSOR;
  if (r == "observer") return ROLE_OBSERVER;
  return ROLE_UNKNOWN;
}

const char *roleName(Role r) {
  switch (r) {
    case ROLE_REPEATER: return "repeater";
    case ROLE_COMPANION: return "companion";
    case ROLE_ROOM: return "room";
    case ROLE_SENSOR: return "sensor";
    case ROLE_OBSERVER: return "observer";
    default: return "node";
  }
}

const char *groupName(Group g) {
  static const char *n[] = {"ADVERT", "CHANNEL", "DM", "TRACE", "PATH", "CONTROL"};
  return g < G_COUNT ? n[g] : "OTHER";
}

uint32_t groupColor(Group g) {
  static const uint32_t c[] = {0xFFB547, 0x39D0FF, 0x5EEAD4, 0xB78CFF, 0x3DDC97, 0x8B98A8};
  return g < G_COUNT ? c[g] : 0xC9A0FF;
}

std::string lower(std::string s) {
  for (auto &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

static std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> splitList(const std::string &s) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= s.size()) {
    size_t c = s.find(',', start);
    std::string part = trim(s.substr(start, c == std::string::npos ? std::string::npos : c - start));
    if (part.size() >= 2) out.push_back(part);
    if (c == std::string::npos) break;
    start = c + 1;
  }
  return out;
}

static bool isHex(const std::string &s) {
  if (s.empty()) return false;
  for (char c : s)
    if (!std::isxdigit((unsigned char)c)) return false;
  return true;
}

static bool startsWith(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }

double milesBetween(const LatLon &a, const LatLon &b) {
  const double R = 3958.8, r = M_PI / 180;
  double dLat = (b.lat - a.lat) * r, dLon = (b.lon - a.lon) * r;
  double s = std::sin(dLat / 2) * std::sin(dLat / 2) +
             std::cos(a.lat * r) * std::cos(b.lat * r) * std::sin(dLon / 2) * std::sin(dLon / 2);
  return 2 * R * std::asin(std::min(1.0, std::sqrt(s)));
}

static bool nameChar(char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '-'; }

// @[Name] (MeshCore app style) or @Name followed by a non-name character. Case-insensitive.
bool mentionMatch(const std::string &text0, const std::string &name0) {
  std::string text = lower(text0), name = lower(name0);
  if (name.empty()) return false;
  size_t at = 0;
  while ((at = text.find('@', at)) != std::string::npos) {
    size_t i = at + 1;
    if (i < text.size() && text[i] == '[') {
      size_t j = i + 1;
      while (j < text.size() && text[j] == ' ') j++;
      if (text.compare(j, name.size(), name) == 0) {
        size_t k = j + name.size();
        while (k < text.size() && text[k] == ' ') k++;
        if (k < text.size() && text[k] == ']') return true;
      }
    } else if (text.compare(i, name.size(), name) == 0) {
      size_t k = i + name.size();
      if (k >= text.size() || !nameChar(text[k])) return true;
    }
    at++;
  }
  return false;
}

int Model::pktPerMin(int64_t now) {
  while (!pktTimes.empty() && now - pktTimes.front() > 60000) pktTimes.erase(pktTimes.begin());
  return (int)pktTimes.size();
}

// ---------------- directory ----------------
Node *Model::findKey(const std::string &key) {
  auto it = nodeIndex.find(keyId(key.data(), key.size()));
  if (it == nodeIndex.end()) return nullptr;
  Node *n = &nodes[it->second];
  return n->key == key ? n : nullptr;
}

static bool validLL(double lat, double lon) {
  return !(lat == 0 && lon == 0) && std::fabs(lat) <= 90 && std::fabs(lon) <= 180 && !std::isnan(lat) && !std::isnan(lon);
}

Node *Model::upsertNode(const std::string &key0, const std::string &name, const std::string &role, bool hasLoc,
                        double lat, double lon, int64_t last, int heard) {
  std::string key = lower(key0);
  if (key.empty()) return nullptr;
  Node *n = findKey(key);
  bool created = false;
  if (!n) {
    Node nn;
    nn.key = key;
    nn.name = key.substr(0, 8);
    nodes.push_back(nn);
    nodeIndex[keyId(key.data(), key.size())] = (int)nodes.size() - 1;
    n = &nodes.back();
    created = true;
    int64_t now = nowMs ? nowMs() : 0;
    if (now > 0) n->listedAt = now;
  }
  if (!name.empty()) n->name = name.substr(0, 32);
  if (!role.empty()) n->role = parseRole(role);
  bool moved = false;
  if (hasLoc && validLL(lat, lon)) {
    n->hasLoc = true;
    n->lat = lat;
    n->lon = lon;
  }
  if (last > n->last) {
    n->last = last;
    moved = true;
  }
  if (heard == 1) n->heardRadio = true;
  else if (heard == 2) n->fromScope = true;
  if ((created || moved) && onNodes) onNodes();
  return n;
}

bool Model::restoreNode(Node n) {
  std::string key = lower(n.key.str());
  if (key.empty() || findKey(key)) return false;
  n.key = key;
  nodes.push_back(std::move(n));
  nodeIndex[keyId(key.data(), key.size())] = (int)nodes.size() - 1;
  return true;
}

int64_t Model::heardStamp(const std::string &key0, int64_t raw) {
  std::string key = lower(key0);
  if (raw >= 1000000000LL && raw < 100000000000LL) raw *= 1000;  // unix seconds
  if (raw <= 0 || key.empty()) return 0;
  auto it = heardRaw_.find(key);
  if (it != heardRaw_.end() && it->second.raw == raw) return it->second.used;
  int64_t now = nowMs ? nowMs() : 0;
  int64_t used = raw;
  // Directory and contact-list times are not a packet we just heard. A fast
  // clock is clamped to now, and nothing from this path may land after Clear nodes.
  if (now > 0 && used > now) used = now;
  if (nodeHideAt > 0 && used > nodeHideAt) used = nodeHideAt;
  heardRaw_[key] = {raw, used};
  return used;
}

void Model::forgetHeardStamps() { heardRaw_.clear(); }

void Model::noteFloodScopes(const std::string &key0, const std::string &scopes) {
  if (scopes.empty()) return;
  Node *n = findKey(lower(key0));
  if (!n || n->floodScopes == scopes) return;
  n->floodScopes = scopes;
}
void Model::noteDirSeen(const std::string &key0, int64_t when) {
  if (when <= 0) return;
  Node *n = findKey(lower(key0));
  if (!n || when <= n->dirSeen) return;
  n->dirSeen = when;
}

void Model::noteScope(const std::string &key0, int64_t now) {
  if (now <= 0) return;
  Node *n = findKey(lower(key0));
  if (!n) return;
  bool changed = !n->fromScope;
  n->fromScope = true;
  if (now > n->scopeLast) {
    n->scopeLast = now;
    changed = true;
  }
  if (changed && onNodes) onNodes();
}

void Model::setObservers(std::vector<Observer> obs) {
  observers = std::move(obs);
  for (auto &o : observers) {
    o.id = lower(o.id);
    if (o.last > 0) o.last = heardStamp(o.id.empty() ? o.name : o.id, o.last);
  }
}

Observer *Model::findObserver(const std::string &id) {
  for (auto &o : observers)
    if (o.id == id) return &o;
  return nullptr;
}

Node *Model::findByName(const std::string &q0) {
  std::string q = lower(trim(q0));
  if (q.empty()) return nullptr;
  for (auto &n : nodes)
    if (lower(n.name) == q) return &n;
  if (q.size() >= 4 && isHex(q))
    for (auto &n : nodes)
      if (startsWith(n.key, q)) return &n;
  for (auto &n : nodes)
    if (lower(n.name).find(q) != std::string::npos) return &n;
  return nullptr;
}

std::vector<Node *> Model::search(const std::string &q0, size_t max) {
  std::vector<Node *> out;
  std::string q = lower(trim(q0));
  if (q.empty()) return out;
  auto add = [&](Node &n) {
    if (out.size() >= max) return;
    for (auto *x : out)
      if (x == &n) return;
    out.push_back(&n);
  };
  for (auto &n : nodes)
    if (startsWith(lower(n.name), q)) add(n);
  for (auto &n : nodes)
    if (lower(n.name).find(q) != std::string::npos) add(n);
  if (isHex(q) && q.size() >= 2)
    for (auto &n : nodes)
      if (startsWith(n.key, q)) add(n);
  return out;
}

void Model::markDirectoryReady() {
  directoryReady = true;
  resolveMyNodes();
}

Node *Model::nodeByPrefix(const std::string &prefix0, const LatLon *near) {
  std::string p = lower(prefix0);
  if (p.empty()) return nullptr;
  Node *best = nullptr;
  double bestD = 1e18;
  LatLon ref = near ? *near : center;
  for (auto &n : nodes) {
    if (!n.hasLoc || !startsWith(n.key, p)) continue;
    double d = milesBetween(ref, {n.lat, n.lon});
    if (d < bestD) {
      bestD = d;
      best = &n;
    }
  }
  if (!best) return nullptr;
  if (bestD > MAX_HOP_MILES) return nullptr;
  return best;
}

Node *Model::nodeOnPath(const std::string &prefix0, const LatLon *prev, const LatLon *next) {
  std::string p = lower(prefix0);
  if (p.empty()) return nullptr;
  Node *best = nullptr;
  double bestScore = 1e18;
  for (auto &n : nodes) {
    if (!n.hasLoc || !startsWith(n.key, p)) continue;
    LatLon ll{n.lat, n.lon};
    double score;
    if (prev && next) {
      if (milesBetween(*prev, ll) > MAX_HOP_MILES && milesBetween(ll, *next) > MAX_HOP_MILES) continue;
      score = milesBetween(*prev, ll) + milesBetween(ll, *next) - milesBetween(*prev, *next);
    } else if (prev) {
      score = milesBetween(*prev, ll);
      if (score > MAX_HOP_MILES) continue;
    } else if (next) {
      score = milesBetween(ll, *next);
      if (score > MAX_HOP_MILES) continue;
    } else {
      score = milesBetween(center, ll);
      if (score > MAX_HOP_MILES) continue;
    }
    if (score < bestScore) {
      bestScore = score;
      best = &n;
    }
  }
  return best;
}

std::string Model::nameForPrefix(const std::string &prefix, const LatLon *near) {
  Node *n = nodeByPrefix(prefix, near);
  if (!n) return "";
  return n->name.empty() ? n->key.substr(0, 8) : n->name.str();
}

// ---------------- packets ----------------
Group Model::groupOfType(const std::string &t, std::string &label) {
  if (t == "ADVERT") { label = "ADVERT"; return G_ADVERT; }
  if (t == "GRP_TXT") { label = "CHANNEL"; return G_CHANNEL; }
  if (t == "TXT_MSG") { label = "DM"; return G_DM; }
  if (t == "TRACE") { label = "TRACE"; return G_TRACE; }
  if (t == "PATH") { label = "PATH"; return G_PATH; }
  if (t == "ACK") { label = "ACK"; return G_CONTROL; }
  if (t == "RESPONSE") { label = "RESP"; return G_CONTROL; }
  if (t == "REQ" || t == "ANON_REQ") { label = "REQ"; return G_CONTROL; }
  if (t == "GRP_DATA") { label = "DATA"; return G_CONTROL; }
  label = t.empty() ? "OTHER" : t;
  return G_CONTROL;
}

struct Pt {
  LatLon ll;
  std::string key;
};

static std::string clipText(const std::string &s, size_t n) {
  std::string o;
  o.reserve(std::min(s.size(), n));
  for (size_t i = 0; i < s.size() && o.size() < n;) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20 || c == 0x7f) {
      o.push_back(' ');
      i++;
      continue;
    }
    size_t need = 1;
    if (c >= 0x80) {
      if ((c & 0xE0) == 0xC0) need = 2;
      else if ((c & 0xF0) == 0xE0) need = 3;
      else if ((c & 0xF8) == 0xF0) need = 4;
      else {
        o.push_back('?');
        i++;
        continue;
      }
      if (i + need > s.size() || o.size() + need > n) break;
      bool ok = true;
      for (size_t k = 1; k < need; k++)
        if (((unsigned char)s[i + k] & 0xC0) != 0x80) ok = false;
      if (!ok) {
        o.push_back('?');
        i++;
        continue;
      }
    }
    o.append(s, i, need);
    i += need;
  }
  return o;
}

static std::string normType(const std::string &t) {
  std::string u;
  u.reserve(t.size());
  for (unsigned char c : t) {
    if (c == ' ' || c == '-') continue;
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    u.push_back((char)c);
  }
  if (u == "ADVERT" || u == "ADVERTISEMENT") return "ADVERT";
  if (u == "GRP_TXT" || u == "GRPTXT" || u == "GROUPTEXT" || u == "GROUP_TEXT" || u == "CHANNELTEXT" || u == "CHAN") return "GRP_TXT";
  if (u == "TXT_MSG" || u == "TXTMSG" || u == "TEXTMESSAGE" || u == "TEXT_MESSAGE") return "TXT_MSG";
  if (u == "TRACE") return "TRACE";
  if (u == "PATH") return "PATH";
  if (u == "ACK") return "ACK";
  if (u == "RESPONSE" || u == "RESP") return "RESPONSE";
  if (u == "REQ" || u == "ANON_REQ" || u == "ANONREQ") return "REQ";
  if (u == "GRP_DATA" || u == "GRPDATA") return "GRP_DATA";
  return t.empty() ? "UNKNOWN" : t;
}

static std::string routeKey(const PacketIn &p) {
  std::string s;
  for (auto &h : p.hops) {
    if (!s.empty()) s += ">";
    s += h;
  }
  return s;
}

// The RX log and a decoded message event can both describe one reception. A second
// row with the same packet id, the same path, and the same SNR/RSSI is that echo.
// A copy that arrived by a different last hop is a different reception and stays.
static bool duplicateReception(const std::vector<Model::PktLog> &log, const PacketIn &p, int64_t now) {
  if (p.origin != "radio" || p.hash.empty()) return false;
  std::string route = routeKey(p);
  int seen = 0;
  for (int i = (int)log.size() - 1; i >= 0 && seen < 12; --i) {
    auto &it = log[i];
    if (it.src != "radio") continue;
    seen++;
    if (now - it.ts > 2000) continue;
    if (it.id != p.hash || it.route != route) continue;
    if (it.hasRssi != p.hasRssi || (p.hasRssi && it.rssi != p.rssi)) continue;
    if (it.hasSnr != p.hasSnr || (p.hasSnr && std::fabs(it.snr - p.snr) > 0.05f)) continue;
    return true;
  }
  return false;
}

void Model::rememberPacket(const PacketIn &p, int64_t now) {
  PktLog it;
  it.seq = ++pktSeq;
  it.ts = now;
  if (!p.origin.empty()) it.src = p.origin;
  else it.src = cfg.demo ? "demo" : "corescope";
  if (it.src == "radio") pktFromRadio++;
  else if (it.src == "corescope") pktFromCore++;
  else pktFromOther++;
  it.type = normType(p.typeName);
  if (!p.name.empty()) it.from = clipText(p.name, 64);
  else if (!p.sender.empty()) it.from = clipText(p.sender, 64);
  else if (p.pubKey.size() >= 8) it.from = p.pubKey.substr(0, 8);
  it.to = clipText(!p.channel.empty() ? p.channel : p.observerName, 64);
  LatLon here = center;
  for (size_t i = 0; i < p.hops.size() && it.hops.size() < 180; i++) {
    if (i) it.hops += " > ";
    it.hops += clipText(p.hops[i], 24);
    std::string nm = nameForPrefix(p.hops[i], &here);
    if (!nm.empty() && it.hops.size() < 180) {
      it.hops += " ";
      it.hops += clipText(nm, 40);
    }
  }
  it.hex = clipText(p.rawHex, 240);
  it.detail = clipText(p.text, 180);
  if (p.hasLoc) {
    char b[64];
    std::snprintf(b, sizeof b, "%.5f, %.5f", p.lat, p.lon);
    if (!it.detail.empty()) it.detail += " · ";
    it.detail += b;
  }
  it.hasSnr = p.hasSnr;
  it.snr = p.snr;
  it.hasRssi = p.hasRssi;
  it.rssi = p.rssi;
  it.hasNoise = p.origin == "radio" && p.hasNoise;
  it.noiseFloor = it.hasNoise ? p.noiseFloor : 0;
  it.key = p.pubKey;
  it.id = p.hash;
  it.route = routeKey(p);
  if (it.src == "radio" && it.hasRssi) {
    SigSample s;
    s.ts = now;
    s.rssi = it.rssi;
    s.hasSnr = it.hasSnr;
    s.snr = it.snr;
    s.hasNoise = it.hasNoise;
    s.noise = it.noiseFloor;
    s.key = p.pubKey;
    sig.push_back(std::move(s));
    if (sig.size() > 80) sig.erase(sig.begin(), sig.begin() + (sig.size() - 80));
  }
  pktLog.push_back(std::move(it));
  // CoreScope arrives hundreds of times a minute. A single 500-deep ring
  // evicted the few companion packets, so the radio filter looked empty.
  // Keep a slice of radio rows and a slice of everything else.
  constexpr size_t kRadioKeep = 120;
  constexpr size_t kOtherKeep = 500;
  size_t radio = 0, other = 0;
  for (auto &row : pktLog) (row.src == "radio" ? radio : other)++;
  if (radio <= kRadioKeep && other <= kOtherKeep) return;
  size_t dropRadio = radio > kRadioKeep ? radio - kRadioKeep : 0;
  size_t dropOther = other > kOtherKeep ? other - kOtherKeep : 0;
  std::vector<PktLog> keep;
  keep.reserve(pktLog.size() - dropRadio - dropOther);
  for (auto &row : pktLog) {
    bool isRadio = row.src == "radio";
    if (isRadio && dropRadio) {
      dropRadio--;
      continue;
    }
    if (!isRadio && dropOther) {
      dropOther--;
      continue;
    }
    keep.push_back(std::move(row));
  }
  pktLog.swap(keep);
}

void Model::handlePacket(const PacketIn &p) {
  int64_t now = nowMs ? nowMs() : 0;
  if (pktLogOn && duplicateReception(pktLog, p, now)) return;
  linesSeen++;
  if (pktLogOn) rememberPacket(p, now);
  if (onPacket) onPacket(p);
  pktTimes.push_back(now);
  if (pktTimes.size() > 4000) pktTimes.erase(pktTimes.begin(), pktTimes.begin() + 1000);

  // Adverts teach us about nodes (and new ones can alert)
  if (p.typeName == "ADVERT" && !p.pubKey.empty()) {
    bool isNew = directoryReady && !findKey(lower(p.pubKey));
    // A CoreScope advert is someone else's observer, not a hear on this radio.
    // Updating last here put Pacific Northwest nodes inside Heard: 1 hour.
    int heard = p.origin == "radio" ? 1 : 0;
    int64_t heardAt = p.origin == "radio" ? now : 0;
    Node *n = upsertNode(p.pubKey, p.name, "", p.hasLoc, p.lat, p.lon, heardAt, heard);
    if (n && p.origin == "radio") n->radioAdvert = true;
    // A CoreScope advert is activity for the CoreScope layer, not a radio hear.
    if (n && p.origin == "corescope") noteScope(p.pubKey, now);
    if (isNew && n && cfg.alertNewNodes && n->hasLoc) {
      double d = milesBetween(center, {n->lat, n->lon});
      if (d <= cfg.radiusMi) {
        Alert a;
        a.kind = A_NEWNODE;
        a.title = "New node: " + n->name;
        char buf[64];
        snprintf(buf, sizeof buf, "%s%.1f mi from center", n->role != ROLE_UNKNOWN ? (std::string(roleName(n->role)) + " | ").c_str() : "", d);
        a.body = buf;
        a.key = n->key;
        a.hasLoc = true;
        a.lat = n->lat;
        a.lon = n->lon;
        raiseAlert(a, "new:" + n->key);
      }
    }
  }
  if (p.typeName == "GRP_TXT" && !p.text.empty()) {
    checkKeywords(p);
    checkMentions(p);
    if (!p.noChatter) addChatMsg(p);
  }

  std::string label;
  Group g = groupOfType(normType(p.typeName), label);

  // Path hashes are the first 1-3 bytes of a key, so several nodes can share one. A radio
  // hear is still only the 50 km walk from this radio. The drawn radio path also keeps a hop
  // when exactly one directory node has that prefix, and leaves an ambiguous prefix as a gap.
  std::string senderKey = lower(p.pubKey);
  std::string oid = lower(p.observerId);
  LatLon here = center;
  auto placeOf = [&](const std::string &id, LatLon &out) {
    if (id.empty()) return false;
    if (Observer *o = findObserver(id); o && o->hasLoc) {
      out = {o->lat, o->lon};
      return true;
    }
    if (Node *n = findKey(id); n && n->hasLoc) {
      out = {n->lat, n->lon};
      return true;
    }
    return false;
  };
  placeOf(oid, here);

  struct HopPt {
    bool ok = false;
    LatLon ll{};
    std::string key;
  };
  std::vector<Pt> pts;
  std::vector<Route::PathLeg> legs;
  std::vector<std::string> heardNow, scopeNow;
  auto noteHeardNow = [&](const std::string &key) {
    if (!key.empty()) heardNow.push_back(key);
  };
  auto noteScopeNow = [&](const std::string &key) {
    if (!key.empty()) scopeNow.push_back(key);
  };
  auto push = [&](LatLon ll, const std::string &key, bool force) {
    if (!pts.empty()) {
      auto &last = pts.back();
      if (last.key == key || (last.ll.lat == ll.lat && last.ll.lon == ll.lon)) return;
      if (!force && milesBetween(last.ll, ll) > MAX_HOP_MILES) return;
    }
    pts.push_back({ll, key});
  };
  // One located node inside a single RF hop. A second match, or only a node
  // farther away, is not a hop. Used for radio hears and for an unresolved
  // CoreScope prefix. A resolved CoreScope key is placed even when it is farther.
  auto uniqueInRange = [&](const std::string &prefix, LatLon at) -> Node * {
    Node *only = nullptr;
    std::string pfx = lower(prefix);
    for (auto &n : nodes) {
      if (!n.hasLoc || !startsWith(n.key, pfx)) continue;
      if (milesBetween(at, {n.lat, n.lon}) > RADIO_RF_MILES) continue;
      if (only) return nullptr;
      only = &n;
    }
    return only;
  };
    auto exactNamed = [&](const std::string &q0) -> Node * {
      std::string q = lower(trim(q0));
      if (q.empty()) return nullptr;
      Node *only = nullptr;
      for (auto &n : nodes) {
        if (!n.hasLoc || lower(n.name.str()) != q) continue;
        if (only) return nullptr;
        only = &n;
      }
      return only;
    };
  if (p.origin == "radio") {
    // Full path, in order: sender, every hop, then this radio. Unplaced hops stay as a dashed bridge.
    LatLon radioAt = center;
    bool haveRadio = placeOf(oid, radioAt);
    if (!haveRadio) {
      radioAt = center;
      haveRadio = true;
    }
    LatLon senderAt{};
    bool haveSender = false;
    std::string senderName = !p.name.empty() ? p.name : p.sender;
    // Heard only if this sender ends up on the 50 km chain. A full key for a
    // node hundreds of miles away is the originator, not a station this radio heard.
    std::string senderHeardKey = senderKey;
    if (!senderKey.empty()) {
      if (p.hasLoc && validLL(p.lat, p.lon)) {
        senderAt = {p.lat, p.lon};
        haveSender = true;
      } else if (Node *s = findKey(senderKey); s && s->hasLoc) {
        senderAt = {s->lat, s->lon};
        haveSender = true;
        if (senderName.empty()) senderName = s->name.str();
      }
    } else if (Node *s = exactNamed(!p.sender.empty() ? p.sender : p.name)) {
      senderAt = {s->lat, s->lon};
      haveSender = true;
      senderHeardKey = s->key.str();
      if (senderName.empty()) senderName = s->name.str();
    }
    if (haveSender && milesBetween(radioAt, senderAt) > MAX_HOP_MILES && milesBetween(center, senderAt) > MAX_HOP_MILES)
      haveSender = false;
    struct H {
      bool ok = false;
      bool heard = false;
      LatLon ll{};
      std::string key, name;
    };
    std::vector<H> hs(p.hops.size());
    // The last hash was repeated to this radio. Walk outward from the radio.
    // A 1-byte prefix matches many nodes; only a single node inside RF range counts.
    LatLon anchor = radioAt;
    bool anchorOk = haveRadio;
    for (int i = (int)p.hops.size() - 1; i >= 0; --i) {
      if (!anchorOk) continue;
      Node *n = uniqueInRange(p.hops[i], anchor);
      if (!n) {
        anchorOk = false;
        continue;
      }
      hs[i].ok = true;
      hs[i].heard = true;
      hs[i].ll = {n->lat, n->lon};
      hs[i].key = n->key.str();
      hs[i].name = n->name.empty() ? p.hops[i] : n->name.str();
      noteHeardNow(hs[i].key);
      anchor = hs[i].ll;
    }
    // One directory position for a hop the walk did not place. Two matches, or
    // none, stay a dashed gap. This does not mark the node heard.
    auto uniqueLocated = [&](const std::string &prefix) -> Node * {
      Node *only = nullptr;
      std::string pfx = lower(prefix);
      if (pfx.empty()) return nullptr;
      for (auto &n : nodes) {
        if (!n.hasLoc || !startsWith(n.key, pfx)) continue;
        if (milesBetween(radioAt, {n.lat, n.lon}) > MAX_HOP_MILES && milesBetween(center, {n.lat, n.lon}) > MAX_HOP_MILES) continue;
        if (only) return nullptr;
        only = &n;
      }
      return only;
    };
    for (size_t i = 0; i < hs.size(); i++) {
      if (hs[i].ok) continue;
      Node *n = uniqueLocated(p.hops[i]);
      if (!n) continue;
      hs[i].ok = true;
      hs[i].ll = {n->lat, n->lon};
      hs[i].key = n->key.str();
      hs[i].name = n->name.empty() ? p.hops[i] : n->name.str();
    }
    struct Stop {
      bool known;
      LatLon ll;
      std::string name, key;
    };
    std::vector<Stop> stops;
    // Heard only walks out from the radio. A sender beyond that chain is still
    // the start of the drawn path when the directory has one position for them.
    LatLon chainAt = radioAt;
    bool haveChain = haveRadio;
    for (int i = (int)hs.size() - 1; i >= 0; --i) {
      if (!hs[i].heard) continue;
      chainAt = hs[i].ll;
      haveChain = true;
    }
    if (haveSender && haveChain && milesBetween(senderAt, chainAt) <= RADIO_RF_MILES) noteHeardNow(senderHeardKey);
    if (haveSender)
      stops.push_back({true, senderAt, senderName.empty() ? (senderHeardKey.size() >= 8 ? senderHeardKey.substr(0, 8) : senderHeardKey) : senderName, senderHeardKey});
    for (size_t i = 0; i < hs.size(); i++) {
      if (hs[i].ok) stops.push_back({true, hs[i].ll, hs[i].name, hs[i].key});
      else stops.push_back({false, {}, p.hops[i], {}});
    }
    if (haveRadio) {
      stops.push_back({true, radioAt, p.observerName.empty() ? "Your radio" : p.observerName, oid});
      noteHeardNow(oid);
    }
    while (!stops.empty() && !stops.front().known) stops.erase(stops.begin());
    std::string pending;
    bool gap = false;
    bool started = false;
    for (auto &s : stops) {
      if (!s.known) {
        if (!pending.empty()) pending += " ";
        pending += s.name;
        gap = true;
        continue;
      }
      if (started && !gap && !s.key.empty() && s.key == legs.back().key) {
        pending.clear();
        continue;
      }
      if (!started) {
        legs.push_back({s.ll.lat, s.ll.lon, false, s.name, s.key});
        started = true;
      } else {
        legs.push_back({s.ll.lat, s.ll.lon, gap, gap ? pending + " → " + s.name : s.name, s.key});
      }
      pending.clear();
      gap = false;
      push(s.ll, s.key, true);
    }
  } else if (p.origin == "corescope" || p.origin.empty()) {
    // Full path of this packet, in order: sender, resolved hops, observer.
    // A short prefix is not a location. That hop is a dashed gap, not a guess
    // at a distant node, and it is not a radio hear.
    struct Stop {
      bool known = false;
      LatLon ll{};
      std::string name, key;
    };
    std::vector<Stop> stops;
    bool useResolved = p.resolved.size() == p.hops.size();
    std::vector<Stop> hopStops(p.hops.size());
    LatLon anchor{};
    bool haveAnchor = placeOf(oid, anchor);
    for (int i = (int)p.hops.size() - 1; i >= 0; --i) {
      Node *n = nullptr;
      if (useResolved && !p.resolved[i].empty()) {
        n = findKey(lower(p.resolved[i]));
        if (n && !n->hasLoc) n = nullptr;
      }
      if (!n && haveAnchor) n = uniqueInRange(p.hops[i], anchor);
      if (!n) continue;
      hopStops[i] = {true, {n->lat, n->lon}, n->name.empty() ? p.hops[i] : n->name.str(), n->key.str()};
      anchor = {n->lat, n->lon};
      haveAnchor = true;
    }
    if (!senderKey.empty()) {
      if (p.hasLoc && validLL(p.lat, p.lon))
        stops.push_back({true, {p.lat, p.lon}, senderKey.substr(0, 8), senderKey});
      else if (Node *s = findKey(senderKey); s && s->hasLoc)
        stops.push_back({true, {s->lat, s->lon}, s->name.empty() ? senderKey.substr(0, 8) : s->name.str(), senderKey});
    }
    for (size_t i = 0; i < hopStops.size(); i++) {
      if (hopStops[i].known) stops.push_back(hopStops[i]);
      else stops.push_back({false, {}, i < p.hops.size() ? p.hops[i] : std::string(), {}});
    }
    LatLon end;
    if (placeOf(oid, end)) {
      std::string nm = p.observerName.empty() ? (oid.size() >= 8 ? oid.substr(0, 8) : oid) : p.observerName;
      stops.push_back({true, end, nm, oid});
    }
    while (!stops.empty() && !stops.front().known) stops.erase(stops.begin());
    std::string pending;
    bool gap = false;
    bool started = false;
    for (auto &s : stops) {
      if (!s.known) {
        if (!pending.empty()) pending += " ";
        pending += s.name;
        gap = true;
        continue;
      }
      if (!started) legs.push_back({s.ll.lat, s.ll.lon, false, s.name, s.key});
      else legs.push_back({s.ll.lat, s.ll.lon, gap, gap ? pending + " → " + s.name : s.name, s.key});
      pending.clear();
      gap = false;
      started = true;
      push(s.ll, s.key, true);
      if (!s.key.empty() && s.key != oid) noteScopeNow(s.key);
    }
  }

  // Radio hear time is only an advert or a hop the 50 km walk placed.
  // CoreScope activity is a separate clock and does not set heardRadio.
  if (now > 0 && p.origin == "radio") {
    for (auto &k : heardNow) upsertNode(k, "", "", false, 0, 0, now, 1);
  }
  if (now > 0 && (p.origin == "corescope" || p.origin.empty())) {
    for (auto &k : scopeNow) noteScope(k, now);
  }

  if (!myKeys.empty()) {
    if (!senderKey.empty()) noteHeard(senderKey);
    for (auto &pt : pts) noteHeard(pt.key);
  }
  if (pts.size() < 2 && legs.size() >= 2) {
    for (auto &lg : legs) pts.push_back({{lg.lat, lg.lon}, {}});
  }
  if (pktLogOn && !pktLog.empty()) {
    pktLog.back().path.clear();
    for (auto &pt : pts) pktLog.back().path.push_back(pt.ll);
  }
  if (pts.size() < 2) {
    linesUnresolved++;
    return;
  }
  // Path lines are not the feed's group chips. A REQ the radio heard still has
  // a route. The map decides inside-radius versus everywhere; dropping it here
  // left the packet list full and the map at 0 paths.
  if (!repeaterKey.empty()) {
    bool through = false;
    for (auto &pt : pts)
      if (pt.key == repeaterKey) through = true;
    for (auto &h : p.hops)
      if (h.size() >= 4 && startsWith(repeaterKey, lower(h))) through = true;
    if (!through) return;
  }
  bool inArea = false;
  for (auto &pt : pts)
    if (milesBetween(center, pt.ll) <= cfg.radiusMi) inArea = true;
  if (!inArea) linesOutside++;

  // The same transmission is heard by many observers: keep up to 6 distinct paths
  std::string pathKey = p.hash + "|";
  for (auto &pt : pts) pathKey += pt.key.substr(0, 6) + ">";
  if (recentPaths_.count(pathKey)) return;
  recentPaths_[pathKey] = now;
  if (recentPaths_.size() > 1500) {
    for (auto it = recentPaths_.begin(); it != recentPaths_.end();)
      it = (now - it->second > 60000) ? recentPaths_.erase(it) : std::next(it);
    hashCount_.clear();
  }
  int &seen = hashCount_[p.hash];
  seen++;
  if (!p.hash.empty() && seen > 6) return;

  if (now - budgetAt_ >= 1000) {
    budgetAt_ = now;
    routeBudget_ = MAX_ROUTES_PER_SEC;
  }
  if (routeBudget_ <= 0) return;
  routeBudget_--;

  Route r;
  r.group = g;
  r.label = label;
  for (auto &pt : pts) r.pts.push_back(pt.ll);
  Node *sender = senderKey.empty() ? nullptr : findKey(senderKey);
  r.who = !p.name.empty() ? p.name : (sender ? sender->name.str() : "");
  if (normType(p.typeName) == "GRP_TXT") {
    std::string senderName = p.sender;
    std::string body = p.text;
    if (senderName.empty()) {
      size_t colon = body.find(": ");
      if (colon != std::string::npos && colon > 0 && colon < 48) {
        senderName = body.substr(0, colon);
        body = body.substr(colon + 2);
      }
    } else if (body.size() > senderName.size() + 2 && body.compare(0, senderName.size(), senderName) == 0 &&
               body.compare(senderName.size(), 2, ": ") == 0) {
      body = body.substr(senderName.size() + 2);
    }
    std::string ch = p.channel;
    if (!ch.empty() && ch[0] != '#') ch = "#" + ch;
    if (ch == "#public") ch = "#Public";
    if (!senderName.empty()) r.who = senderName;
    else if (!ch.empty()) r.who = ch;
    else if (r.who.empty()) r.who = "channel";
    if (!ch.empty() && !body.empty()) r.txt = ch + ": " + body.substr(0, 90);
    else if (!ch.empty()) r.txt = ch;
    else r.txt = body.substr(0, 90);
  }
  if (r.who.empty()) {
    Node *first = findKey(pts[0].key);
    r.who = first ? first->name.str() : pts[0].key.substr(0, 8);
  }
  r.senderKey = senderKey;
  r.hops = (int)p.hops.size();
  r.hasSnr = p.hasSnr;
  r.snr = p.snr;
  r.hasRssi = p.hasRssi;
  r.rssi = p.rssi;
  r.hasNoise = p.origin == "radio" && p.hasNoise;
  r.noiseFloor = r.hasNoise ? p.noiseFloor : 0;
  r.obs = p.observerName.substr(0, 30);
  for (auto &pt : pts)
    if (isMine(pt.key)) r.mine = true;
  r.feed = seen <= 1;
  r.ts = now;
  r.src = !p.origin.empty() ? p.origin : (cfg.demo ? "demo" : "corescope");
  r.legs = std::move(legs);
  if (r.feed) {
    linesDrawn++;
    feed.insert(feed.begin(), r);
    if (feed.size() > 200) feed.pop_back();
  }
  if (onRoute) onRoute(r);
}

// ---------------- channels ----------------
// "Public" (MeshCore's built-in channel) and "#public" (a hashtag channel) are different channels with
// different keys, so the '#' is part of the identity. Only case is ignored.
std::string Model::chKey(const std::string &name) { return lower(name); }

void Model::setChannels(std::vector<ChannelInfo> ch) {
  // keep unread counts we already had
  for (auto &c : ch)
    for (auto &old : channels)
      if (chKey(old.name) == chKey(c.name)) c.unread = old.unread;
  std::sort(ch.begin(), ch.end(), [](const ChannelInfo &a, const ChannelInfo &b) { return a.ts > b.ts; });
  if (ch.size() > 40) ch.resize(40);
  channels = std::move(ch);
}

void Model::setHistory(const std::string &channel, std::vector<ChatMsg> msgs) {
  auto &live = messages[chKey(channel)];
  int64_t lastTs = msgs.empty() ? 0 : msgs.back().ts;
  for (auto &m : live)
    if (m.fresh && m.ts > lastTs) msgs.push_back(m);
  if (msgs.size() > 80) msgs.erase(msgs.begin(), msgs.begin() + (msgs.size() - 80));
  live = std::move(msgs);
}

void Model::addChatMsg(const PacketIn &p) {
  int64_t now = nowMs ? nowMs() : 0;
  std::string k = chKey(p.channel.empty() ? "public" : p.channel);
  auto &list = messages[k];
  // the same message arrives once per observer: merge
  for (int i = (int)list.size() - 1; i >= 0 && i >= (int)list.size() - 15; i--) {
    auto &m = list[i];
    if ((!p.hash.empty() && m.id == p.hash) || (m.who == p.sender && m.text == p.text && std::llabs(m.ts - now) < 120000)) {
      m.rep++;
      if (!p.observerName.empty() && std::find(m.obs.begin(), m.obs.end(), p.observerName) == m.obs.end())
        m.obs.push_back(p.observerName);
      if (onChatMsg) onChatMsg(p.channel, m);
      return;
    }
  }
  ChatMsg m;
  m.id = p.hash;
  m.who = p.sender.empty() ? "unknown" : p.sender.substr(0, 30);
  m.text = p.text.substr(0, 300);
  m.ts = now;
  m.hops = (int)p.hops.size();
  m.hasSnr = p.hasSnr;
  m.snr = p.snr;
  if (!p.observerName.empty()) m.obs.push_back(p.observerName);
  m.fresh = true;
  list.push_back(m);
  if (list.size() > 80) list.erase(list.begin());
  bool found = false;
  for (size_t j = 0; j < channels.size(); j++) {
    if (chKey(channels[j].name) == k) {
      ChannelInfo c = channels[j];
      c.last = m.text;
      c.who = m.who;
      c.ts = now;
      c.count++;
      c.unread++;
      channels.erase(channels.begin() + j);
      channels.insert(channels.begin(), c);
      found = true;
      break;
    }
  }
  if (!found) {
    ChannelInfo c;
    c.hash = p.channel.empty() ? "Public" : p.channel;
    c.name = c.hash;
    c.last = m.text;
    c.who = m.who;
    c.count = 1;
    c.ts = now;
    c.unread = 1;
    channels.insert(channels.begin(), c);
  }
  if (onChatMsg) onChatMsg(p.channel, m);
}

// ---------------- alerts ----------------
static std::string fmtDur(int64_t ms) {
  int m = (int)(ms / 60000);
  char b[32];
  if (m < 60) snprintf(b, sizeof b, "%d min", m);
  else if (m < 48 * 60) {
    if (m % 60) snprintf(b, sizeof b, "%dh %dm", m / 60, m % 60);
    else snprintf(b, sizeof b, "%dh", m / 60);
  } else snprintf(b, sizeof b, "%d days", m / 1440);
  return b;
}

void Model::raiseAlert(Alert a, const std::string &dedupe) {
  int64_t now = nowMs ? nowMs() : 0;
  auto it = alertCooldown_.find(dedupe);
  if (it != alertCooldown_.end() && now - it->second < 60000) return;
  alertCooldown_[dedupe] = now;
  if (alertCooldown_.size() > 400) alertCooldown_.clear();
  static const uint32_t colors[] = {0x3DDC97, 0xFF7A59, 0x39D0FF, 0xFFB547, 0xF472B6, 0x39D0FF};
  a.color = colors[a.kind];
  a.ts = now;
  if (a.body.size() > 160) a.body = a.body.substr(0, 160);
  alerts.insert(alerts.begin(), a);
  if (alerts.size() > 40) alerts.pop_back();
  if (onAlert) onAlert(a);
}

void Model::testAlert() {
  Alert a;
  a.kind = A_TEST;
  a.title = "Test alert";
  a.body = "Alerts are working. Tap to dismiss.";
  raiseAlert(a, "test:" + std::to_string(nowMs ? nowMs() : 0));
}

void Model::stampHeard(const std::string &key, int64_t t) {
  if (key.empty() || t <= 0) return;
  int64_t prev = myLastHeard_[key];
  if (prev >= t) return;
  myLastHeard_[key] = t;
  silentAlerted_.erase(key);
  if (!cfg.alertMyNodes || !prev) return;
  int64_t gap = t - prev;
  if (gap >= (int64_t)cfg.quietMin * 60000) {
    Node *n = findKey(key);
    Alert a;
    a.kind = A_BACK;
    a.title = (n ? n->name.str() : key.substr(0, 8)) + " is back on the air";
    a.body = "Quiet for " + fmtDur(gap);
    a.key = key;
    if (n && n->hasLoc) {
      a.hasLoc = true;
      a.lat = n->lat;
      a.lon = n->lon;
    }
    raiseAlert(a, "back:" + key);
  }
}
void Model::noteHeard(const std::string &key) {
  if (!isMine(key)) return;
  stampHeard(key, nowMs ? nowMs() : 0);
}

void Model::checkSilent() {
  if (!cfg.alertMyNodes) return;
  int64_t now = nowMs ? nowMs() : 0;
  for (auto &key : myKeys) {
    int64_t last = myLastHeard_[key];
    if (!last || silentAlerted_.count(key)) continue;
    if (now - last >= (int64_t)cfg.silentHours * 3600000LL) {
      silentAlerted_[key] = true;
      Node *n = findKey(key);
      Alert a;
      a.kind = A_SILENT;
      a.title = (n ? n->name.str() : key.substr(0, 8)) + " has gone silent";
      a.body = "Not heard for " + fmtDur(now - last);
      a.key = key;
      if (n && n->hasLoc) {
        a.hasLoc = true;
        a.lat = n->lat;
        a.lon = n->lon;
      }
      raiseAlert(a, "silent:" + key);
    }
  }
}

bool Model::isMuted(const std::string &channel) const {
  if (channel.empty() || cfg.mutedChannels.empty()) return false;
  std::string k = chKey(channel);
  for (auto &m : splitList(cfg.mutedChannels))
    if (chKey(m) == k) return true;
  return false;
}
void Model::setBlocked(const std::string &name, bool blocked) {
  if (name.empty()) return;
  std::string k = lower(name), out;
  for (auto &m : splitList(cfg.blockedSenders))
    if (lower(m) != k) out += (out.empty() ? "" : ", ") + m;
  if (blocked) out += (out.empty() ? "" : ", ") + name;
  cfg.blockedSenders = out;
}

void Model::setMuted(const std::string &channel, bool muted) {
  if (channel.empty()) return;
  std::string k = chKey(channel), out;
  for (auto &m : splitList(cfg.mutedChannels))
    if (chKey(m) != k) out += (out.empty() ? "" : ", ") + m;
  if (muted) out += (out.empty() ? "" : ", ") + channel;
  cfg.mutedChannels = out;
}

void Model::checkKeywords(const PacketIn &p) {
  // "m:Name" in the mute list is mentions-only: keywords stay quiet, @mentions still alert.
  if (isMuted(p.channel) || isMuted(std::string("m:") + p.channel)) return;
  auto kws = splitList(cfg.keywords);
  if (kws.empty()) return;
  std::string hay = lower(p.sender + " " + p.text);
  for (auto &k : kws) {
    if (hay.find(lower(k)) == std::string::npos) continue;
    Alert a;
    a.kind = A_KEYWORD;
    a.title = (p.channel.empty() ? "Channel" : p.channel) + ": \"" + lower(k) + "\"";
    a.body = (p.sender.empty() ? "" : p.sender + ": ") + p.text;
    a.channel = p.channel;
    raiseAlert(a, "kw:" + p.channel + ":" + p.sender + ":" + p.text.substr(0, 40));
    return;
  }
}

void Model::checkMentions(const PacketIn &p) {
  if (p.text.find('@') == std::string::npos || isMuted(p.channel)) return;
  for (auto &w : watches()) {
    if (!mentionMatch(p.text, w.name)) continue;
    Node *n = w.key.empty() ? nullptr : findKey(w.key);
    Alert a;
    a.kind = A_MENTION;
    a.title = "@" + w.name + " mentioned in " + (p.channel.empty() ? "a channel" : p.channel);
    a.body = (p.sender.empty() ? "" : p.sender + ": ") + p.text;
    a.channel = p.channel;
    a.key = w.key;
    a.openChannel = true;
    if (n && n->hasLoc) {
      a.hasLoc = true;
      a.lat = n->lat;
      a.lon = n->lon;
    }
    raiseAlert(a, "mention:" + w.name + ":" + p.sender + ":" + p.text.substr(0, 40));
  }
}

// ---------------- my nodes + mentions ----------------
void Model::resolveMyNodes() {
  std::vector<std::string> keys;
  for (auto &s : savedMyNodes) keys.push_back(s.first);
  for (auto &entry : splitList(cfg.myNodesText)) {
    std::string e = lower(entry);
    for (auto &n : nodes) {
      if (lower(n.name) == e || (e.size() >= 4 && isHex(e) && startsWith(n.key, e))) {
        if (std::find(keys.begin(), keys.end(), n.key) == keys.end()) keys.push_back(n.key);
        break;
      }
    }
  }
  myKeys = keys;
}

bool Model::isMine(const std::string &key) const {
  return std::find(myKeys.begin(), myKeys.end(), key) != myKeys.end();
}

void Model::setMyNode(const std::string &key0, const std::string &name, bool on) {
  std::string key = lower(key0);
  auto it = std::find_if(savedMyNodes.begin(), savedMyNodes.end(), [&](auto &s) { return s.first == key; });
  if (on && it == savedMyNodes.end()) savedMyNodes.push_back({key, name.substr(0, 32)});
  else if (!on && it != savedMyNodes.end()) savedMyNodes.erase(it);
  else return;
  resolveMyNodes();
  if (!on)
    myCards.erase(std::remove_if(myCards.begin(), myCards.end(), [&](auto &c) { return c.key == key; }), myCards.end());
  if (on && std::none_of(myCards.begin(), myCards.end(), [&](auto &c) { return c.key == key; })) {
    MyNodeCard c;
    c.key = key;
    Node *n = findKey(key);
    c.name = n ? n->name.str() : name;
    c.role = n ? n->role : ROLE_UNKNOWN;
    c.last = n ? n->last : 0;
    if (n && n->hasLoc) {
      c.hasLoc = true;
      c.lat = n->lat;
      c.lon = n->lon;
    }
    myCards.push_back(c);
  }
  if (onSaveLists) onSaveLists();
}

std::vector<Watch> Model::watches() {
  std::vector<Watch> out;
  auto add = [&](const std::string &name0, const std::string &key, int src) {
    Node *n = key.empty() ? nullptr : findKey(key);
    std::string nm = trim(n ? n->name.str() : name0);
    if (nm.size() < 2) return;
    for (auto &w : out)
      if (lower(w.name) == lower(nm)) return;
    out.push_back({key, nm, src});
  };
  for (auto &m : savedMentions) add(m.second, m.first, 0);
  for (auto &n : splitList(cfg.mentionNames)) add(n, "", 1);
  if (cfg.mentionMyNodes)
    for (auto &k : myKeys) {
      Node *n = findKey(k);
      if (n) add(n->name, k, 2);
    }
  return out;
}

const Watch *Model::watchFor(const std::string &key, const std::string &name) {
  static std::vector<Watch> cache;
  cache = watches();
  for (auto &w : cache)
    if ((!key.empty() && w.key == key) || lower(w.name) == lower(name)) return &w;
  return nullptr;
}

void Model::setMention(const std::string &key0, const std::string &name, bool on) {
  std::string key = lower(key0);
  auto it = std::find_if(savedMentions.begin(), savedMentions.end(), [&](auto &s) {
    return (!key.empty() && s.first == key) || (key.empty() && lower(s.second) == lower(name));
  });
  if (on && it == savedMentions.end()) savedMentions.push_back({key, name.substr(0, 32)});
  else if (!on && it != savedMentions.end()) savedMentions.erase(it);
  else return;
  if (onSaveLists) onSaveLists();
}

void Model::setMyCards(std::vector<MyNodeCard> cards) {
  int64_t now = nowMs ? nowMs() : 0;
  for (auto &c : cards) {
    // Directory last_seen is not a packet this radio heard. Quiet alerts stay on stampHeard.
    int64_t age = c.last ? now - c.last : INT64_MAX;
    c.status = age < 2 * 3600000LL ? 0 : age < 24 * 3600000LL ? 1 : 2;
  }
  myCards = std::move(cards);
}

}  // namespace st
