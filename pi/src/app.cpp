#include "app.hpp"

#include "ble_link.hpp"
#include "corescope.hpp"
#include "fake_radio.hpp"
#include "http.hpp"
#include "json.hpp"
#include "pmtiles.hpp"
#include "serial_link.hpp"
#include "store.hpp"
#include "util.hpp"
#include "weather.hpp"

#include "app/demo.h"
#include "app/platform.h"
#include "app/radio_bridge.h"
#include "core/chatlog.h"
#include "core/companion.h"
#include "core/sha256.h"

#include <csignal>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <unordered_set>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace app {

static std::atomic<bool> stopReq{false};
static std::atomic<int> gPort{0};
void requestStop() { stopReq = true; }
int boundPort() { return gPort.load(); }

static store::PiCfg cfg;
static st::Model model;
static st::Companion radio;
static st::Demo demo;
static FakeRadio fake;
static http::Server server;

static bool usingFake = false, usingSerial = false, usingBle = false;
static bool linkUp = false, fakeUp = false, demoSeeded = false;
static std::string linkMsg, csMsg = "Starting...", transportLabel = "off";
static int csConn = st::CONN_WAIT;
static int64_t csLastData = 0, csLastOk = 0;
static std::string csLastErr;
static int scopeHold = -1;  // demo screenshots: -1 follow the real state, 0 force offline, 1 force reachable
static std::string runningHost;
static int runningPort = 0;

static std::mutex pubMu;
static std::string pubState = "{\"t\":\"state\"}";
static std::string pubLive = "{\"t\":\"state\"}";
static std::string pubNodes = "{\"t\":\"nodes\",\"nodes\":[]}";
static uint64_t nodeRev = 0, publishedNodes = 0;
static bool nodesDirty = false;
static int64_t nodesSavedAt = 0;
static int restoredNodes = 0;
static bool loggedNodeLine = false;

struct PendingCmd {
  Json j;
  std::shared_ptr<std::atomic<bool>> done;
  std::shared_ptr<std::string> reply;
};
static std::string cmdReply = "{\"ok\":true}";
static std::mutex cmdMu;
static std::mutex cmdWaitMu;
static std::condition_variable cmdCv;
static std::deque<PendingCmd> cmds;

struct Toast {
  std::string text;
  bool ok = true;
  int64_t ts = 0;
};
static std::deque<Toast> toasts;

static std::mutex sessMu;
static std::vector<std::string> sessions;

struct Pack {
  std::string name, path;
  int fd = -1;
  PmPack pm;
  bool ok = false;
};
static std::vector<Pack> packs;

static bool endsWithPm(const std::string &path) { return path.size() > 8 && path.substr(path.size() - 8) == ".pmtiles"; }

static void toast(bool ok, const std::string &t) {
  if (t.empty()) return;
  toasts.push_back({t, ok, wallMs()});
  while (toasts.size() > 8) toasts.pop_front();
}

static std::shared_ptr<std::atomic<bool>> pushCmd(Json j, std::shared_ptr<std::string> reply = {}) {
  auto done = std::make_shared<std::atomic<bool>>(false);
  {
    std::lock_guard<std::mutex> g(cmdMu);
    if (cmds.size() < 200) cmds.push_back({std::move(j), done, std::move(reply)});
    else done->store(true);
  }
  return done;
}

static std::string randHex(size_t n) {
  uint8_t b[32];
  if (n > sizeof b) n = sizeof b;
  FILE *f = std::fopen("/dev/urandom", "rb");
  if (!f || std::fread(b, 1, n, f) != n) {
    if (f) std::fclose(f);
    for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(wallMs() >> (i % 8));
  } else std::fclose(f);
  return hexOf(b, n);
}

static bool pwEq(const std::string &a, const std::string &b) {
  size_t n = std::max(a.size(), b.size());
  unsigned d = (unsigned)(a.size() ^ b.size());
  for (size_t i = 0; i < n; i++) {
    unsigned char ca = i < a.size() ? (unsigned char)a[i] : 0;
    unsigned char cb = i < b.size() ? (unsigned char)b[i] : 0;
    d |= (unsigned)(ca ^ cb);
  }
  return d == 0;
}

static std::string cookieToken(const http::Request &req) {
  std::string c = req.hdr("cookie");
  auto p = c.find("meshtop=");
  if (p == std::string::npos) return "";
  std::string t = c.substr(p + 8);
  auto sc = t.find(';');
  if (sc != std::string::npos) t.resize(sc);
  while (!t.empty() && t.front() == ' ') t.erase(t.begin());
  return t;
}

static bool authed(const http::Request &req) {
  if (cfg.password.empty()) return true;
  std::string tok = cookieToken(req);
  std::string auth = req.hdr("authorization");
  if (startsWith(auth, "Bearer ")) tok = auth.substr(7);
  std::lock_guard<std::mutex> g(sessMu);
  return std::find(sessions.begin(), sessions.end(), tok) != sessions.end();
}

static std::string hostOnly(std::string h) {
  while (!h.empty() && h.front() == ' ') h.erase(h.begin());
  auto comma = h.find(',');
  if (comma != std::string::npos) h.resize(comma);
  while (!h.empty() && h.back() == ' ') h.pop_back();
  auto scheme = h.find("://");
  if (scheme != std::string::npos) h = h.substr(scheme + 3);
  auto slash = h.find('/');
  if (slash != std::string::npos) h.resize(slash);
  auto at = h.rfind('@');
  if (at != std::string::npos) h = h.substr(at + 1);
  if (!h.empty() && h.front() == '[') {
    auto br = h.find(']');
    if (br != std::string::npos) return h.substr(1, br - 1);
  }
  auto colon = h.rfind(':');
  if (colon != std::string::npos) h.resize(colon);
  for (char &c : h)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return h;
}
static bool originOk(const http::Request &req) {
  std::string o = req.hdr("origin");
  if (o.empty()) return true;
  std::string oh = hostOnly(o);
  if (oh.empty()) return true;
  // The public name, even when the proxy's Host is the upstream address.
  if (oh == "bs-meshtop.fl240.com") return true;
  std::string forwarded = hostOnly(req.hdr("x-forwarded-host"));
  std::string host = hostOnly(req.hdr("host"));
  if (!forwarded.empty() && oh == forwarded) return true;
  if (!host.empty() && oh == host) return true;
  return false;
}

static void loadPacks() {
  for (auto &p : packs)
    if (p.fd >= 0) ::close(p.fd);
  packs.clear();
  std::string root = store::dir() + "/maps";
  auto consider = [&](const std::string &path, const std::string &name) {
    if (packs.size() >= 4) return;
    if (!endsWithPm(path)) return;
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return;
    Pack pk;
    pk.name = name;
    pk.path = path;
    pk.fd = fd;
    pk.pm.name = name;
    pk.pm.read = [fd](uint64_t off, uint32_t len, uint8_t *dst) { return ::pread(fd, dst, len, (off_t)off) == (ssize_t)len; };
    pk.ok = pk.pm.open();
    if (!pk.ok) {
      std::fprintf(stderr, "[maps] %s: %s\n", path.c_str(), pk.pm.error.c_str());
      ::close(fd);
      return;
    }
    std::fprintf(stderr, "[maps] %s zoom %d-%d\n", name.c_str(), pk.pm.minZoom, pk.pm.maxZoom);
    packs.push_back(std::move(pk));
  };
  // The lambda captures fd by value after open, but the read closure captures the local fd.
  // Moving Pack moves the std::function which copied fd. Good.
  DIR *d = opendir(root.c_str());
  if (!d) return;
  while (auto *de = readdir(d)) {
    std::string name = de->d_name;
    if (name == "." || name == "..") continue;
    std::string p = root + "/" + name;
    if (name.size() > 8 && name.substr(name.size() - 8) == ".pmtiles") consider(p, name.substr(0, name.size() - 8));
    DIR *sub = opendir(p.c_str());
    if (!sub) continue;
    std::string nested = p + "/" + name + ".pmtiles";
    consider(nested, name);
    closedir(sub);
  }
  closedir(d);
}

static std::string sourceMode() {
  if (!model.cfg.useCoreScope) return "radio";
  if (!model.cfg.radioOn) return "corescope";
  return "both";
}

static Json settingsJson() {
  const st::Settings &s = cfg.s;
  Json o = Json::obj();
  o["server"] = Json::str(s.server);
  o["area"] = Json::str(s.area);
  o["radiusMi"] = Json::integer(s.radiusMi);
  o["watchRepeater"] = Json::str(s.watchRepeater);
  o["myNodesText"] = Json::str(s.myNodesText);
  o["keywords"] = Json::str(s.keywords);
  o["mentionNames"] = Json::str(s.mentionNames);
  o["mapStyle"] = Json::str(s.mapStyle);
  o["showControl"] = Json::boolean(s.showControl);
  o["alertMyNodes"] = Json::boolean(s.alertMyNodes);
  o["quietMin"] = Json::integer(s.quietMin);
  o["silentHours"] = Json::integer(s.silentHours);
  o["alertNewNodes"] = Json::boolean(s.alertNewNodes);
  o["mentionMyNodes"] = Json::boolean(s.mentionMyNodes);
  o["theme"] = Json::str(s.theme);
  o["radioOn"] = Json::boolean(s.radioOn);
  o["useCoreScope"] = Json::boolean(s.useCoreScope);
  o["source"] = Json::str(sourceMode());
  o["radioPin"] = Json::integer(s.radioPin);
  o["radioName"] = Json::str(s.radioName);
  o["chatsToSd"] = Json::boolean(s.chatsToSd);
  o["phoneMode"] = Json::boolean(s.phoneMode);
  o["alertSound"] = Json::boolean(s.alertSound);
  o["dmTries"] = Json::integer(s.dmTries < 1 ? 3 : s.dmTries > 8 ? 8 : s.dmTries);
  o["demo"] = Json::boolean(s.demo);
  o["mutedChannels"] = Json::str(s.mutedChannels);
  o["blockedSenders"] = Json::str(s.blockedSenders);
  o["regionCodes"] = Json::str(s.regionCodes);
  o["regionDefault"] = Json::str(s.regionDefault);
  o["regionChannels"] = Json::str(s.regionChannels);
  o["tz"] = Json::str(cfg.tz);
  o["listen"] = Json::str(cfg.listen);
  o["port"] = Json::integer(cfg.port);
  o["passwordSet"] = Json::boolean(!cfg.password.empty());
  o["transport"] = Json::str(cfg.transport);
  o["chatterScope"] = Json::str(cfg.chatterScope);
  o["traceMin"] = Json::integer(cfg.traceMin);
  o["traceClearAt"] = Json::integer(cfg.traceClearAt);
  o["serialDevice"] = Json::str(cfg.serialDevice);
  Json ports = Json::arr();
  for (auto &p : seriallink::listPorts()) ports.push(Json::str(p));
  if (!cfg.serialDevice.empty()) {
    bool listed = false;
    for (auto &p : ports.a)
      if (p.s == cfg.serialDevice) listed = true;
    if (!listed) ports.push(Json::str(cfg.serialDevice));
  }
  o["serialPorts"] = std::move(ports);
  o["wxOn"] = Json::boolean(cfg.wxOn);
  o["wxSource"] = Json::str(cfg.wxSource);
  o["wxLocation"] = Json::str(cfg.wxLocation);
  o["wxMqtt"] = Json::str(cfg.wxMqtt);
  o["wxDb"] = Json::str(cfg.wxDb);
  o["wxCall"] = Json::str(cfg.wxCall);
  o["wxTemplate"] = Json::str(cfg.wxTemplate);
  o["wxUnits"] = Json::str(cfg.wxUnits);
  o["wxChannel"] = Json::str(cfg.wxChannel);
  o["wxEvery"] = Json::integer(cfg.wxEvery);
  o["radioAddr"] = Json::str(cfg.radioAddr);
  o["runningListen"] = Json::str(runningHost + ":" + std::to_string(runningPort));
  return o;
}

static void syncMaskFromModel() {
  uint8_t m = 0;
  for (int i = 0; i < st::G_COUNT; i++)
    if (model.groupOn[i]) m |= (uint8_t)(1 << i);
  cfg.groupMask = m;
  cfg.s.showControl = model.groupOn[st::G_CONTROL];
  cfg.myNodes = model.savedMyNodes;
  cfg.mentions = model.savedMentions;
  cfg.s = model.cfg;
}

static void saveAll() {
  syncMaskFromModel();
  store::save(cfg);
}

static void saveNodeTable() {
  if (store::saveNodes(model)) {
    nodesDirty = false;
    nodesSavedAt = wallMs();
  }
}

static void fillDemoKeys() {
  if (!model.cfg.demo || !model.myKeys.empty()) return;
  int n = 0;
  for (auto &node : model.nodes) {
    if (node.role == st::ROLE_REPEATER && n < 3) {
      model.myKeys.push_back(node.key.str());
      n++;
    }
  }
}

static void refreshCards() {
  model.resolveMyNodes();
  fillDemoKeys();
  if (model.cfg.demo && !model.cfg.radioOnly()) demo.myCards(model, wallMs());
  else if (model.cfg.radioOnly()) st::radioOnlyCards(model);
  else if (!model.myKeys.empty()) corescope::requestHealth(model.myKeys);
}

// Frames from the fake radio are delivered on the main loop, not inside write(). The companion
// queues several commands from connected(); if the reply is handled before those queues run, it
// marks itself ready and never asks for channels.
static void pumpFake() {
  std::vector<uint8_t> f;
  int guard = 0;
  while (usingFake && fake.take(f) && guard++ < 400) radio.frame(f.data(), f.size());
}

static void radioWrite(const std::vector<uint8_t> &f) {
  if (usingFake) fake.write(f);
  else if (usingSerial) seriallink::write(f);
  else if (usingBle) blelink::write(f);
}

static std::string serialPath, bleName;

static std::string devLeaf(const std::string &path) {
  std::string p = path;
  char buf[512];
  ssize_t n = ::readlink(path.c_str(), buf, sizeof buf - 1);
  if (n > 0) {
    buf[n] = 0;
    p = buf;
  }
  auto slash = p.find_last_of('/');
  if (slash != std::string::npos) p = p.substr(slash + 1);
  return p;
}

static void onLink(bool up, const std::string &msg) {
  linkMsg = msg;
  if (usingBle) {
    auto to = msg.rfind(" to ");
    if (to != std::string::npos) {
      std::string name = msg.substr(to + 4);
      auto cut = name.find(" (");
      if (cut != std::string::npos) name = name.substr(0, cut);
      while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
      if (!name.empty()) bleName = name;
    }
  }
  if (usingFake) return;
  if (up && !linkUp) {
    radio.connected();
    linkUp = true;
  } else if (!up && linkUp) {
    radio.disconnected();
    linkUp = false;
  } else if (!up && radio.state != st::R_OFF) {
    radio.setState(usingBle || usingSerial ? st::R_SCANNING : st::R_OFF, msg);
  }
  if (!msg.empty() && !up) radio.setState(radio.state == st::R_OFF ? st::R_OFF : st::R_SCANNING, msg);
}

static void applyRadioLink() {
  if (cfg.s.demo || !cfg.s.radioOn) {
    usingSerial = usingBle = false;
    seriallink::configure(false, "");
    blelink::configure(false, (uint32_t)cfg.s.radioPin, cfg.s.radioName, cfg.radioAddr);
    if (cfg.s.demo) {
      usingFake = true;
      transportLabel = "fake";
      if (!fakeUp) {
        fake.arm([] { return wallMs(); });
        radio.connected();
        fakeUp = true;
        pumpFake();
        linkUp = true;
        linkMsg = "Fake radio (demo)";
      }
    } else {
      usingFake = false;
      fakeUp = false;
      transportLabel = "off";
      if (linkUp || radio.state != st::R_OFF) {
        radio.disconnected();
        radio.setState(st::R_OFF, "Radio off");
        linkUp = false;
      }
      linkMsg = "Radio off";
    }
    return;
  }
  if (fakeUp) {
    fakeUp = false;
    usingFake = false;
    radio.disconnected();
    linkUp = false;
  }
  usingFake = false;
  std::string mode = cfg.transport;
  bool serial = mode == "serial";
  bool ble = mode == "ble";
  if (mode == "auto" || mode.empty()) {
    auto found = seriallink::candidates(cfg.serialDevice);
    if (!found.empty()) {
      serial = true;
      cfg.serialDevice = found[0];
      // A USB companion is the reliable path on a Pi. Remember it so the next start does not sit on BLE.
      cfg.transport = "serial";
      std::fprintf(stderr, "[radio] USB companion at %s; radio link set to serial\n", cfg.serialDevice.c_str());
      store::save(cfg);
    } else ble = true;
  }
  usingSerial = serial;
  usingBle = ble && !serial;
  transportLabel = usingSerial ? "serial" : usingBle ? "ble" : "off";
  if (usingSerial) {
    blelink::configure(false, (uint32_t)cfg.s.radioPin, cfg.s.radioName, cfg.radioAddr);
    auto found = seriallink::candidates(cfg.serialDevice);
    std::string dev = !found.empty() ? found[0] : cfg.serialDevice;
    if (dev.empty()) dev = "/dev/ttyACM0";
    cfg.serialDevice = dev;
    // Reapplying settings must not put a finished handshake back to Opening.
    // The serial thread does not announce the port again when it is already open.
    bool sameOpen = linkUp && serialPath == dev && (radio.state == st::R_READY || radio.state == st::R_SYNCING || radio.handshakeHeard());
    serialPath = dev;
    seriallink::configure(true, dev);
    if (!sameOpen) radio.setState(st::R_CONNECTING, "Opening " + dev + "...");
  } else if (usingBle) {
    seriallink::configure(false, "");
    bool bleOpen = linkUp && (radio.state == st::R_READY || radio.state == st::R_SYNCING || radio.handshakeHeard());
    blelink::configure(true, (uint32_t)cfg.s.radioPin, cfg.s.radioName, cfg.radioAddr);
    if (!bleOpen) radio.setState(st::R_SCANNING, "Looking for your MeshCore radio...");
  } else {
    serialPath.clear();
    bleName.clear();
  }
}

static void pushCorescope() {
  corescope::configure({model.cfg.useCoreScope, model.cfg.demo, model.cfg.server, model.cfg.area});
}

static void enterDemo() {
  // A restart keeps the stations saved last time. Seeding again would wipe them
  // and the map would wait on the first fake packet.
  if (model.nodes.empty()) {
    model.feed.clear();
    model.messages.clear();
    demo.seed(model, wallMs());
  }
  demo.channels(model, wallMs());
  demoSeeded = true;
  nodeRev++;
  refreshCards();
}

static void applyAll(bool first) {
  if (cfg.s.radioOnly()) cfg.s.radioOn = true;
  bool wasDemo = model.cfg.demo;
  bool wasRO = model.cfg.radioOnly();
  model.cfg = cfg.s;
  model.savedMyNodes = cfg.myNodes;
  model.savedMentions = cfg.mentions;
  for (int i = 0; i < st::G_COUNT; i++) model.groupOn[i] = (cfg.groupMask & (1 << i)) != 0;
  model.groupOn[st::G_CONTROL] = cfg.s.showControl;
  if (!cfg.tz.empty()) {
    setenv("TZ", cfg.tz.c_str(), 1);
    tzset();
  }
  model.areaLabel = cfg.s.area;
  radio.leaveForPhone = cfg.s.phoneMode;
  radio.dmMaxTries = cfg.s.dmTries < 1 ? 1 : cfg.s.dmTries > 8 ? 8 : cfg.s.dmTries;
  cfg.s.dmTries = radio.dmMaxTries;
  if (cfg.s.demo && (!wasDemo || first)) enterDemo();
  else if (!cfg.s.demo && wasDemo && !first) {
    st::clearForSourceSwitch(model);
    demoSeeded = false;
    nodeRev++;
  }
  if (!cfg.s.demo && !first && cfg.s.radioOnly() != wasRO) {
    st::clearForSourceSwitch(model);
    nodeRev++;
    if (cfg.s.radioOnly()) st::bridgeContacts(model, radio, true);
  }
  model.resolveMyNodes();
  fillDemoKeys();
  pushCorescope();
  applyRadioLink();
  if (!first) {
    refreshCards();
    saveAll();
  }
}

static const char *connName() {
  if (model.cfg.demo) return "demo";
  if (model.cfg.radioOnly()) return linkUp ? "live" : "wait";
  if (csConn == st::CONN_LIVE) return "live";
  if (csConn == st::CONN_ERR) return "err";
  if (csConn == st::CONN_DEMO) return "demo";
  return "wait";
}

static std::string connMessage() {
  if (model.cfg.demo) return "Demo mode: fake network traffic and a fake companion radio";
  if (model.cfg.radioOnly()) return linkMsg.empty() ? "Radio only: CoreScope is off" : linkMsg;
  return csMsg;
}

static Json scopeJson() {
  int64_t now = wallMs();
  bool on = model.cfg.useCoreScope && !model.cfg.radioOnly();
  bool reachable = false;
  if (on) {
    if (scopeHold == 0) reachable = false;
    else if (scopeHold == 1) reachable = true;
    else if (model.cfg.demo) reachable = true;
    else reachable = csConn == st::CONN_LIVE;
  }
  std::string state = "off";
  if (!on) state = "off";
  else if (!reachable) state = "offline";
  else if (csLastData <= 0 || now - csLastData > 120000) state = "stale";
  else state = "live";
  Json o = Json::obj();
  o["on"] = Json::boolean(on);
  o["reachable"] = Json::boolean(reachable);
  o["state"] = Json::str(state);
  o["lastData"] = Json::integer(csLastData);
  o["lastOk"] = Json::integer(csLastOk);
  o["err"] = Json::str(csLastErr);
  return o;
}

static int hostTzOffsetMin(time_t sec) {
  std::tm loc{};
  localtime_r(&sec, &loc);
  std::tm asUtc = loc;
  time_t as = timegm(&asUtc);
  return (int)((as - sec) / 60);
}
static Json latlon(double la, double lo) {
  Json a = Json::arr();
  a.push(Json::num(la));
  a.push(Json::num(lo));
  return a;
}

static Json msgPaths(const st::RMsg &m) {
  Json arr = Json::arr();
  for (auto &p : m.paths) {
    Json e = Json::obj();
    e["direct"] = Json::boolean(p.direct);
    e["snr"] = Json::num(p.snr);
    e["rssi"] = Json::integer(p.rssi);
    e["noise"] = p.hasNoise ? Json::integer(p.noiseFloor) : Json::nul();
    e["hashBytes"] = Json::integer(p.hashBytes);
    e["at"] = Json::integer(p.at);
    Json hops = Json::arr();
    for (auto &h : p.hops) hops.push(Json::str(h));
    e["hops"] = std::move(hops);
    arr.push(std::move(e));
  }
  return arr;
}
static std::string attemptBlob(const st::RMsg &m) {
  std::string o;
  for (auto &a : m.attempts) {
    if (!o.empty()) o += ";";
    o += std::to_string(a.n) + "," + std::to_string(a.at) + "," + (a.flood ? "f" : "p") + ",";
    for (size_t i = 0; i < a.hops.size(); i++) {
      if (i) o += "+";
      o += a.hops[i];
    }
    o += "," + std::to_string(a.timeoutMs) + "," + a.result + "," + std::to_string(a.rttMs);
  }
  return o;
}
static void fillAttempts(st::RMsg &m, const std::string &blob) {
  m.attempts.clear();
  size_t a = 0;
  while (a < blob.size()) {
    size_t b = blob.find(';', a);
    std::string one = blob.substr(a, b == std::string::npos ? std::string::npos : b - a);
    std::vector<std::string> f;
    size_t p = 0;
    for (;;) {
      size_t q = one.find(',', p);
      f.push_back(one.substr(p, q == std::string::npos ? std::string::npos : q - p));
      if (q == std::string::npos) break;
      p = q + 1;
    }
    if (f.size() >= 6) {
      st::RMsg::Attempt at;
      at.n = std::atoi(f[0].c_str());
      at.at = std::atoll(f[1].c_str());
      at.flood = f[2] == "f";
      if (!f[3].empty()) {
        size_t h = 0;
        while (h < f[3].size()) {
          size_t k = f[3].find('+', h);
          at.hops.push_back(f[3].substr(h, k == std::string::npos ? std::string::npos : k - h));
          if (k == std::string::npos) break;
          h = k + 1;
        }
      }
      at.timeoutMs = std::atoll(f[4].c_str());
      at.result = f[5];
      if (f.size() >= 7) at.rttMs = std::atoll(f[6].c_str());
      m.attempts.push_back(std::move(at));
    }
    if (b == std::string::npos) break;
    a = b + 1;
  }
}
static st::ChatLine chatLineFrom(const st::Conv &c, const st::RMsg &m, bool withDelivery) {
  st::ChatLine l;
  l.isChannel = c.isChannel;
  l.chanName = c.isChannel ? c.title : "";
  l.dmKey = c.isChannel ? "" : c.key;
  l.title = c.title;
  l.who = m.who;
  l.text = m.text;
  l.ts = m.ts;
  l.mine = m.mine;
  l.hops = m.hops;
  l.hasSnr = m.hasSnr;
  l.snr = m.snr;
  if (withDelivery && m.mine) {
    l.hasDelivery = true;
    l.status = (int)m.status;
    l.tries = m.tries;
    l.tryMax = m.tryMax;
    l.rttMs = m.rttMs;
    l.heard = (int)m.heard.size();
    if (!c.isChannel) l.attempts = attemptBlob(m);
  }
  return l;
}
static void fillRadioMsg(Json &e, const st::RMsg &m) {
  e["id"] = Json::str(m.id);
  e["rev"] = Json::integer((long long)m.rev);
  e["who"] = Json::str(m.who);
  e["text"] = Json::str(m.text);
  e["ts"] = Json::integer(m.ts);
  e["sentTs"] = Json::integer(m.sentTs ? (int64_t)m.sentTs * 1000 : 0);
  e["mine"] = Json::boolean(m.mine);
  e["status"] = Json::integer((int)m.status);
  e["hops"] = Json::integer(m.hops);
  e["hashBytes"] = Json::integer(m.hashBytes);
  e["snr"] = m.hasSnr ? Json::num(m.snr) : Json::nul();
  e["rssi"] = m.hasRssi ? Json::integer(m.rssi) : Json::nul();
  e["noise"] = m.hasNoise ? Json::integer(m.noiseFloor) : Json::nul();
  e["heard"] = Json::integer((int)m.heard.size());
  e["paths"] = msgPaths(m);
  e["tries"] = Json::integer(m.tries);
  e["tryMax"] = Json::integer(m.tryMax);
  e["rttMs"] = Json::integer(m.rttMs);
  Json attempts = Json::arr();
  for (auto &a : m.attempts) {
    Json x = Json::obj();
    x["n"] = Json::integer(a.n);
    x["at"] = Json::integer(a.at);
    x["flood"] = Json::boolean(a.flood);
    Json hops = Json::arr();
    for (auto &h : a.hops) hops.push(Json::str(h));
    x["hops"] = std::move(hops);
    x["timeoutMs"] = Json::integer(a.timeoutMs);
    x["result"] = Json::str(a.result);
    x["rttMs"] = Json::integer(a.rttMs);
    attempts.push(std::move(x));
  }
  e["attempts"] = std::move(attempts);
}

static Json radioJson(bool withMsgs) {
  Json o = Json::obj();
  o["state"] = Json::str(st::radioStateName(radio.state));
  o["status"] = Json::str(radio.status);
  o["devName"] = Json::str(radio.devName.empty() ? (usingFake ? "Heltec-V4" : "") : radio.devName);
  o["selfName"] = Json::str(radio.selfName);
  o["selfKey"] = Json::str(radio.selfKey);
  o["fw"] = Json::str(radio.fwVersion);
  o["model"] = Json::str(radio.model);
  o["battMv"] = Json::integer(radio.battMv);
  o["freq"] = Json::num(radio.freqMHz);
  o["bw"] = Json::num(radio.bwKHz);
  o["sf"] = Json::integer(radio.sf);
  o["cr"] = Json::integer(radio.cr);
  o["txPower"] = Json::integer(radio.txPower);
  o["maxTx"] = Json::integer(radio.maxTxPower);
  o["locPolicy"] = Json::integer(radio.locPolicy);
  o["manualAdd"] = Json::integer(radio.manualAdd);
  o["maxContacts"] = Json::integer(radio.maxContacts);
  o["autoaddKnown"] = Json::boolean(radio.autoaddKnown);
  o["autoaddUnsupported"] = Json::boolean(radio.autoaddUnsupported);
  o["autoaddHopsKnown"] = Json::boolean(radio.autoaddHopsKnown);
  o["autoaddConfig"] = Json::integer(radio.autoaddConfig);
  o["autoaddMaxHops"] = Json::integer(radio.autoaddMaxHops);
  o["telemetry"] = Json::integer(radio.telemetry);
  o["hasLoc"] = Json::boolean(radio.hasSelfLoc);
  o["lat"] = Json::num(radio.selfLat);
  o["lon"] = Json::num(radio.selfLon);
  o["unread"] = Json::integer(radio.unreadTotal());
  o["fwCode"] = Json::integer(radio.fwCode);
  o["pathHashKnown"] = Json::boolean(radio.pathHashKnown);
  o["pathHashMode"] = Json::integer(radio.pathHashMode);
  o["pathHashBytes"] = Json::integer(radio.pathHashKnown ? radio.pathHashMode + 1 : 0);
  o["pathBytes"] = Json::integer(st::kPathBytes);
  o["transport"] = Json::str(transportLabel);
  o["link"] = Json::str(linkMsg);
  if (usingSerial) {
    o["device"] = Json::str(serialPath);
    o["deviceShort"] = Json::str(devLeaf(serialPath));
  } else if (usingBle) {
    o["device"] = Json::str(cfg.radioAddr);
    o["deviceShort"] = Json::str(!bleName.empty() ? bleName : radio.devName);
  } else {
    o["device"] = Json::str("");
    o["deviceShort"] = Json::str("");
  }
  {
  Json contacts = Json::arr();
  for (auto &c : radio.contacts) {
    Json e = Json::obj();
    e["key"] = Json::str(c.key.str());
    e["name"] = Json::str(c.name.str());
    e["type"] = Json::integer(c.type);
    e["fav"] = Json::boolean(c.fav());
    e["pathLen"] = Json::integer(c.pathLen);
    Json route = Json::arr();
    int routeHash = 0;
    if (c.raw.size() >= 1 + 32 + 3) {
      uint8_t pl = c.raw[1 + 32 + 2];
      if (pl != 0xFF) {
        routeHash = (pl >> 6) + 1;
        for (auto &h : radio.savedRoute(c.key.str())) route.push(Json::str(h));
      }
    }
    e["route"] = std::move(route);
    e["routeHash"] = Json::integer(routeHash);
    e["hasLoc"] = Json::boolean(c.hasLoc);
    e["lat"] = Json::num(c.lat);
    e["lon"] = Json::num(c.lon);
    int64_t heard = radio.heardPi(c.key.str());
    e["heard"] = Json::integer(heard);
    e["advert"] = Json::integer(c.lastAdvert);
    e["last"] = Json::integer(heard);
    contacts.push(std::move(e));
  }
  o["contacts"] = std::move(contacts);
  }
  if (withMsgs) {
  Json heard = Json::arr();
  for (auto &d : radio.discovered) {
    if (radio.contactByPrefix(d.key)) continue;
    Json e = Json::obj();
    e["key"] = Json::str(d.key);
    e["name"] = Json::str(d.name);
    e["type"] = Json::integer(d.type);
    e["at"] = Json::integer(d.at);
    e["hasLoc"] = Json::boolean(d.hasLoc);
    heard.push(std::move(e));
  }
  o["discovered"] = std::move(heard);
  }
  Json chans = Json::arr();
  for (auto &c : radio.channels) {
    Json e = Json::obj();
    e["idx"] = Json::integer(c.idx);
    e["name"] = Json::str(c.name);
    e["kind"] = Json::integer((int)c.kind);
    if (withMsgs) e["share"] = Json::str(c.shareLink());
    chans.push(std::move(e));
  }
  o["channels"] = std::move(chans);
  Json convs = Json::arr();
  for (auto &c : radio.convs) {
    Json e = Json::obj();
    e["id"] = Json::str(c.id);
    e["title"] = Json::str(c.title);
    e["channel"] = Json::boolean(c.isChannel);
    e["key"] = Json::str(c.key);
    e["unread"] = Json::integer(c.unread);
    e["last"] = Json::integer(c.lastTs);
    if (withMsgs) {
      Json msgs = Json::arr();
      for (auto &m : c.msgs) {
        Json mm = Json::obj();
        fillRadioMsg(mm, m);
        msgs.push(std::move(mm));
      }
      e["msgs"] = std::move(msgs);
    }
    convs.push(std::move(e));
  }
  o["convs"] = std::move(convs);
  Json tr = Json::obj();
  tr["waiting"] = Json::boolean(radio.trace.waiting);
  tr["done"] = Json::boolean(radio.trace.done);
  tr["failed"] = Json::boolean(radio.trace.failed);
  tr["note"] = Json::str(radio.trace.note);
  tr["target"] = Json::str(radio.trace.target);
  tr["viaSaved"] = Json::boolean(radio.trace.viaSaved);
  tr["heardHops"] = Json::integer(radio.trace.heardHops);
  tr["started"] = Json::integer(radio.trace.started);
  tr["finished"] = Json::integer(radio.trace.finished);
  tr["turnAt"] = Json::integer(radio.trace.turnAt);
  tr["finalSnr"] = Json::num(radio.trace.finalSnr);
  Json route = Json::arr();
  for (auto &h : radio.trace.route) route.push(Json::str(h));
  tr["route"] = std::move(route);
  Json sn = Json::arr();
  for (float s : radio.trace.snrs) sn.push(Json::num(s));
  tr["snrs"] = std::move(sn);
  o["trace"] = std::move(tr);
  Json disc = Json::obj();
  disc["running"] = Json::boolean(radio.discovery.running);
  disc["done"] = Json::boolean(radio.discovery.done);
  disc["failed"] = Json::boolean(radio.discovery.failed);
  disc["note"] = Json::str(radio.discovery.note);
  disc["started"] = Json::integer(radio.discovery.started);
  disc["until"] = Json::integer(radio.discovery.until);
  Json found = Json::arr();
  for (auto &n : radio.discovery.found) {
    Json e = Json::obj();
    e["key"] = Json::str(n.key);
    e["type"] = Json::integer(n.type);
    e["they"] = Json::num(n.theyHear);
    e["we"] = Json::num(n.weHear);
    e["rssi"] = Json::integer(n.rssi);
    e["at"] = Json::integer(n.at);
    found.push(std::move(e));
  }
  disc["found"] = std::move(found);
  o["discovery"] = std::move(disc);
  Json path = Json::obj();
  path["key"] = Json::str(radio.pathDisc.key);
  path["waiting"] = Json::boolean(radio.pathDisc.waiting);
  path["done"] = Json::boolean(radio.pathDisc.done);
  path["failed"] = Json::boolean(radio.pathDisc.failed);
  path["note"] = Json::str(radio.pathDisc.note);
  Json out = Json::arr(), back = Json::arr();
  for (auto &h : radio.pathDisc.out) out.push(Json::str(h));
  for (auto &h : radio.pathDisc.back) back.push(Json::str(h));
  path["out"] = std::move(out);
  path["back"] = std::move(back);
  path["foundAt"] = Json::integer(radio.pathDisc.foundAt);
  o["path"] = std::move(path);
  if (withMsgs) {
  Json remote = Json::obj();
  for (auto &kv : radio.remote) {
    Json e = Json::obj();
    e["loggedIn"] = Json::boolean(kv.second.loggedIn);
    e["admin"] = Json::boolean(kv.second.isAdmin);
    e["loginFailed"] = Json::boolean(kv.second.loginFailed);
    e["hasStats"] = Json::boolean(kv.second.hasStats);
    e["battMv"] = Json::integer(kv.second.battMv);
    e["noise"] = Json::integer(kv.second.noiseFloor);
    e["uptime"] = Json::integer(kv.second.upSecs);
    e["recv"] = Json::integer(kv.second.recv);
    e["sent"] = Json::integer(kv.second.sent);
    e["lastSnr"] = Json::num(kv.second.lastSnr);
    Json neigh = Json::arr();
    for (auto &n : kv.second.neigh) {
      Json x = Json::obj();
      x["prefix"] = Json::str(n.prefix);
      x["ago"] = Json::integer(n.secsAgo);
      x["snr"] = Json::num(n.snr);
      std::string nm = radio.nameForHop(n.prefix);
      x["name"] = Json::str(nm);
      neigh.push(std::move(x));
    }
    e["neigh"] = std::move(neigh);
    Json cli = Json::arr();
    for (auto &line : kv.second.cli) cli.push(Json::str(line));
    e["cli"] = std::move(cli);
    remote[kv.first] = std::move(e);
  }
  o["remote"] = std::move(remote);
  }
  Json stj = Json::obj();
  stj["battMv"] = Json::integer(radio.stats.battMv);
  stj["uptime"] = Json::integer(radio.stats.upSecs);
  stj["noiseKnown"] = Json::boolean(radio.stats.radio && radio.stats.noiseValid);
  stj["noiseReported"] = Json::boolean(radio.stats.radio);
  stj["noise"] = radio.stats.noiseValid ? Json::integer(radio.stats.noiseFloor) : Json::nul();
  stj["noiseRaw"] = radio.stats.radio ? Json::integer(radio.stats.noiseRaw) : Json::nul();
  stj["noiseHex"] = Json::str(radio.stats.noiseHex);
  stj["lastRssi"] = Json::integer(radio.stats.lastRssi);
  stj["lastSnr"] = Json::num(radio.stats.lastSnr);
  stj["recv"] = Json::integer(radio.stats.recv);
  stj["sent"] = Json::integer(radio.stats.sent);
  stj["txAir"] = Json::integer(radio.stats.txAirSecs);
  stj["rxAir"] = Json::integer(radio.stats.rxAirSecs);
  o["stats"] = std::move(stj);
  return o;
}

static std::string pubRaw = "{\"t\":\"raw\",\"full\":true,\"items\":[]}";
static int64_t sentPktSeq = 0;

static Json pktJson(const st::Model::PktLog &it) {
  Json e = Json::obj();
  e["seq"] = Json::integer(it.seq);
  e["ts"] = Json::integer(it.ts);
  e["src"] = Json::str(it.src);
  e["type"] = Json::str(it.type);
  e["from"] = Json::str(it.from);
  e["to"] = Json::str(it.to);
  e["hops"] = Json::str(it.hops);
  e["hex"] = Json::str(it.hex);
  e["detail"] = Json::str(it.detail);
  e["snr"] = it.hasSnr ? Json::num(it.snr) : Json::nul();
  e["rssi"] = it.hasRssi ? Json::integer(it.rssi) : Json::nul();
  e["noise"] = it.hasNoise ? Json::integer(it.noiseFloor) : Json::nul();
  e["key"] = Json::str(it.key);
  Json path = Json::arr();
  for (auto &ll : it.path) path.push(latlon(ll.lat, ll.lon));
  e["path"] = std::move(path);
  return e;
}

static bool pktKept(const st::Model::PktLog &it) {
  return cfg.pktClearAt <= 0 || it.ts > cfg.pktClearAt;
}

static Json packetArray(size_t cap) {
  // Radio rows are older than the CoreScope flood, so "the newest cap rows"
  // used to omit every companion packet. Always include the radio slice.
  std::vector<const st::Model::PktLog *> radio, other;
  for (auto &it : model.pktLog) {
    if (!pktKept(it)) continue;
    if (it.src == "radio") radio.push_back(&it);
    else other.push_back(&it);
  }
  if (other.size() > cap) other.erase(other.begin(), other.begin() + (other.size() - cap));
  std::vector<const st::Model::PktLog *> all;
  all.reserve(radio.size() + other.size());
  all.insert(all.end(), radio.begin(), radio.end());
  all.insert(all.end(), other.begin(), other.end());
  std::sort(all.begin(), all.end(), [](const st::Model::PktLog *a, const st::Model::PktLog *b) { return a->seq < b->seq; });
  Json arr = Json::arr();
  for (auto *it : all) arr.push(pktJson(*it));
  return arr;
}

static Json feedItem(const st::Route &r) {
  Json e = Json::obj();
  e["ts"] = Json::integer(r.ts);
  e["group"] = Json::str(st::groupName(r.group));
  char col[16];
  std::snprintf(col, sizeof col, "#%06X", st::groupColor(r.group));
  e["color"] = Json::str(col);
  e["label"] = Json::str(r.label);
  e["who"] = Json::str(r.who);
  e["txt"] = Json::str(r.txt);
  e["obs"] = Json::str(r.obs);
  e["hops"] = Json::integer(r.hops);
  e["snr"] = r.hasSnr ? Json::num(r.snr) : Json::nul();
  e["rssi"] = r.hasRssi ? Json::integer(r.rssi) : Json::nul();
  e["noise"] = r.hasNoise ? Json::integer(r.noiseFloor) : Json::nul();
  e["mine"] = Json::boolean(r.mine);
  e["sender"] = Json::str(r.senderKey);
  e["src"] = Json::str(r.src);
  if (!r.legs.empty()) {
    Json legs = Json::arr();
    for (auto &lg : r.legs) {
      Json x = Json::obj();
      x["lat"] = Json::num(lg.lat);
      x["lon"] = Json::num(lg.lon);
      x["dash"] = Json::boolean(lg.dash);
      x["name"] = Json::str(lg.name);
      x["key"] = Json::str(lg.key);
      legs.push(std::move(x));
    }
    e["legs"] = std::move(legs);
  }
  Json pts = Json::arr();
  bool keepPts = true;
  if (cfg.traceClearAt > 0 && r.ts <= cfg.traceClearAt) keepPts = false;
  if (cfg.traceMin > 0 && wallMs() - r.ts > (int64_t)cfg.traceMin * 60000LL) keepPts = false;
  if (keepPts)
    for (auto &p : r.pts) pts.push(latlon(p.lat, p.lon));
  e["pts"] = std::move(pts);
  return e;
}

static Json regionSuggestions();
static Json buildState(bool full) {
  Json o = Json::obj();
  o["t"] = Json::str("state");
#ifndef MESHTOP_BUILD
#define MESHTOP_BUILD "dev"
#endif
  o["v"] = Json::str(std::string("3.1.4-pi+") + MESHTOP_BUILD);
  o["wsClients"] = Json::integer(server.wsStats().clients);
  o["now"] = Json::integer(wallMs());
  o["conn"] = Json::str(connName());
  o["connMsg"] = Json::str(connMessage());
  o["scope"] = scopeJson();
  o["source"] = Json::str(sourceMode());
  o["ppm"] = Json::integer(model.pktPerMin(wallMs()));
  o["linesSeen"] = Json::integer(model.linesSeen);
  o["linesDrawn"] = Json::integer(model.linesDrawn);
  o["linesUnresolved"] = Json::integer(model.linesUnresolved);
  o["linesOutside"] = Json::integer(model.linesOutside);
  o["nodesKnown"] = Json::integer((int)model.nodes.size());
  o["center"] = latlon(model.center.lat, model.center.lon);
  o["area"] = Json::str(model.areaLabel.empty() ? model.cfg.area : model.areaLabel);
  o["radiusMi"] = Json::integer(model.cfg.radiusMi);
  o["settings"] = settingsJson();
  o["regionSuggest"] = regionSuggestions();
  o["traceClearAt"] = Json::integer(cfg.traceClearAt);
  o["pktClearAt"] = Json::integer(cfg.pktClearAt);
  o["nodeClearAt"] = Json::integer(cfg.nodeClearAt);
  o["pktSeq"] = Json::integer(model.pktSeq);
  o["weather"] = weather::statusJson(wallMs());
  o["noiseKnown"] = Json::boolean(radio.stats.radio && radio.stats.noiseValid);
  o["noiseFloor"] = radio.stats.noiseValid ? Json::integer(radio.stats.noiseFloor) : Json::nul();
  if (full) {
    Json sig = Json::arr();
    size_t sigFrom = model.sig.size() > 60 ? model.sig.size() - 60 : 0;
    for (size_t i = sigFrom; i < model.sig.size(); i++) {
      auto &s = model.sig[i];
      Json e = Json::obj();
      e["ts"] = Json::integer(s.ts);
      e["rssi"] = Json::integer(s.rssi);
      e["snr"] = s.hasSnr ? Json::num(s.snr) : Json::nul();
      e["noise"] = s.hasNoise ? Json::integer(s.noise) : Json::nul();
      e["key"] = Json::str(s.key);
      sig.push(std::move(e));
    }
    o["sig"] = std::move(sig);
  }
  Json groups = Json::arr();
  for (int i = 0; i < st::G_COUNT; i++) groups.push(Json::boolean(model.groupOn[i]));
  o["groups"] = std::move(groups);
  // The live socket does not carry the feed. Path geometry for a busy mesh is
  // larger than one frame should be; new rows go out as small deltas.
  if (full) {
    Json feed = Json::arr();
    for (auto &r : model.feed) feed.push(feedItem(r));
    o["feed"] = std::move(feed);
  }
  Json ch = Json::arr();
  Json hist = Json::obj();
  // Radio-only: Chatter is the companion's own channels (CMD_GET_CHANNEL), not CoreScope.
  if (!model.cfg.useCoreScope) {
    bool slotSeen[40] = {};
    auto addHist = [&](const std::string &name, const st::Conv *cv) {
      if (!full || !cv) return;
      Json arr = Json::arr();
      for (auto &m : cv->msgs) {
        Json e = Json::obj();
        fillRadioMsg(e, m);
        arr.push(std::move(e));
      }
      hist[st::lower(name)] = arr;
      if (name != st::lower(name)) hist[name] = std::move(arr);
    };
    for (auto &c : radio.channels) {
      if (c.idx >= 0 && c.idx < 40) slotSeen[c.idx] = true;
      const st::Conv *cv = radio.conv("c:" + std::to_string(c.idx));
      Json e = Json::obj();
      e["hash"] = Json::str(c.name);
      e["name"] = Json::str(c.name);
      e["idx"] = Json::integer(c.idx);
      std::string last, who;
      int64_t ts = 0;
      int n = 0;
      if (cv && !cv->msgs.empty()) {
        auto &m = cv->msgs.back();
        last = m.text;
        if (!full && last.size() > 48) last.resize(48);
        who = m.who;
        ts = m.ts;
        n = (int)cv->msgs.size();
      }
      e["last"] = Json::str(last);
      e["who"] = Json::str(who);
      e["count"] = Json::integer(n);
      e["ts"] = Json::integer(ts);
      e["unread"] = Json::integer(cv ? cv->unread : 0);
      ch.push(std::move(e));
      addHist(c.name, cv);
    }
    for (auto &cv : radio.convs) {
      if (!cv.isChannel || (cv.chIdx >= 0 && cv.chIdx < 40 && slotSeen[cv.chIdx])) continue;
      Json e = Json::obj();
      e["hash"] = Json::str(cv.title);
      e["name"] = Json::str(cv.title.empty() ? (cv.chIdx == 0 ? "Public" : "Channel " + std::to_string(cv.chIdx)) : cv.title);
      e["idx"] = Json::integer(cv.chIdx);
      e["last"] = Json::str([&] {
        if (cv.msgs.empty()) return std::string();
        std::string t = cv.msgs.back().text;
        if (!full && t.size() > 48) t.resize(48);
        return t;
      }());
      e["who"] = Json::str(cv.msgs.empty() ? "" : cv.msgs.back().who);
      e["count"] = Json::integer((int)cv.msgs.size());
      e["ts"] = Json::integer(cv.lastTs);
      e["unread"] = Json::integer(cv.unread);
      ch.push(std::move(e));
      addHist(e.strv("name"), &cv);
    }
  } else {
    for (auto &c : model.channels) {
      Json e = Json::obj();
      e["hash"] = Json::str(c.hash);
      e["name"] = Json::str(c.name);
      e["last"] = Json::str([&] {
        std::string t = c.last;
        if (!full && t.size() > 48) t.resize(48);
        return t;
      }());
      e["who"] = Json::str(c.who);
      e["count"] = Json::integer(c.count);
      e["ts"] = Json::integer(c.ts);
      e["unread"] = Json::integer(c.unread);
      ch.push(std::move(e));
    }
    if (full)
      for (auto &kv : model.messages) {
        Json arr = Json::arr();
        for (auto &m : kv.second) {
          Json e = Json::obj();
          e["id"] = Json::str(m.id);
          e["who"] = Json::str(m.who);
          e["text"] = Json::str(m.text);
          e["ts"] = Json::integer(m.ts);
          e["hops"] = Json::integer(m.hops);
          e["snr"] = m.hasSnr ? Json::num(m.snr) : Json::nul();
          e["rep"] = Json::integer(m.rep);
          arr.push(std::move(e));
        }
        hist[kv.first] = std::move(arr);
      }
  }
  o["channels"] = std::move(ch);
  if (full) o["histories"] = std::move(hist);
  Json alerts = Json::arr();
  for (auto &a : model.alerts) {
    Json e = Json::obj();
    e["kind"] = Json::integer((int)a.kind);
    e["title"] = Json::str(a.title);
    e["body"] = Json::str(a.body);
    e["channel"] = Json::str(a.channel);
    e["key"] = Json::str(a.key);
    e["ts"] = Json::integer(a.ts);
    e["hasLoc"] = Json::boolean(a.hasLoc);
    e["lat"] = Json::num(a.lat);
    e["lon"] = Json::num(a.lon);
    alerts.push(std::move(e));
    if (alerts.a.size() >= 20) break;
  }
  o["alerts"] = std::move(alerts);
  if (!full) {
    o["radio"] = radioJson(false);
    o["compact"] = Json::boolean(true);
    time_t sec = (time_t)(wallMs() / 1000);
    std::tm g{};
    localtime_r(&sec, &g);
    char clk[16];
    std::snprintf(clk, sizeof clk, "%02d:%02d:%02d", g.tm_hour, g.tm_min, g.tm_sec);
    o["clock"] = Json::str(clk);
    o["tzOff"] = Json::integer(hostTzOffsetMin(sec));
    o["chatRev"] = Json::integer((long long)radio.chatRev);
    o["nodeRev"] = Json::integer((long long)nodeRev);
    Json sent = Json::obj();
    sent["channel"] = Json::boolean(radio.lastSend.channel);
    sent["idx"] = Json::integer(radio.lastSend.idx);
    sent["name"] = Json::str(radio.lastSend.name);
    sent["len"] = Json::integer(radio.lastSend.len);
    sent["result"] = Json::str(radio.lastSend.result);
    if (usingFake) {
      sent["radioIdx"] = Json::integer(fake.lastChIdx);
      sent["radioLen"] = Json::integer(fake.lastChLen);
    }
    o["lastSend"] = std::move(sent);
    Json ts = Json::arr();
    for (auto &t : toasts) {
      Json e = Json::obj();
      e["text"] = Json::str(t.text);
      e["ok"] = Json::boolean(t.ok);
      e["ts"] = Json::integer(t.ts);
      ts.push(std::move(e));
    }
    o["toasts"] = std::move(ts);
    return o;
  }
  Json cards = Json::arr();
  for (auto &c : model.myCards) {
    Json e = Json::obj();
    e["key"] = Json::str(c.key);
    e["name"] = Json::str(c.name);
    e["role"] = Json::str(st::roleName(c.role));
    int64_t piHeard = radio.heardPi(c.key);
    e["last"] = Json::integer(piHeard);
    e["snr"] = c.hasSnr ? Json::num(c.avgSnr) : Json::nul();
    e["today"] = Json::integer(c.today);
    e["observers"] = Json::integer(c.observers);
    e["status"] = Json::integer(c.status);
    e["hasLoc"] = Json::boolean(c.hasLoc);
    e["lat"] = Json::num(c.lat);
    e["lon"] = Json::num(c.lon);
    cards.push(std::move(e));
  }
  o["myNodes"] = std::move(cards);
  Json saved = Json::arr();
  for (auto &n : model.savedMyNodes) {
    Json e = Json::obj();
    e["key"] = Json::str(n.first);
    e["name"] = Json::str(n.second);
    saved.push(std::move(e));
  }
  o["savedNodes"] = std::move(saved);
  Json obs = Json::arr();
  for (auto &ob : model.observers) {
    if (cfg.nodeClearAt > 0 && ob.last <= cfg.nodeClearAt) continue;
    Json e = Json::obj();
    e["id"] = Json::str(ob.id);
    e["name"] = Json::str(ob.name);
    e["iata"] = Json::str(ob.iata);
    e["hasLoc"] = Json::boolean(ob.hasLoc);
    e["lat"] = Json::num(ob.lat);
    e["lon"] = Json::num(ob.lon);
    e["pkh"] = Json::integer(ob.pkh);
    e["last"] = Json::integer(ob.last);
    obs.push(std::move(e));
  }
  o["observers"] = std::move(obs);
  o["radio"] = radioJson(full);
  if (!full) o["compact"] = Json::boolean(true);
  time_t sec = (time_t)(wallMs() / 1000);
  std::tm g{};
  localtime_r(&sec, &g);
  char clk[16];
  std::snprintf(clk, sizeof clk, "%02d:%02d:%02d", g.tm_hour, g.tm_min, g.tm_sec);
  o["clock"] = Json::str(clk);
  o["tzOff"] = Json::integer(hostTzOffsetMin(sec));
  Json maps = Json::arr();
  for (auto &p : packs)
    if (p.ok) maps.push(Json::str(p.name));
  o["maps"] = std::move(maps);
  Json ts = Json::arr();
  for (auto &t : toasts) {
    Json e = Json::obj();
    e["text"] = Json::str(t.text);
    e["ok"] = Json::boolean(t.ok);
    e["ts"] = Json::integer(t.ts);
    ts.push(std::move(e));
  }
  o["toasts"] = std::move(ts);
  o["nodeRev"] = Json::integer((long long)nodeRev);
  Json sent = Json::obj();
  sent["channel"] = Json::boolean(radio.lastSend.channel);
  sent["idx"] = Json::integer(radio.lastSend.idx);
  sent["name"] = Json::str(radio.lastSend.name);
  sent["len"] = Json::integer(radio.lastSend.len);
  sent["result"] = Json::str(radio.lastSend.result);
  if (usingFake) {
    sent["radioIdx"] = Json::integer(fake.lastChIdx);
    sent["radioLen"] = Json::integer(fake.lastChLen);
  }
  o["lastSend"] = std::move(sent);
  o["pktLogged"] = Json::integer((long long)model.pktLog.size());
  o["pktFromRadio"] = Json::integer(model.pktFromRadio);
  o["pktFromCore"] = Json::integer(model.pktFromCore);
  o["pktFromOther"] = Json::integer(model.pktFromOther);
  return o;
}

static std::string buildNodes() {
  Json o = Json::obj();
  o["t"] = Json::str("nodes");
  o["rev"] = Json::integer((long long)nodeRev);
  o["nodeClearAt"] = Json::integer(cfg.nodeClearAt);
  Json arr = Json::arr();
  int n = 0;
  // Hops on a radio-heard path need an icon even when the 50 km walk did not
  // mark them heard. Clear nodes still hides a station it already removed.
  std::unordered_set<std::string> onRadioPath;
  for (auto &r : model.feed) {
    if (r.src != "radio") continue;
    for (auto &lg : r.legs)
      if (!lg.key.empty()) onRadioPath.insert(lg.key);
  }
  for (auto &node : model.nodes) {
    if (!node.hasLoc) continue;
    // Clear nodes is applied here so the first page load, the poll, and the
    // websocket snapshot all omit markers heard at or before the cutoff.
    // The companion itself stays; it is the station, not a heard remote node.
    bool self = !radio.selfKey.empty() && node.key.str() == radio.selfKey;
    // Directory rows with no packet or advert stay off the map. A CoreScope
    // activity time is not a radio hear, and a radio hear time is not required
    // for a CoreScope marker.
    bool radioShow = node.heardRadio && (cfg.nodeClearAt <= 0 || node.last > cfg.nodeClearAt);
    bool scopeShow = node.scopeLast > 0 && (cfg.nodeClearAt <= 0 || node.scopeLast > cfg.nodeClearAt);
    // A contact with a position is a map node even when this Pi has not heard it.
    // listedAt is the Pi clock, clamped by Clear nodes, never the radio's contact time.
    bool contactShow = node.fromContact && (cfg.nodeClearAt <= 0 || node.listedAt > cfg.nodeClearAt);
    bool hadHear = node.heardRadio || node.scopeLast > 0;
    bool cleared = cfg.nodeClearAt > 0 && hadHear && !radioShow && !scopeShow;
    bool pathPin = !cleared && onRadioPath.count(node.key.str()) > 0;
    if (!self && !radioShow && !scopeShow && !pathPin && !contactShow) continue;
    if (++n > 8000) break;
    Json e = Json::arr();
    e.push(Json::str(node.key.str()));
    e.push(Json::str(node.name.str()));
    e.push(Json::str(st::roleName(node.role)));
    e.push(Json::num(node.lat));
    e.push(Json::num(node.lon));
    e.push(Json::integer(node.last));
    const char *nsrc = radioShow && scopeShow ? "both" : radioShow ? "radio" : scopeShow ? "corescope" : contactShow ? "contact" : "path";
    e.push(Json::str(nsrc));
    e.push(Json::integer(node.scopeLast));
    e.push(Json::integer(node.listedAt));
    arr.push(std::move(e));
  }
  o["nodes"] = std::move(arr);
  Json book = Json::arr();
  for (auto &node : model.nodes) {
    if (node.role != st::ROLE_REPEATER && node.role != st::ROLE_ROOM) continue;
    Json e = Json::arr();
    e.push(Json::str(node.key.str()));
    e.push(Json::str(node.name.str()));
    e.push(node.hasLoc ? Json::num(node.lat) : Json::nul());
    e.push(node.hasLoc ? Json::num(node.lon) : Json::nul());
    e.push(Json::str(st::roleName(node.role)));
    e.push(Json::integer(node.heardRadio ? node.last : 0));
    e.push(Json::integer(node.dirSeen));
    book.push(std::move(e));
  }
  o["hopBook"] = std::move(book);
  return o.dump();
}

static std::unordered_map<std::string, std::string> chatSeen;
static bool chatPrimed = false;
static std::unordered_set<std::string> feedSeen;
static bool feedPrimed = false;

static std::string chatDelta() {
  struct Row {
    std::string key, fp;
    Json item;
    bool changed = false;
  };
  std::vector<Row> rows;
  for (auto &c : radio.convs) {
    for (auto &m : c.msgs) {
      Row r;
      r.key = c.id + "|" + std::to_string(m.ts) + "|" + m.who + "|" + (m.mine ? "1" : "0") + "|" + m.text;
      r.fp = std::to_string((int)m.status) + ":" + std::to_string(m.heard.size()) + ":" + std::to_string(m.tries) + ":" +
             std::to_string(m.rttMs) + ":" + std::to_string(m.hops) + ":" + std::to_string(m.paths.size()) + ":" +
             std::to_string(m.attempts.size()) + ":" + (m.attempts.empty() ? "" : m.attempts.back().result) + ":" +
             std::to_string(m.rev);
      auto it = chatSeen.find(r.key);
      r.changed = chatPrimed && (it == chatSeen.end() || it->second != r.fp);
      if (r.changed) {
        r.item = Json::obj();
        fillRadioMsg(r.item, m);
        r.item["conv"] = Json::str(c.id);
        r.item["title"] = Json::str(c.title);
        r.item["channel"] = Json::boolean(c.isChannel);
      }
      rows.push_back(std::move(r));
    }
  }
  Json items = Json::arr();
  int sent = 0;
  if (chatPrimed) {
    for (auto &r : rows) {
      if (!r.changed || sent >= 12) continue;
      items.push(std::move(r.item));
      r.changed = false;
      sent++;
    }
  }
  std::unordered_map<std::string, std::string> next;
  for (auto &r : rows) {
    if (r.changed) {
      auto it = chatSeen.find(r.key);
      if (it != chatSeen.end()) next[r.key] = it->second;
    } else next[r.key] = r.fp;
  }
  chatSeen = std::move(next);
  chatPrimed = true;
  if (items.a.empty()) return "";
  Json o = Json::obj();
  o["t"] = Json::str("chat");
  o["items"] = std::move(items);
  return o.dump();
}

static std::string feedKeyOf(const st::Route &r) {
  return std::to_string(r.ts) + "|" + r.who + "|" + r.txt + "|" + r.label + "|" + r.src + "|" + std::to_string(r.pts.size());
}

static std::string feedDelta() {
  std::vector<std::pair<std::string, size_t>> fresh;
  std::unordered_set<std::string> now;
  for (size_t i = 0; i < model.feed.size(); i++) {
    std::string k = feedKeyOf(model.feed[i]);
    now.insert(k);
    if (feedPrimed && !feedSeen.count(k)) fresh.push_back({k, i});
  }
  Json items = Json::arr();
  int n = 0;
  for (auto &f : fresh) {
    if (n >= 6) break;
    items.push(feedItem(model.feed[f.second]));
    feedSeen.insert(f.first);
    n++;
  }
  if (!feedPrimed) feedSeen = now;
  else {
    for (auto it = feedSeen.begin(); it != feedSeen.end();) {
      if (!now.count(*it)) it = feedSeen.erase(it);
      else ++it;
    }
  }
  feedPrimed = true;
  if (items.a.empty()) return "";
  Json o = Json::obj();
  o["t"] = Json::str("feed");
  o["items"] = std::move(items);
  std::string s = o.dump();
  if (s.size() > 24 * 1024) return "";
  return s;
}

static void publish(bool nodesToo) {
  Json state = buildState(true);
  state["packetsFull"] = Json::boolean(true);
  Json all = packetArray(500);
  state["packets"] = all;
  state["raw"] = std::move(all);
  std::string full = state.dump();
  std::string live = buildState(false).dump();
  std::string nd;
  // The directory is ~130 KB. Sending it on every heard-node tick filled the
  // socket. Once a second is enough; the queue also keeps only the latest copy.
  static int64_t nextNodesAt = 0;
  bool nodesDue = nodesToo || (publishedNodes != nodeRev && wallMs() >= nextNodesAt);
  if (nodesDue) {
    nd = buildNodes();
    nextNodesAt = wallMs() + 1000;
  }
  std::string delta;
  Json newer = Json::arr();
  int64_t upto = sentPktSeq;
  int took = 0;
  for (auto &it : model.pktLog) {
    if (it.seq <= sentPktSeq || !pktKept(it)) continue;
    if (took >= 15) break;
    newer.push(pktJson(it));
    if (it.seq > upto) upto = it.seq;
    took++;
  }
  if (!newer.a.empty()) {
    sentPktSeq = upto;
    Json d = Json::obj();
    d["t"] = Json::str("raw");
    d["full"] = Json::boolean(false);
    d["items"] = std::move(newer);
    delta = d.dump();
    if (delta.size() > 24 * 1024) delta.clear();
  }
  std::string chat = chatDelta();
  std::string feed = feedDelta();
  static uint32_t lastPacketLog = 0;
  if (model.linesSeen < lastPacketLog) lastPacketLog = 0;
  if (model.linesSeen > 0 && (lastPacketLog == 0 || model.linesSeen >= lastPacketLog + 25)) {
    size_t keptRadio = 0, keptOther = 0;
    for (auto &row : model.pktLog) (row.src == "radio" ? keptRadio : keptOther)++;
    // "kept" is the ring in memory (500 other + 120 radio), not a count of packets accepted.
    // CoreScope rows keep rotating after 500. seen / corescope / radio are the totals.
    std::fprintf(stderr, "[packets] seen %u kept %zu (other %zu/500, radio %zu/120) corescope %u radio %u other %u\n",
                 model.linesSeen, model.pktLog.size(), keptOther, keptRadio, model.pktFromCore, model.pktFromRadio,
                 model.pktFromOther);
    lastPacketLog = model.linesSeen;
  }
  {
    std::lock_guard<std::mutex> g(pubMu);
    pubState = full;
    pubLive = live;
    pubRaw.clear();
    if (!nd.empty()) {
      pubNodes = nd;
      publishedNodes = nodeRev;
    }
  }
  // Directory, chat history, and the packet log stay on HTTP. This socket
  // carries a small state plus deltas that each fit in one frame.
  server.broadcast(live);
  if (!chat.empty() && chat.size() <= 24 * 1024) server.broadcast(chat);
  if (!feed.empty() && feed.size() <= 24 * 1024) server.broadcast(feed);
  if (!delta.empty() && delta.size() <= 24 * 1024) server.broadcast(delta);
}

static int groupIndex(std::string n) {
  for (char &c : n)
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
  for (int i = 0; i < st::G_COUNT; i++)
    if (n == st::groupName((st::Group)i)) return i;
  return -1;
}

static void setSource(const std::string &mode) {
  bool was = model.cfg.radioOnly();
  cfg.s.useCoreScope = mode != "radio";
  cfg.s.radioOn = mode != "corescope";
  if (cfg.s.radioOnly()) cfg.s.radioOn = true;
  model.cfg.useCoreScope = cfg.s.useCoreScope;
  model.cfg.radioOn = cfg.s.radioOn;
  if (!model.cfg.demo && model.cfg.radioOnly() != was) {
    st::clearForSourceSwitch(model);
    nodeRev++;
    if (model.cfg.radioOnly()) {
      st::bridgeContacts(model, radio, true);
      if (radio.state == st::R_READY) model.markDirectoryReady();
    }
  }
  pushCorescope();
  applyRadioLink();
  refreshCards();
  saveAll();
  toast(true, mode == "radio" ? "Radio only. CoreScope is off." : mode == "corescope" ? "CoreScope only. Radio is off." : "CoreScope and your radio.");
}

static bool hexTo16(const std::string &hex, uint8_t out[16]) {
  if (hex.size() < 32) return false;
  for (int i = 0; i < 16; i++) {
    char b[3] = {hex[i * 2], hex[i * 2 + 1], 0};
    out[i] = (uint8_t)std::strtol(b, nullptr, 16);
  }
  return true;
}

static void pushWeatherCfg() {
  weather::Cfg c;
  c.on = cfg.wxOn;
  c.source = cfg.wxSource;
  c.location = cfg.wxLocation;
  c.mqtt = cfg.wxMqtt;
  c.db = cfg.wxDb;
  c.callsign = cfg.wxCall;
  c.templ = cfg.wxTemplate;
  c.units = cfg.wxUnits == "metric" ? "metric" : "us";
  c.channel = cfg.wxChannel;
  c.everyMin = cfg.wxEvery < 5 ? 5 : cfg.wxEvery;
  weather::setCfg(c);
}

static std::string wxChannelName(std::string name) {
  for (char &ch : name)
    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
  if (name.empty()) name = "#weather";
  if (name[0] != '#') name = "#" + name;
  return name;
}

static void wxPump(int64_t now) {
  weather::tick(now);
  std::string channel, line;
  if (!weather::takeSend(now, channel, line)) return;
  if (radio.state != st::R_READY && radio.state != st::R_SYNCING) {
    weather::noteResult(false, "radio not connected");
    return;
  }
  std::string want = wxChannelName(channel);
  int idx = -1;
  for (auto &ch : radio.channels)
    if (wxChannelName(ch.name) == want) idx = ch.idx;
  if (idx < 0) {
    if (!radio.addHashtagChannel(want)) weather::noteResult(false, "couldn't join " + want);
    else weather::noteResult(false, "joining " + want);
    return;
  }
  if (!radio.sendText("c:" + std::to_string(idx), line)) weather::noteResult(false, "couldn't send the beacon");
  else weather::noteResult(true, "sent");
}

static std::string normRegion(std::string s) {
  while (!s.empty() && std::isspace((unsigned char)s.front())) s.erase(s.begin());
  while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
  if (!s.empty() && s[0] == '#') s.erase(s.begin());
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  if (s == "*") return s;
  if (s.empty() || s.size() > 30) return "";
  if (s.front() == '-' || s.back() == '-') return "";
  for (char c : s) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    if (!ok) return "";
  }
  return s;
}
static std::vector<std::string> splitCodes(const std::string &s) {
  std::vector<std::string> out;
  std::string cur;
  for (char ch : s) {
    if (ch == ',') {
      if (!cur.empty()) out.push_back(cur);
      cur.clear();
    } else if (ch != ' ') cur.push_back((char)std::tolower((unsigned char)ch));
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}
static std::string joinCodes(const std::vector<std::string> &v) {
  std::string o;
  for (auto &c : v) {
    if (!o.empty()) o.push_back(',');
    o += c;
  }
  return o;
}
static std::map<std::string, std::string> regionMap(const std::string &s) {
  std::map<std::string, std::string> m;
  size_t i = 0;
  while (i < s.size()) {
    size_t bar = s.find('|', i);
    std::string part = s.substr(i, bar == std::string::npos ? std::string::npos : bar - i);
    i = bar == std::string::npos ? s.size() : bar + 1;
    auto eq = part.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    m[part.substr(0, eq)] = part.substr(eq + 1);
  }
  return m;
}
static std::string regionJoin(const std::map<std::string, std::string> &m) {
  std::string o;
  for (auto &kv : m) {
    if (!o.empty()) o.push_back('|');
    o += kv.first;
    o.push_back('=');
    o += kv.second;
  }
  return o;
}
static bool knownCode(const std::string &code) {
  if (code.empty() || code == "*") return code == "*";
  for (auto &c : splitCodes(cfg.s.regionCodes))
    if (c == code) return true;
  return false;
}
static void ensureCode(const std::string &code) {
  if (code.empty() || code == "*") return;
  auto codes = splitCodes(cfg.s.regionCodes);
  for (auto &c : codes)
    if (c == code) return;
  codes.push_back(code);
  cfg.s.regionCodes = joinCodes(codes);
}
static void normalizeRegionList() {
  auto codes = splitCodes(cfg.s.regionCodes);
  std::vector<std::string> out;
  out.push_back("*");
  auto push = [&](const std::string &code) {
    if (code.empty() || code == "*") return;
    for (auto &x : out)
      if (x == code) return;
    out.push_back(code);
  };
  for (auto &c : codes) push(normRegion(c));
  if (!cfg.s.regionDefault.empty() && cfg.s.regionDefault != "*") push(normRegion(cfg.s.regionDefault));
  for (auto &kv : regionMap(cfg.s.regionChannels)) push(normRegion(kv.second));
  cfg.s.regionCodes = joinCodes(out);
}
static Json regionSuggestions() {
  Json a = Json::arr();
  bool on = model.cfg.useCoreScope && !model.cfg.radioOnly();
  bool reachable = false;
  if (on) {
    if (scopeHold == 0) reachable = false;
    else if (scopeHold == 1 || model.cfg.demo) reachable = true;
    else reachable = csConn == st::CONN_LIVE;
  }
  if (!reachable) return a;
  double radius = cfg.s.radiusMi > 0 ? (double)cfg.s.radiusMi : 60;
  auto have = splitCodes(cfg.s.regionCodes);
  auto known = [&](const std::string &code) {
    for (auto &c : have)
      if (c == code) return true;
    return false;
  };
  std::vector<std::string> got;
  for (auto &n : model.nodes) {
    if (n.role != st::ROLE_REPEATER && n.role != st::ROLE_ROOM) continue;
    if (!n.hasLoc || n.floodScopes.empty()) continue;
    if (st::milesBetween(model.center, st::LatLon{n.lat, n.lon}) > radius) continue;
    size_t at = 0;
    while (at < n.floodScopes.size() && got.size() < 12) {
      size_t comma = n.floodScopes.find(',', at);
      std::string code = n.floodScopes.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
      if (!code.empty() && code != "*" && !known(code)) {
        bool dup = false;
        for (auto &g : got)
          if (g == code) dup = true;
        if (!dup) got.push_back(code);
      }
      if (comma == std::string::npos) break;
      at = comma + 1;
    }
    if (got.size() >= 12) break;
  }
  for (auto &c : got) a.push(Json::str(c));
  return a;
}
static void regionKey(const std::string &code, uint8_t key[16]) { st::hashtagKey("#" + code, key); }
static void planForCode(const std::string &code, bool followDefault, int &mode, uint8_t key[16], bool &scoped) {
  mode = 0;
  scoped = false;
  memset(key, 0, 16);
  if (radio.fwCode < 8) return;
  const std::string &d = cfg.s.regionDefault;
  bool defNamed = !d.empty() && d != "*";
  if (followDefault) {
    if (radio.fwCode >= 11) {
      if (d == "*") {
        mode = radio.fwCode >= 12 ? 3 : 1;
        scoped = false;
      } else {
        mode = 1;
        scoped = defNamed;
      }
      return;
    }
    if (d.empty() || d == "*") {
      mode = 1;
      return;
    }
    mode = 2;
    scoped = true;
    regionKey(d, key);
    return;
  }
  if (code.empty() || code == "*") {
    if (code == "*" && radio.fwCode >= 12 && defNamed) {
      mode = 3;
      return;
    }
    if (code == "*" && radio.fwCode >= 11 && radio.fwCode < 12 && defNamed) {
      mode = 1;
      scoped = true;
      return;
    }
    mode = 1;
    return;
  }
  mode = 2;
  scoped = true;
  regionKey(code, key);
}
static void syncFloodPlans() {
  int mode = 0;
  uint8_t key[16];
  bool scoped = false;
  planForCode("", true, mode, key, scoped);
  radio.setFloodDefault(mode, key, scoped);
  radio.clearChannelScopes();
  for (auto &kv : regionMap(cfg.s.regionChannels)) {
    planForCode(kv.second, false, mode, key, scoped);
    radio.setChannelScope(kv.first, mode, key, scoped);
  }
}
static void pushDeviceDefault() {
  if (radio.fwCode < 11) return;
  const std::string &d = cfg.s.regionDefault;
  if (d.empty() || d == "*") {
    radio.setDeviceFloodScope("", nullptr, false);
    return;
  }
  uint8_t key[16];
  regionKey(d, key);
  radio.setDeviceFloodScope(d, key, true);
}
static void rememberRegions() {
  normalizeRegionList();
  model.cfg.regionCodes = cfg.s.regionCodes;
  model.cfg.regionDefault = cfg.s.regionDefault;
  model.cfg.regionChannels = cfg.s.regionChannels;
  saveAll();
  syncFloodPlans();
}

static void handleCmd(const Json &j) {
  std::string op = j.strv("op");
  if (op == "hb") return;
  if (op == "source") {
    setSource(j.strv("mode", "both"));
    return;
  }
  if (op == "settings") {
    const Json *s = j.find("settings");
    const Json &p = s && s->isObj() ? *s : j;
    auto str = [&](const char *k, std::string &dst) {
      if (p.find(k)) dst = p.strv(k);
    };
    auto boolean = [&](const char *k, bool &dst) {
      if (p.find(k)) dst = p.boolv(k, dst);
    };
    auto integer = [&](const char *k, int &dst) {
      if (p.find(k)) dst = p.intv(k, dst);
    };
    str("server", cfg.s.server);
    str("area", cfg.s.area);
    integer("radiusMi", cfg.s.radiusMi);
    str("watchRepeater", cfg.s.watchRepeater);
    str("myNodesText", cfg.s.myNodesText);
    str("keywords", cfg.s.keywords);
    str("mentionNames", cfg.s.mentionNames);
    str("mapStyle", cfg.s.mapStyle);
    if (p.find("traceMin")) cfg.traceMin = std::max(0, p.intv("traceMin", cfg.traceMin));
    boolean("showControl", cfg.s.showControl);
    boolean("alertMyNodes", cfg.s.alertMyNodes);
    integer("quietMin", cfg.s.quietMin);
    integer("silentHours", cfg.s.silentHours);
    boolean("alertNewNodes", cfg.s.alertNewNodes);
    boolean("mentionMyNodes", cfg.s.mentionMyNodes);
    str("theme", cfg.s.theme);
    boolean("chatsToSd", cfg.s.chatsToSd);
    boolean("phoneMode", cfg.s.phoneMode);
    boolean("alertSound", cfg.s.alertSound);
    if (p.find("dmTries")) {
      int n = p.intv("dmTries", cfg.s.dmTries);
      if (n < 1) n = 1;
      if (n > 8) n = 8;
      cfg.s.dmTries = n;
    }
    boolean("demo", cfg.s.demo);
    str("mutedChannels", cfg.s.mutedChannels);
    str("blockedSenders", cfg.s.blockedSenders);
    str("tz", cfg.tz);
    str("radioName", cfg.s.radioName);
    str("transport", cfg.transport);
    if (p.find("serialDevice")) cfg.serialDevice = p.strv("serialDevice");
    if (p.find("listen")) cfg.listen = p.strv("listen", cfg.listen);
    if (p.find("port")) cfg.port = p.intv("port", cfg.port);
    if (p.find("radioPin")) cfg.s.radioPin = p.intv("radioPin", cfg.s.radioPin);
    if (p.find("password")) {
      cfg.password = p.strv("password");
      std::lock_guard<std::mutex> g(sessMu);
      sessions.clear();
    }
    if (p.boolv("clearPassword", false)) {
      cfg.password.clear();
      std::lock_guard<std::mutex> g(sessMu);
      sessions.clear();
    }
    boolean("wxOn", cfg.wxOn);
    str("wxSource", cfg.wxSource);
    str("wxLocation", cfg.wxLocation);
    str("wxMqtt", cfg.wxMqtt);
    str("wxDb", cfg.wxDb);
    str("wxCall", cfg.wxCall);
    str("wxTemplate", cfg.wxTemplate);
    str("wxUnits", cfg.wxUnits);
    str("wxChannel", cfg.wxChannel);
    if (p.find("wxEvery")) {
      int every = p.intv("wxEvery", cfg.wxEvery);
      cfg.wxEvery = every < 5 ? 5 : every;
    }
    if (cfg.wxSource != "file" && cfg.wxSource != "mqtt" && cfg.wxSource != "sqlite") cfg.wxSource = "http";
    if (cfg.wxUnits != "metric") cfg.wxUnits = "us";
    pushWeatherCfg();
    if (p.find("source")) {
      std::string mode = p.strv("source");
      cfg.s.useCoreScope = mode != "radio";
      cfg.s.radioOn = mode != "corescope";
    }
    if (cfg.port < 1 || cfg.port > 65535) cfg.port = 8787;
    if (cfg.listen.empty()) cfg.listen = "0.0.0.0";
    while (!cfg.s.server.empty() && cfg.s.server.back() == '/') cfg.s.server.pop_back();
    applyAll(false);
    toast(true, "Settings saved");
    return;
  }
  if (op == "filter") {
    int g = j.find("group") && j.find("group")->isNum() ? j.intv("group", -1) : groupIndex(j.strv("group"));
    if (g >= 0 && g < st::G_COUNT) {
      model.groupOn[g] = j.boolv("on", true);
      if (g == st::G_CONTROL) model.cfg.showControl = model.groupOn[g];
      saveAll();
    }
    return;
  }
  if (op == "mynode") {
    model.setMyNode(j.strv("key"), j.strv("name"), j.boolv("on", true));
    refreshCards();
    return;
  }
  if (op == "mention") {
    model.setMention(j.strv("key"), j.strv("name"), j.boolv("on", true));
    return;
  }
  if (op == "mute") {
    model.setMuted(j.strv("channel"), j.boolv("on", true));
    cfg.s.mutedChannels = model.cfg.mutedChannels;
    saveAll();
    return;
  }
  if (op == "block") {
    model.setBlocked(j.strv("name"), j.boolv("on", true));
    cfg.s.blockedSenders = model.cfg.blockedSenders;
    saveAll();
    toast(true, j.boolv("on", true) ? "Blocked " + j.strv("name") : "Unblocked " + j.strv("name"));
    return;
  }
  if (op == "dropMsg") {
    std::string who = j.strv("who"), text = j.strv("text");
    int64_t ts = j.intv("ts", 0);
    auto dropMsg = [&](st::RMsg &m) {
      return m.who == who && m.text == text && (ts == 0 || m.ts == ts || (m.sentTs && (int64_t)m.sentTs * 1000 == ts));
    };
    for (auto &cv : radio.convs) {
      cv.msgs.erase(std::remove_if(cv.msgs.begin(), cv.msgs.end(), dropMsg), cv.msgs.end());
    }
    for (auto &kv : model.messages) {
      kv.second.erase(std::remove_if(kv.second.begin(), kv.second.end(), [&](const st::ChatMsg &m) {
        return m.who == who && m.text == text && (ts == 0 || m.ts == ts);
      }), kv.second.end());
    }
    if (!radio.selfKey.empty()) {
      std::string path = store::chatPath(radio.selfKey);
      auto lines = st::chatParseAll(store::readFile(path));
      std::string kept;
      for (auto &l : lines) {
        if (l.who == who && l.text == text && (ts == 0 || l.ts == ts)) continue;
        kept += st::chatLineEncode(l);
      }
      FILE *f = std::fopen(path.c_str(), "wb");
      if (f) {
        if (!kept.empty()) std::fwrite(kept.data(), 1, kept.size(), f);
        std::fclose(f);
      }
    }
    toast(true, "Message removed from this Pi");
    return;
  }
  if (op == "chatterScope") {
    std::string v = j.strv("scope");
    cfg.chatterScope = (v == "radio" || v == "area") ? v : "all";
    saveAll();
    return;
  }
  if (op == "history") {
    std::string name = j.strv("channel");
    if (!model.cfg.useCoreScope) return;  // radio channels are already in the companion's conversations
    if (model.cfg.demo) demo.history(model, name, wallMs());
    else corescope::requestHistory(name, j.strv("hash"));
    return;
  }
  if (op == "search") {
    if (!model.cfg.demo && model.cfg.useCoreScope) corescope::requestSearch(j.strv("q"));
    return;
  }
  if (op == "testalert") {
    model.testAlert();
    return;
  }
  if (op == "wxNow") {
    pushWeatherCfg();
    weather::requestSend();
    weather::tick(wallMs());
    wxPump(wallMs());
    toast(true, "Weather beacon checked");
    return;
  }
  if (op == "pin") {
    cfg.s.radioPin = j.intv("pin", cfg.s.radioPin);
    model.cfg.radioPin = cfg.s.radioPin;
    saveAll();
    if (usingBle) blelink::configure(true, (uint32_t)cfg.s.radioPin, cfg.s.radioName, cfg.radioAddr);
    radio.setPin((uint32_t)cfg.s.radioPin);
    toast(true, "PIN saved");
    return;
  }
  if (op == "forget") {
    cfg.radioAddr.clear();
    saveAll();
    blelink::forget();
    toast(true, "Forgot the paired radio");
    return;
  }
  if (op == "transport") {
    cfg.transport = j.strv("mode", cfg.transport);
    if (j.find("device")) cfg.serialDevice = j.strv("device");
    applyRadioLink();
    saveAll();
    return;
  }
  if (op == "opendm") {
    if (st::RContact *c = radio.contactByPrefix(j.strv("key"))) {
      radio.openDm(*c);
    } else {
      toast(false, "That contact isn't on the radio");
    }
    return;
  }
  if (op == "rename") {
    if (!radio.renameContact(j.strv("key"), j.strv("name"))) toast(false, "Couldn't rename that contact");
    return;
  }
  if (op == "region") {
    if (radio.fwCode < 8) {
      toast(false, "This radio's firmware does not support region scopes");
      return;
    }
    std::string action = j.strv("action");
    if (action == "add") {
      std::string code = normRegion(j.strv("code"));
      if (code.empty()) {
        toast(false, "Region codes are lowercase letters, numbers, and hyphens");
        return;
      }
      ensureCode(code);
      rememberRegions();
      toast(true, "Added region " + code);
      return;
    }
    if (action == "remove") {
      std::string code = normRegion(j.strv("code"));
      if (code == "*") {
        toast(false, "* stays. It means unscoped");
        return;
      }
      auto codes = splitCodes(cfg.s.regionCodes);
      codes.erase(std::remove(codes.begin(), codes.end(), code), codes.end());
      if (code != "*") cfg.s.regionCodes = joinCodes(codes);
      if (cfg.s.regionDefault == code) cfg.s.regionDefault.clear();
      auto ch = regionMap(cfg.s.regionChannels);
      for (auto it = ch.begin(); it != ch.end();) {
        if (it->second == code) it = ch.erase(it);
        else ++it;
      }
      cfg.s.regionChannels = regionJoin(ch);
      rememberRegions();
      if (cfg.s.regionDefault.empty()) pushDeviceDefault();
      toast(true, "Removed region " + code);
      return;
    }
    if (action == "default") {
      std::string code = j.strv("code");
      if (!code.empty()) code = normRegion(code);
      if (!code.empty() && code != "*" && !knownCode(code)) {
        toast(false, "That region is not in the list");
        return;
      }
      cfg.s.regionDefault = code;
      rememberRegions();
      pushDeviceDefault();
      toast(true, code.empty() ? "Default region cleared" : code == "*" ? "Floods are unscoped" : "Default region is " + code);
      return;
    }
    if (action == "channel") {
      std::string name = j.strv("name");
      std::string code = j.strv("code");
      if (!code.empty()) code = normRegion(code);
      if (name.empty()) return;
      if (!code.empty() && code != "*" && !knownCode(code)) {
        toast(false, "That region is not in the list");
        return;
      }
      auto ch = regionMap(cfg.s.regionChannels);
      if (code.empty()) ch.erase(name);
      else ch[name] = code;
      cfg.s.regionChannels = regionJoin(ch);
      rememberRegions();
      toast(true, code.empty() ? name + " follows the default region" : code == "*" ? name + " is unscoped" : name + " region is " + code);
      return;
    }
    return;
  }
  if (op == "send") {
    syncFloodPlans();
    std::string id = j.strv("conv");
    if (id.empty() && !j.strv("key").empty()) {
      if (st::RContact *c = radio.contactByPrefix(j.strv("key"))) {
        radio.openDm(*c);
        id = "d:" + c->key.str().substr(0, 12);
      }
    }
    bool ok = radio.sendText(id, j.strv("text"));
    if (!ok) toast(false, "Couldn't send that");
    if (!ok) {
      cmdReply = std::string("{\"ok\":false,\"error\":\"") + (radio.lastSend.result.empty() ? "Couldn't send that" : radio.lastSend.result) + "\"}";
      return;
    }
    Json reply = Json::obj();
    reply["ok"] = Json::boolean(true);
    if (st::Conv *c = radio.conv(id))
      if (!c->msgs.empty()) {
        Json m = Json::obj();
        fillRadioMsg(m, c->msgs.back());
        m["conv"] = Json::str(c->id);
        m["title"] = Json::str(c->title);
        m["channel"] = Json::boolean(c->isChannel);
        reply["msg"] = std::move(m);
      }
    cmdReply = reply.dump();
    return;
  }
  if (op == "markread") {
    radio.markRead(j.strv("conv"));
    return;
  }
  if (op == "advert") {
    syncFloodPlans();
    radio.sendAdvert(j.boolv("flood", true));
    return;
  }
  if (op == "sync") {
    radio.syncNow();
    return;
  }
  if (op == "clock") {
    radio.setClock();
    return;
  }
  if (op == "autoadd") {
    radio.setAutoAdd(j.boolv("on", true));
    return;
  }
  if (op == "autoaddconfig") {
    uint8_t types = 0;
    if (j.boolv("chat", false)) types |= 0x02;
    if (j.boolv("repeater", false)) types |= 0x04;
    if (j.boolv("room", false)) types |= 0x08;
    if (j.boolv("sensor", false)) types |= 0x10;
    radio.setContactPolicy(j.boolv("on", false), types, j.boolv("overwrite", false), j.intv("maxHops", 0));
    return;
  }
  if (op == "contactsRemove") {
    if (const Json *keys = j.find("keys")) {
      for (auto &k : keys->a)
        if (k.isStr() && !k.s.empty()) radio.removeContact(k.s);
    } else radio.removeContact(j.strv("key"));
    return;
  }
  if (op == "contactAdd") {
    radio.addDiscovered(j.strv("key"));
    return;
  }
  if (op == "contactAddKey") {
    radio.addContact(j.strv("key"), j.strv("name"), (uint8_t)j.intv("type", 1));
    return;
  }
  if (op == "share") {
    radio.shareContact(j.strv("key"));
    return;
  }
  if (op == "trace") {
    if (!radio.traceRoute(j.strv("key"))) toast(false, "Can't trace that contact");
    return;
  }
  if (op == "tracepath") {
    std::vector<std::string> hops;
    const Json *a = j.find("hops");
    if (a && a->isArr())
      for (auto &x : a->a)
        if (x.isStr() && !x.s.empty()) hops.push_back(x.s);
    if (!radio.traceHops(hops, j.intv("bytes", 0), j.boolv("mirror", true)))
      toast(false, radio.trace.note.empty() ? "Can't trace that route" : radio.trace.note);
    return;
  }
  if (op == "findpathlog") {
    std::string line = j.strv("line");
    for (char &c : line)
      if (c == '\n' || c == '\r') c = ' ';
    if (line.size() > 1800) line.resize(1800);
    if (!line.empty()) std::fprintf(stderr, "[findpath] %s\n", line.c_str());
    return;
  }
  if (op == "discover") {
    if (!radio.discover()) toast(false, "Can't ask who hears you right now");
    return;
  }
  if (op == "path") {
    if (!radio.discoverPath(j.strv("key"))) toast(false, "Can't look for a route to that contact");
    return;
  }
  if (op == "login") {
    radio.login(j.strv("key"), j.strv("password"));
    return;
  }
  if (op == "statusreq") {
    radio.requestStatus(j.strv("key"));
    return;
  }
  if (op == "neigh") {
    radio.requestNeighbours(j.strv("key"));
    return;
  }
  if (op == "cli") {
    radio.sendCli(j.strv("key"), j.strv("cmd"));
    return;
  }
  if (op == "fav") {
    radio.setFavorite(j.strv("key"), j.boolv("on", true));
    return;
  }
  if (op == "remove") {
    radio.removeContact(j.strv("key"));
    return;
  }
  if (op == "resetpath") {
    radio.resetPath(j.strv("key"));
    return;
  }
  if (op == "setpath") {
    std::vector<std::string> hops;
    const Json *a = j.find("hops");
    if (a && a->isArr())
      for (auto &x : a->a)
        if (x.isStr() && !x.s.empty()) hops.push_back(x.s);
    radio.setOutPath(j.strv("key"), hops);
    return;
  }
  if (op == "dropChan") {
    std::string id = j.strv("conv"), name = j.strv("name");
    for (auto &cv : radio.convs)
      if (cv.id == id || (!name.empty() && cv.isChannel && strcasecmp(cv.title.c_str(), name.c_str()) == 0)) cv.msgs.clear();
    if (!name.empty()) model.messages.erase(model.chKey(name));
    if (!radio.selfKey.empty()) {
      std::string path = store::chatPath(radio.selfKey);
      auto lines = st::chatParseAll(store::readFile(path));
      std::string kept;
      for (auto &l : lines) {
        if (!name.empty() && l.isChannel && strcasecmp(l.chanName.c_str(), name.c_str()) == 0) continue;
        if (!id.empty() && !l.isChannel && id == "d:" + l.dmKey.substr(0, std::min<size_t>(12, l.dmKey.size()))) continue;
        kept += st::chatLineEncode(l);
      }
      FILE *f = std::fopen(path.c_str(), "wb");
      if (f) {
        if (!kept.empty()) std::fwrite(kept.data(), 1, kept.size(), f);
        std::fclose(f);
      }
    }
    toast(true, "Message history removed from this Pi");
    return;
  }
  if (op == "stats") {
    radio.requestStats();
    return;
  }
  if (op == "dropws" && model.cfg.demo) {
    server.dropClients();
    return;
  }
  if (op == "pathscript" && model.cfg.demo) {
    std::string mode = j.strv("mode");
    fake.pathScript = mode == "fail" ? 1 : 0;
    fake.pathEstMs = j.intv("ms", fake.pathScript ? 800 : 30000);
    if (fake.pathEstMs < 200) fake.pathEstMs = 200;
    return;
  }
  if (op == "injectheard" && model.cfg.demo) {
    st::Conv *cv = nullptr;
    for (auto &c : radio.convs)
      if (c.isChannel && !c.msgs.empty() && c.msgs.back().mine) cv = &c;
    if (!cv)
      for (auto &c : radio.convs)
        if (c.isChannel) {
          for (auto &m : c.msgs)
            if (m.mine) cv = &c;
        }
    if (!cv) {
      toast(false, "No outgoing channel message to mark");
      return;
    }
    for (int i = (int)cv->msgs.size() - 1; i >= 0; --i) {
      if (!cv->msgs[i].mine) continue;
      st::Repeat r;
      r.hop = "ab";
      r.hops = 1;
      r.at = wallMs();
      cv->msgs[i].heard.push_back(r);
      if (cv->msgs[i].status == st::MS_SENDING) cv->msgs[i].status = st::MS_SENT;
      if (radio.onDelivery) radio.onDelivery(*cv, cv->msgs[i]);
      break;
    }
    return;
  }
  if (op == "injectchan" && model.cfg.demo) {
    st::RMsg m;
    m.who = j.strv("who");
    if (m.who.empty()) m.who = "bot";
    m.text = j.strv("text");
    if (m.text.empty()) m.text = "ack";
    m.mine = false;
    m.sentTs = (uint32_t)(wallMs() / 1000) - (uint32_t)j.intv("senderAgo", 3600);
    m.ts = wallMs();
    radio.noteDemoChannel(j.intv("idx", 0), j.strv("name", "Public"), m);
    return;
  }
  if (op == "injectdm" && model.cfg.demo) {
    st::RContact *c = radio.contactByPrefix(j.strv("key"));
    if (!c || c->key.size() < 12) {
      toast(false, "That contact isn't on the radio");
      return;
    }
    int64_t ago = j.intv("advertAgo", 13 * 3600000);
    if (ago < 0) ago = 0;
    c->lastAdvert = wallMs() - ago;
    std::vector<uint8_t> f = {7};
    for (int i = 0; i < 6; i++) {
      unsigned v = 0;
      std::sscanf(c->key.c_str() + i * 2, "%2x", &v);
      f.push_back((uint8_t)v);
    }
    f.push_back(0);
    f.push_back(0);
    uint32_t ts = (uint32_t)(c->lastAdvert / 1000);
    for (int i = 0; i < 4; i++) f.push_back((uint8_t)(ts >> (8 * i)));
    std::string text = j.strv("text");
    if (text.empty()) text = "heard just now";
    f.insert(f.end(), text.begin(), text.end());
    radio.frame(f.data(), f.size());
    return;
  }
  if (op == "ackscript" && model.cfg.demo) {
    std::string mode = j.strv("mode");
    if (mode == "fail") {
      fake.dmScript = 1;
      fake.dmEstMs = j.intv("ms", 500);
    } else if (mode == "ack") {
      fake.dmScript = 2;
      fake.dmAckFrom = j.intv("from", 2);
      fake.dmEstMs = j.intv("ms", 500);
    } else {
      fake.dmScript = 0;
      fake.dmEstMs = 4000;
    }
    return;
  }
  if (op == "setname") {
    radio.setName(j.strv("name"));
    return;
  }
  if (op == "txpower") {
    radio.setTxPower(j.intv("dbm", radio.txPower));
    return;
  }
  if (op == "setradio") {
    radio.setRadio(j.numv("freq", radio.freqMHz), j.numv("bw", radio.bwKHz), j.intv("sf", radio.sf), j.intv("cr", radio.cr));
    return;
  }
  if (op == "pathhash") {
    radio.setPathHashBytes(j.intv("bytes", 1));
    return;
  }
  if (op == "location") {
    radio.setLocation(j.boolv("share", true), j.numv("lat", 0), j.numv("lon", 0));
    return;
  }
  if (op == "clearTraces") {
    cfg.traceClearAt = wallMs();
    saveAll();
    return;
  }
  if (op == "bench" && model.cfg.demo) {
    int nn = j.intv("nodes", 4000);
    int np = j.intv("packets", 500);
    if (nn < 0) nn = 0;
    if (nn > 8000) nn = 8000;
    if (np < 0) np = 0;
    if (np > 500) np = 500;
    for (int i = 0; i < nn; i++) {
      char key[80];
      std::snprintf(key, sizeof key, "%064d", i);
      std::string name = "Bench-" + std::to_string(i);
      if (i == 7) name.push_back('\xff');  // must not kill a text websocket frame
      model.upsertNode(key, name, (i % 5) == 0 ? "repeater" : "companion", true, 40.6 + (i % 40) * 0.01,
                       -112.46 + (i / 40) * 0.01, wallMs() - 3600000, 2);
    }
    for (int i = 0; i < np; i++) {
      st::PacketIn p;
      p.origin = "corescope";
      p.typeName = "ACK";
      char hash[32];
      std::snprintf(hash, sizeof hash, "bench%04d", i);
      p.hash = hash;
      char key[80];
      std::snprintf(key, sizeof key, "%064d", i % std::max(1, nn));
      p.pubKey = key;
      model.handlePacket(p);
    }
    int hist = j.intv("history", 0);
    int chans = j.intv("channels", 0);
    int cts = j.intv("contacts", 0);
    if (hist > 100) hist = 100;
    if (chans < 0) chans = 0;
    if (chans > 8) chans = 8;
    if (cts < 0) cts = 0;
    if (cts > 80) cts = 80;
    const char *names[] = {"Public", "#hamradio", "#test", "#nodeops", "#utah", "#emcomm", "#wx", "#mesh"};
    for (int c = 0; c < chans; c++) {
      bool have = false;
      for (auto &ch : radio.channels)
        if (ch.idx == c) have = true;
      if (!have) {
        st::RChannel ch;
        ch.idx = c;
        ch.name = names[c];
        ch.kind = c == 0 ? st::CK_PUBLIC : st::CK_HASHTAG;
        radio.channels.push_back(ch);
      }
      for (int m = 0; m < hist; m++) {
        st::RMsg msg;
        msg.who = (m % 4 == 0) ? "KA7KDX - Home" : "Bench";
        msg.mine = m % 4 == 0;
        msg.text = "hist " + std::to_string(c) + "-" + std::to_string(m) + " " + std::string(48, 'x');
        msg.ts = wallMs() - (int64_t)(hist - m) * 1000;
        msg.status = msg.mine ? st::MS_SENT : st::MS_NONE;
        radio.noteDemoChannel(c, names[c], msg);
      }
    }
    while ((int)radio.contacts.size() < cts) {
      int i = (int)radio.contacts.size();
      st::RContact ct;
      char key[80];
      std::snprintf(key, sizeof key, "aa%062d", i);
      ct.key = key;
      ct.name = "Bench-C" + std::to_string(i);
      ct.type = 1;
      ct.pathLen = -1;
      radio.contacts.push_back(std::move(ct));
    }
    chatSeen.clear();
    chatPrimed = false;
    feedSeen.clear();
    feedPrimed = false;
    nodeRev++;
    publish(true);
    return;
  }
  if (op == "injectrepeat" && model.cfg.demo) {
    std::vector<std::string> hops;
    const Json *a = j.find("hops");
    if (a && a->isArr())
      for (auto &x : a->a)
        if (x.isStr()) hops.push_back(x.s);
    if (hops.empty()) hops = {"11", "44"};
    std::string id = j.strv("conv");
    if (id.empty()) {
      for (auto &c : radio.convs)
        if (c.isChannel) {
          for (auto &m : c.msgs)
            if (m.mine) id = c.id;
        }
    }
    if (!radio.demoStampRepeat(id, hops, (float)j.numv("snr", 6.5), j.intv("rssi", -81)))
      toast(false, "No outgoing message to mark");
    return;
  }
  if (op == "scopehint" && model.cfg.demo) {
    std::string s = j.strv("state");
    if (s == "offline") {
      scopeHold = 0;
      csConn = st::CONN_ERR;
      csLastErr = j.strv("err", "No connection to CoreScope");
    } else if (s == "stale") {
      scopeHold = 1;
      csConn = st::CONN_LIVE;
      csLastData = wallMs() - 180000;
      csLastOk = csLastData;
    } else if (s == "live") {
      scopeHold = 1;
      csConn = st::CONN_LIVE;
      csLastData = wallMs();
      csLastOk = csLastData;
    } else scopeHold = -1;
    return;
  }
  if (op == "dirseen" && model.cfg.demo) {
    std::string key = j.strv("key");
    for (char &ch : key)
      if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    int64_t ago = (int64_t)j.intv("ago", 0);
    int64_t at = ago > 0 ? wallMs() - ago : wallMs();
    std::string full;
    for (auto &c : radio.contacts)
      if (!key.empty() && c.key.str().compare(0, key.size(), key) == 0) full = c.key.str();
    if (full.empty())
      for (auto &n : model.nodes)
        if (!key.empty() && n.key.str().compare(0, key.size(), key) == 0) full = n.key.str();
    if (full.empty() && key.size() >= 2) {
      full.assign(64, '0');
      for (size_t i = 0; i < key.size() && i < full.size(); i++) full[i] = key[i];
    }
    if (!full.empty()) {
      double lat = j.numv("lat", 0), lon = j.numv("lon", 0);
      bool has = j.boolv("loc", false);
      for (auto &c : radio.contacts)
        if (c.key.str() == full && c.hasLoc) { lat = c.lat; lon = c.lon; has = true; }
      model.upsertNode(full, j.strv("name", "Directory hop"), "repeater", has, lat, lon, 0, 2);
      if (st::Node *n = model.findKey(full)) n->dirSeen = at;
    }
    nodeRev++;
    publish(false);
    return;
  }
  if (op == "clearNodes") {
    cfg.nodeClearAt = wallMs();
    model.nodeHideAt = cfg.nodeClearAt;
    // Anything dated after the clear is a clock we don't trust (or a hear in this
    // same instant). Pin it to the cutoff so the marker leaves and stays gone.
    for (auto &n : model.nodes) {
      if (n.last > cfg.nodeClearAt) n.last = cfg.nodeClearAt;
      if (n.scopeLast > cfg.nodeClearAt) n.scopeLast = cfg.nodeClearAt;
      if (n.listedAt > cfg.nodeClearAt) n.listedAt = cfg.nodeClearAt;
    }
    for (auto &o : model.observers)
      if (o.last > cfg.nodeClearAt) o.last = cfg.nodeClearAt;
    nodeRev++;
    saveAll();
    saveNodeTable();
    publish(true);
    return;
  }
  if (op == "showNodes") {
    cfg.nodeClearAt = 0;
    model.nodeHideAt = 0;
    nodeRev++;
    saveAll();
    saveNodeTable();
    publish(true);
    return;
  }
  if (op == "clearRaw") {
    cfg.pktClearAt = wallMs();
    model.pktLog.erase(std::remove_if(model.pktLog.begin(), model.pktLog.end(),
                                      [](const st::Model::PktLog &it) { return it.ts <= cfg.pktClearAt; }),
                       model.pktLog.end());
    saveAll();
    return;
  }
  if (op == "reboot") {
    radio.reboot();
    return;
  }
  if (op == "channel") {
    std::string action = j.strv("action");
    if (action == "hashtag") radio.addHashtagChannel(j.strv("name"));
    else if (action == "public") radio.addPublicChannel();
    else if (action == "private") {
      uint8_t sec[16];
      if (hexTo16(j.strv("secret"), sec)) radio.addPrivateChannel(j.strv("name"), sec, false);
      else radio.createPrivateChannel(j.strv("name"));
    } else if (action == "remove") radio.removeChannel(j.intv("idx", -1));
    else if (action == "rename") radio.renameChannel(j.intv("idx", -1), j.strv("name"));
    else if (action == "update") {
      uint8_t sec[16];
      if (!hexTo16(j.strv("secret"), sec)) toast(false, "A channel secret is 32 hex characters");
      else radio.updateChannel(j.intv("idx", -1), j.strv("name"), sec);
    }
    return;
  }
}

static void restoreChats() {
  static std::string done;
  if (radio.state != st::R_READY || radio.selfKey.empty() || done == radio.selfKey) return;
  done = radio.selfKey;
  auto lines = st::chatParseAll(store::readFile(store::chatPath(radio.selfKey)));
  int n = 0;
  for (auto &l : lines) {
    st::RMsg m;
    m.who = l.who;
    m.text = l.text;
    m.ts = l.ts;
    m.mine = l.mine;
    m.hops = l.hops;
    m.hasSnr = l.hasSnr;
    m.snr = l.snr;
    if (l.hasDelivery) {
      m.status = (st::MsgStatus)l.status;
      m.tries = l.tries;
      m.tryMax = l.tryMax;
      m.rttMs = l.rttMs;
      fillAttempts(m, l.attempts);
      if (l.heard > 0) m.heard.resize((size_t)l.heard);
      if (!l.isChannel && m.mine && (m.status == st::MS_SENDING || m.status == st::MS_SENT)) m.status = st::MS_FAILED;
    } else if (m.mine) m.status = st::MS_SENT;
    radio.restoreMsg(l.isChannel, l.chanName, l.dmKey, m);
    n++;
  }
  if (n) std::fprintf(stderr, "[chats] restored %d lines for %s\n", n, radio.selfKey.substr(0, 8).c_str());
  std::string heardFile = store::chatPath(radio.selfKey) + ".heard";
  std::string body = store::readFile(heardFile);
  size_t a = 0;
  while (a < body.size()) {
    size_t b = body.find('\n', a);
    std::string line = body.substr(a, b == std::string::npos ? std::string::npos : b - a);
    auto tab = line.find('\t');
    if (tab != std::string::npos) {
      std::string key = line.substr(0, tab);
      int64_t t = std::atoll(line.c_str() + tab + 1);
      radio.rememberHeard(key, t);
    }
    if (b == std::string::npos) break;
    a = b + 1;
  }
  for (auto &k : model.myKeys) {
    int64_t t = radio.heardPi(k);
    if (t) model.stampHeard(k, t);
  }
}

static void takeRadioEvents() {
  seriallink::Event se;
  int n = 0;
  while (usingSerial && seriallink::poll(se) && n++ < 4000) {
    if (se.type == seriallink::Event::FRAME) radio.frame(se.data.data(), se.data.size());
    else onLink(se.up, se.text);
  }
  blelink::Event be;
  n = 0;
  while (usingBle && blelink::poll(be) && n++ < 80) {
    if (be.type == blelink::Event::FRAME) radio.frame(be.data.data(), be.data.size());
    else if (be.type == blelink::Event::ADDR) {
      if (be.text != cfg.radioAddr) {
        cfg.radioAddr = be.text;
        saveAll();
      }
    } else onLink(be.up, be.text);
  }
}

static void takeCoreEvents() {
  corescope::Event e;
  int n = 0;
  while (corescope::poll(e) && n++ < 40) {
    if (e.type == corescope::EV_STATUS) {
      if (e.conn >= 0) {
        csConn = e.conn;
        csMsg = e.status;
        if (e.conn == st::CONN_ERR && !e.status.empty()) csLastErr = e.status;
        if (e.conn == st::CONN_LIVE) csLastOk = wallMs();
      } else if (model.cfg.radioOnly()) {
        csMsg = e.status;
      }
      continue;
    }
    if (model.cfg.demo) continue;
    if (e.type == corescope::EV_CENTER) {
      if (e.ok) {
        model.center = {e.lat, e.lon};
        if (!e.text.empty()) model.areaLabel = e.text;
      }
    } else if (e.type == corescope::EV_OBSERVERS) {
      if (model.cfg.useCoreScope) model.setObservers(std::move(e.observers));
    } else if (e.type == corescope::EV_NODES || e.type == corescope::EV_SEARCH) {
      if (!model.cfg.useCoreScope) continue;
      for (auto &node : e.nodes) {
        // Directory last_seen is not a hear. It is stored aside for labels.
        int64_t seen = node.last;
        model.upsertNode(node.key.str(), node.name.str(), st::roleName(node.role), node.hasLoc, node.lat, node.lon, 0, 2);
        if (seen > 0) model.noteDirSeen(node.key.str(), seen);
        if (!node.floodScopes.empty()) model.noteFloodScopes(node.key.str(), node.floodScopes);
      }
      csLastOk = wallMs();
      if (csLastData <= 0) csLastData = csLastOk;
      nodeRev++;
    } else if (e.type == corescope::EV_DIR_DONE) {
      if (model.cfg.useCoreScope) {
        model.markDirectoryReady();
        model.resolveMyNodes();
        refreshCards();
        nodeRev++;
      }
    } else if (e.type == corescope::EV_PACKET) {
      if (model.cfg.useCoreScope) {
        model.handlePacket(e.pkt);
        csLastData = wallMs();
        csLastOk = csLastData;
      }
    } else if (e.type == corescope::EV_CHANNELS) {
      if (model.cfg.useCoreScope) model.setChannels(std::move(e.channels));
    } else if (e.type == corescope::EV_HISTORY) {
      if (model.cfg.useCoreScope) model.setHistory(e.text, std::move(e.msgs));
    } else if (e.type == corescope::EV_HEALTH) {
      std::vector<st::MyNodeCard> cards;
      for (auto &h : e.health) {
        st::MyNodeCard c;
        c.key = h.key;
        c.name = h.name.empty() ? h.key.substr(0, 8) : h.name;
        c.role = st::parseRole(h.role);
        c.last = h.last;
        c.hasSnr = h.hasSnr;
        c.avgSnr = h.snr;
        c.today = h.today;
        c.observers = h.observers;
        c.hasLoc = h.hasLoc;
        c.lat = h.lat;
        c.lon = h.lon;
        cards.push_back(std::move(c));
      }
      model.setMyCards(std::move(cards));
    }
  }
}

static bool tileReq(const http::Request &req, http::Response &resp) {
  if (!startsWith(req.path, "/tiles/")) return false;
  int z = 0;
  unsigned x = 0, y = 0;
  if (std::sscanf(req.path.c_str(), "/tiles/%d/%u/%u", &z, &x, &y) != 3) {
    resp.status = 404;
    return true;
  }
  for (auto &p : packs) {
    if (!p.ok) continue;
    std::vector<uint8_t> tile;
    std::string mime;
    if (!p.pm.get(z, x, y, tile, mime)) continue;
    resp.status = 200;
    resp.type = mime;
    resp.body.assign((const char *)tile.data(), tile.size());
    return true;
  }
  resp.status = 404;
  resp.body.clear();
  return true;
}

static bool handleHttp(const http::Request &req, http::Response &resp) {
  if (req.path == "/ws") {
    if (!originOk(req) || !authed(req)) {
      resp.status = 401;
      resp.body = "unauthorized";
    }
    return true;
  }
  if (req.path == "/api/login" && req.method == "POST") {
    if (!originOk(req) || req.hdr("x-meshtop") != "1") {
      resp.status = 400;
      resp.body = "missing X-MESHtop";
      return true;
    }
    Json j;
    if (!Json::parse(req.body, j) || !pwEq(j.strv("password"), cfg.password)) {
      resp.status = 401;
      resp.type = "application/json";
      resp.body = "{\"ok\":false}";
      return true;
    }
    std::string tok = randHex(16);
    {
      std::lock_guard<std::mutex> g(sessMu);
      sessions.push_back(tok);
      if (sessions.size() > 32) sessions.erase(sessions.begin());
    }
    resp.status = 200;
    resp.type = "application/json";
    resp.body = "{\"ok\":true}";
    resp.extra.push_back({"Set-Cookie", "meshtop=" + tok + "; HttpOnly; SameSite=Lax; Path=/"});
    return true;
  }
  if (startsWith(req.path, "/api/") || startsWith(req.path, "/tiles/")) {
    if (!authed(req)) {
      resp.status = 401;
      resp.type = "application/json";
      resp.body = "{\"error\":\"login\"}";
      return true;
    }
  }
  if (req.path == "/api/debug") {
    auto s = server.wsStats();
    resp.type = "application/json";
    resp.body = "{\"wsClients\":" + std::to_string(s.clients) + ",\"wsConnects\":" + std::to_string(s.connects) +
                ",\"wsDisconnects\":" + std::to_string(s.disconnects) + ",\"wsDroppedFrames\":" + std::to_string(s.droppedFrames) +
                ",\"wsPath\":\"/ws\"}";
    return true;
  }
  if (req.path == "/api/gap") {
    long long since = 0;
    auto at = req.query.find("since=");
    if (at != std::string::npos) since = std::atoll(req.query.c_str() + at + 6);
    Json items = Json::arr();
    for (auto &c : radio.convs)
      for (auto &m : c.msgs) {
        if ((long long)m.rev <= since) continue;
        Json e = Json::obj();
        fillRadioMsg(e, m);
        e["conv"] = Json::str(c.id);
        e["title"] = Json::str(c.title);
        e["channel"] = Json::boolean(c.isChannel);
        items.push(std::move(e));
      }
    Json o = Json::obj();
    o["t"] = Json::str("chat");
    o["rev"] = Json::integer((long long)radio.chatRev);
    o["items"] = std::move(items);
    resp.type = "application/json";
    resp.body = o.dump();
    return true;
  }
  if (req.path == "/api/state") {
    std::lock_guard<std::mutex> g(pubMu);
    resp.type = "application/json";
    resp.body = pubState;
    return true;
  }
  if (req.path == "/api/nodes") {
    std::lock_guard<std::mutex> g(pubMu);
    resp.type = "application/json";
    resp.body = pubNodes;
    return true;
  }
  if (tileReq(req, resp)) return true;
  if (req.path == "/api/cmd" && req.method == "POST") {
    if (!originOk(req) || req.hdr("x-meshtop") != "1") {
      resp.status = 400;
      resp.body = "missing X-MESHtop";
      return true;
    }
    Json j;
    if (!Json::parse(req.body, j)) {
      resp.status = 400;
      resp.body = "bad json";
      return true;
    }
    auto reply = std::make_shared<std::string>("{\"ok\":true}");
    auto done = pushCmd(std::move(j), reply);
    {
      std::unique_lock<std::mutex> g(cmdWaitMu);
      cmdCv.wait_for(g, std::chrono::seconds(2), [&] { return done->load(); });
    }
    resp.type = "application/json";
    resp.body = reply->empty() ? "{\"ok\":true}" : *reply;
    if (reply->find("\"ok\":false") != std::string::npos) resp.status = 400;
    return true;
  }
  if (startsWith(req.path, "/maps/")) {
    std::string name = req.path.substr(6);
    if (name.find("..") != std::string::npos || name.find('/') != std::string::npos) {
      resp.status = 400;
      return true;
    }
    for (auto &p : packs)
      if (p.name + ".pmtiles" == name || p.name == name) {
        resp.file = p.path;
        return true;
      }
    resp.status = 404;
    return true;
  }
  return false;
}

static std::string findWeb(const std::string &opt) {
  if (!opt.empty()) return opt;
  if (const char *e = std::getenv("MESHTOP_WEB")) return e;
  char buf[4096];
  ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
  if (n > 0) {
    buf[n] = 0;
    std::string exe(buf);
    auto slash = exe.rfind('/');
    std::string dir = slash == std::string::npos ? "." : exe.substr(0, slash);
    for (const char *rel : {"/web", "/../web", "/../share/meshtop/web", "/../../web"}) {
      std::string p = dir + rel + "/index.html";
      if (access(p.c_str(), R_OK) == 0) return dir + rel;
    }
  }
  if (access("/usr/share/meshtop/web/index.html", R_OK) == 0) return "/usr/share/meshtop/web";
  if (access("pi/web/index.html", R_OK) == 0) return "pi/web";
  return "pi/web";
}

static std::string defaultData() {
  const char *h = std::getenv("HOME");
  if (h && *h) return std::string(h) + "/.local/share/meshtop";
  return "/tmp/meshtop";
}

int run(const Options &opt) {
  std::signal(SIGPIPE, SIG_IGN);
  std::signal(SIGINT, [](int) { stopReq = true; });
  std::signal(SIGTERM, [](int) { stopReq = true; });
  stopReq = false;
  std::string data = opt.dataDir.empty() ? defaultData() : opt.dataDir;
  store::setDir(data);
  cfg = store::PiCfg();
  store::load(cfg);
  if (!opt.listen.empty()) cfg.listen = opt.listen;
  if (opt.port >= 0) cfg.port = opt.port;
  if (opt.demo) {
    cfg.s.demo = true;
    cfg.s.radioOn = true;
    cfg.s.useCoreScope = true;
  }
  {
    std::string before = cfg.s.regionCodes;
    normalizeRegionList();
    if (cfg.s.regionCodes != before) store::save(cfg);
  }
  model = st::Model();
  radio = st::Companion();
  model.pktLogOn = true;
  model.nowMs = [] { return wallMs(); };
  model.nodeHideAt = cfg.nodeClearAt;
  restoredNodes = store::loadNodes(model);
  if (restoredNodes > 0) nodeRev++;
  model.onNodes = [] { nodeRev++; nodesDirty = true; };
  model.onSaveLists = [] { saveAll(); };
  model.onAlert = [](const st::Alert &a) { toast(a.kind != st::A_SILENT, a.title); };
  radio.nowMs = [] { return wallMs(); };
  radio.clockValid = [] { return wallMs() > 1577836800000LL; };
  radio.randomBytes = [](uint8_t *p, size_t n) {
    FILE *f = std::fopen("/dev/urandom", "rb");
    if (!f || std::fread(p, 1, n, f) != n)
      for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(i * 17 + 3);
    if (f) std::fclose(f);
  };
  radio.log = [](const std::string &m) { std::fprintf(stderr, "%s\n", m.c_str()); };
  radio.write = radioWrite;
  radio.onResult = [](bool ok, const std::string &t) { toast(ok, t); };
  radio.onDeviceScope = [](const std::string &name, bool present) {
    static bool busy = false;
    if (busy) return;
    busy = true;
    if (present) {
      std::string code = normRegion(name);
      if (!code.empty() && code != "*") {
        ensureCode(code);
        cfg.s.regionDefault = code;
        rememberRegions();
      }
    } else if (!cfg.s.regionDefault.empty() && cfg.s.regionDefault != "*") {
      pushDeviceDefault();
      syncFloodPlans();
    }
    busy = false;
  };
  radio.onStore = [](const st::Conv &c, const st::RMsg &m) {
    if (!model.cfg.chatsToSd || radio.selfKey.empty()) return;
    store::appendFile(store::chatPath(radio.selfKey), st::chatLineEncode(chatLineFrom(c, m, false)));
  };
  radio.onDelivery = [](const st::Conv &c, const st::RMsg &m) {
    if (!model.cfg.chatsToSd || radio.selfKey.empty()) return;
    store::appendFile(store::chatPath(radio.selfKey), st::chatLineEncode(chatLineFrom(c, m, true)));
  };
  radio.onPiHeard = [](const std::string &prefix, int64_t t) {
    if (radio.selfKey.empty() || prefix.empty() || t <= 0) return;
    store::appendFile(store::chatPath(radio.selfKey) + ".heard", prefix + "\t" + std::to_string(t) + "\n");
    for (auto &k : model.myKeys)
      if (k.size() >= prefix.size() && strncasecmp(k.c_str(), prefix.c_str(), prefix.size()) == 0)
        model.stampHeard(k, t);
  };
  radio.onHeard = [](const st::HeardPkt &h) {
    if (!model.cfg.radioOn) return;
    if (!model.cfg.demo) {
      st::bridgeHeard(model, radio, h);
      return;
    }
    // Demo keeps CoreScope on the map. These frames are only so the packet log
    // and the RSSI chart have this radio's own signal, with the noise floor
    // that was current when the frame arrived.
    st::PacketIn p;
    p.origin = "radio";
    p.typeName = "REQ";
    p.hasSnr = true;
    p.snr = h.snr;
    p.hasRssi = true;
    p.rssi = h.rssi;
    p.observerName = "Your radio";
    if (radio.stats.radio && radio.stats.noiseValid) {
      p.hasNoise = true;
      p.noiseFloor = radio.stats.noiseFloor;
    }
    if (!radio.contacts.empty()) {
      auto &who = radio.contacts[p.rssi < 0 ? ((unsigned)(-p.rssi) % radio.contacts.size()) : 0];
      p.pubKey = who.key.str();
      p.name = who.name.str();
    }
    model.handlePacket(p);
  };
  applyAll(true);
  pushWeatherCfg();
  loadPacks();
  if (model.cfg.demo) refreshCards();
  corescope::start();
  std::string web = findWeb(opt.webRoot);
  server.setWebRoot(web);
  server.setHandler(handleHttp);
  server.onWebsocket(
      [](http::WsSend send) {
        std::string live;
        {
          std::lock_guard<std::mutex> g(pubMu);
          live = pubLive;
        }
        std::string nodes;
        if (live.empty()) live = "{\"t\":\"state\",\"compact\":true}";
        {
          std::lock_guard<std::mutex> g(pubMu);
          nodes = pubNodes;
        }
        std::fprintf(stderr, "[ws] hello bytes=%zu\n", live.size());
        send(live);
        // The full station list rides along when it fits in one frame. A larger
        // table is fetched whole from /api/nodes, never cut down to a recent slice.
        if (!nodes.empty() && nodes.size() <= 32 * 1024) send(nodes);
      },
      [](const std::string &msg) {
        Json j;
        if (Json::parse(msg, j)) pushCmd(std::move(j));
      });
  runningHost = cfg.listen.empty() ? "0.0.0.0" : cfg.listen;
  if (!server.start(runningHost, cfg.port)) {
    std::fprintf(stderr, "couldn't listen on %s:%d\n", runningHost.c_str(), cfg.port);
    corescope::stop();
    return 1;
  }
  runningPort = server.port();
  gPort = runningPort;
  std::fprintf(stderr, "MESHtop pi  listening on http://%s:%d/   data %s   web %s\n", runningHost.c_str(), runningPort, data.c_str(), web.c_str());
  if (model.cfg.demo) std::fprintf(stderr, "demo mode: fake traffic, fake companion radio, CoreScope is not contacted\n");
  publish(true);
  if (nodesDirty) saveNodeTable();
  int64_t nextRadio = 0, nextPub = 0, nextCards = 0, nextSilent = 0, nextCh = 0, nextPkt = 0, nextChan = 0, nextStats = 0;
  bool seededSig = false;
  int channelAsks = 0;
  bool loggedChannels = false;
  std::string restoredFor;
  (void)restoredFor;
  while (!stopReq) {
    bool ranCmd = false;
    for (;;) {
      PendingCmd cmd;
      bool have = false;
      {
        std::lock_guard<std::mutex> g(cmdMu);
        if (!cmds.empty()) {
          cmd = std::move(cmds.front());
          cmds.pop_front();
          have = true;
        }
      }
      if (!have) break;
      cmdReply = "{\"ok\":true}";
      handleCmd(cmd.j);
      if (cmd.reply) *cmd.reply = cmdReply;
      if (cmd.done) cmd.done->store(true);
      cmdCv.notify_all();
      ranCmd = true;
    }
    takeRadioEvents();
    takeCoreEvents();
    int64_t now = wallMs();
    if (usingFake) {
      fake.tick();
      pumpFake();
    }
    if (model.cfg.demo && !model.cfg.radioOnly() && now >= nextPkt) nextPkt = now + demo.tick(model, now);
    static uint32_t demoSeen = 0;
    if (model.cfg.demo && scopeHold < 0 && model.linesSeen != demoSeen) {
      demoSeen = model.linesSeen;
      csLastData = now;
      csLastOk = now;
    }
    if (now >= nextRadio) {
      radio.tick();
      nextRadio = now + 200;
      if (radio.state == st::R_READY && now >= nextStats) {
        radio.requestStats();
        nextStats = now + 45000;
      }
      if (usingFake && radio.stats.radio && !seededSig) {
        fake.seedSignal();
        seededSig = true;
      }
      if (model.cfg.radioOn && !model.cfg.demo) st::bridgeContacts(model, radio, false);
      if (!loggedNodeLine && radio.state == st::R_READY) {
        loggedNodeLine = true;
        std::fprintf(stderr, "[nodes] restored %d from disk, %d contacts from radio\n", restoredNodes, (int)radio.contacts.size());
        if (nodesDirty) saveNodeTable();
      }
      restoreChats();
      if (radio.state != st::R_READY) {
        channelAsks = 0;
        loggedChannels = false;
      } else if (radio.channels.empty() && channelAsks < 4 && now >= nextChan) {
        std::fprintf(stderr, "[radio] asking for channel slots 0..%d\n", radio.maxChannels > 0 ? radio.maxChannels - 1 : 7);
        radio.requestChannels();
        channelAsks++;
        nextChan = now + 3000;
      } else if (!radio.channels.empty() && !loggedChannels) {
        loggedChannels = true;
        std::fprintf(stderr, "[radio] %d channel%s:", (int)radio.channels.size(), radio.channels.size() == 1 ? "" : "s");
        for (auto &c : radio.channels) std::fprintf(stderr, " [%d] %s", c.idx, c.name.c_str());
        std::fprintf(stderr, "\n");
      }
      static int scopeFwSeen = -1;
      if (radio.fwCode != scopeFwSeen) {
        scopeFwSeen = radio.fwCode;
        syncFloodPlans();
      }
      if ((cfg.transport == "auto" || cfg.transport.empty()) && usingBle && !linkUp && !model.cfg.demo) {
        auto found = seriallink::candidates(cfg.serialDevice);
        if (!found.empty()) {
          cfg.serialDevice = found[0];
          cfg.transport = "serial";
          std::fprintf(stderr, "[radio] USB companion at %s; leaving Bluetooth\n", cfg.serialDevice.c_str());
          applyRadioLink();
          saveAll();
        }
      }
    }
    if (now >= nextSilent) {
      model.checkSilent();
      nextSilent = now + 15000;
    }
    if (now >= nextCards) {
      refreshCards();
      nextCards = now + 45000;
    }
    if (now >= nextCh && model.cfg.useCoreScope && !model.cfg.demo) {
      corescope::requestChannels();
      nextCh = now + 120000;
    }
    wxPump(now);
    if (ranCmd || now >= nextPub) {
      publish(false);
      nextPub = wallMs() + 500;
    }
    if (nodesDirty && now - nodesSavedAt >= 15000) saveNodeTable();
    pollfd nap{-1, 0, 0};
    poll(&nap, 0, 20);
  }
  if (nodesDirty) saveNodeTable();
  server.stop();
  corescope::stop();
  seriallink::configure(false, "");
  blelink::configure(false, (uint32_t)cfg.s.radioPin, cfg.s.radioName, cfg.radioAddr);
  std::fprintf(stderr, "stopped\n");
  return 0;
}

}  // namespace app
