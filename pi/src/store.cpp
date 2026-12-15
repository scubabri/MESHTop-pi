#include "store.hpp"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <sys/stat.h>

#include "json.hpp"

namespace store {

static std::string dir_;

void setDir(const std::string &dir) { dir_ = dir; }
const std::string &dir() { return dir_; }

static void mkdirP(const std::string &p) {
  std::string cur;
  for (size_t i = 0; i < p.size(); i++) {
    cur.push_back(p[i]);
    if (p[i] == '/' || i + 1 == p.size()) mkdir(cur.c_str(), 0750);
  }
}

static void putStr(Json &o, const char *k, const std::string &v) { o[k] = Json::str(v); }
static void putBool(Json &o, const char *k, bool v) { o[k] = Json::boolean(v); }
static void putInt(Json &o, const char *k, long long v) { o[k] = Json::integer(v); }

bool save(const PiCfg &c) {
  if (dir_.empty()) return false;
  mkdirP(dir_);
  const st::Settings &s = c.s;
  Json o = Json::obj();
  putInt(o, "file", 1);
  putStr(o, "server", s.server);
  putStr(o, "area", s.area);
  putInt(o, "radiusMi", s.radiusMi);
  putStr(o, "watchRepeater", s.watchRepeater);
  putStr(o, "myNodesText", s.myNodesText);
  putStr(o, "keywords", s.keywords);
  putStr(o, "mentionNames", s.mentionNames);
  putStr(o, "mapStyle", s.mapStyle);
  putBool(o, "showControl", s.showControl);
  putBool(o, "alertMyNodes", s.alertMyNodes);
  putInt(o, "quietMin", s.quietMin);
  putInt(o, "silentHours", s.silentHours);
  putBool(o, "alertNewNodes", s.alertNewNodes);
  putBool(o, "mentionMyNodes", s.mentionMyNodes);
  putInt(o, "idleMin", s.idleMin);
  putStr(o, "dimMode", s.dimMode);
  putBool(o, "feedFolded", s.feedFolded);
  putStr(o, "theme", s.theme);
  putBool(o, "radioOn", s.radioOn);
  putBool(o, "useCoreScope", s.useCoreScope);
  putInt(o, "radioPin", s.radioPin);
  putStr(o, "radioName", s.radioName);
  putBool(o, "chatsToSd", s.chatsToSd);
  putBool(o, "phoneMode", s.phoneMode);
  putBool(o, "alertSound", s.alertSound);
  putInt(o, "dmTries", s.dmTries < 1 ? 3 : s.dmTries);
  putBool(o, "demo", s.demo);
  putStr(o, "mutedChannels", s.mutedChannels);
  putStr(o, "blockedSenders", s.blockedSenders);
  putStr(o, "regionCodes", s.regionCodes);
  putStr(o, "regionDefault", s.regionDefault);
  putStr(o, "regionChannels", s.regionChannels);
  putStr(o, "tz", c.tz);
  putStr(o, "listen", c.listen);
  putInt(o, "port", c.port);
  putStr(o, "password", c.password);
  putStr(o, "transport", c.transport);
  putStr(o, "chatterScope", c.chatterScope);
  putInt(o, "traceMin", c.traceMin);
  putInt(o, "traceClearAt", c.traceClearAt);
  putInt(o, "pktClearAt", c.pktClearAt);
  putInt(o, "nodeClearAt", c.nodeClearAt);
  putStr(o, "serialDevice", c.serialDevice);
  putStr(o, "radioAddr", c.radioAddr);
  putInt(o, "groupMask", c.groupMask);
  putBool(o, "wxOn", c.wxOn);
  putStr(o, "wxSource", c.wxSource);
  putStr(o, "wxLocation", c.wxLocation);
  putStr(o, "wxMqtt", c.wxMqtt);
  putStr(o, "wxDb", c.wxDb);
  putStr(o, "wxCall", c.wxCall);
  putStr(o, "wxTemplate", c.wxTemplate);
  putStr(o, "wxUnits", c.wxUnits);
  putStr(o, "wxChannel", c.wxChannel);
  putInt(o, "wxEvery", c.wxEvery);
  Json nodes = Json::arr();
  for (auto &n : c.myNodes) {
    Json e = Json::obj();
    e["key"] = Json::str(n.first);
    e["name"] = Json::str(n.second);
    nodes.push(std::move(e));
  }
  o["myNodes"] = std::move(nodes);
  Json men = Json::arr();
  for (auto &n : c.mentions) {
    Json e = Json::obj();
    e["key"] = Json::str(n.first);
    e["name"] = Json::str(n.second);
    men.push(std::move(e));
  }
  o["mentions"] = std::move(men);
  std::string path = dir_ + "/settings.json";
  std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    std::string body = o.dump();
    body.push_back('\n');
    f.write(body.data(), (std::streamsize)body.size());
    if (!f) return false;
  }
  chmod(tmp.c_str(), 0600);
  if (rename(tmp.c_str(), path.c_str()) != 0) return false;
  chmod(path.c_str(), 0600);
  return true;
}

static void pairs(const Json &j, const char *k, std::vector<std::pair<std::string, std::string>> &out) {
  const Json *a = j.find(k);
  if (!a || !a->isArr()) return;
  for (auto &e : a->a) {
    if (!e.isObj()) continue;
    std::string key = e.strv("key");
    if (!key.empty()) out.push_back({key, e.strv("name")});
  }
}

bool load(PiCfg &c) {
  std::string path = dir_ + "/settings.json";
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::string body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  Json j;
  if (!Json::parse(body, j) || !j.isObj()) return false;
  st::Settings &s = c.s;
  if (j.find("server")) s.server = j.strv("server", s.server);
  if (j.find("area")) s.area = j.strv("area", s.area);
  if (j.find("radiusMi")) s.radiusMi = j.intv("radiusMi", s.radiusMi);
  if (j.find("watchRepeater")) s.watchRepeater = j.strv("watchRepeater");
  if (j.find("myNodesText")) s.myNodesText = j.strv("myNodesText");
  if (j.find("keywords")) s.keywords = j.strv("keywords");
  if (j.find("mentionNames")) s.mentionNames = j.strv("mentionNames");
  if (j.find("mapStyle")) s.mapStyle = j.strv("mapStyle", s.mapStyle);
  if (j.find("showControl")) s.showControl = j.boolv("showControl", s.showControl);
  if (j.find("alertMyNodes")) s.alertMyNodes = j.boolv("alertMyNodes", s.alertMyNodes);
  if (j.find("quietMin")) s.quietMin = j.intv("quietMin", s.quietMin);
  if (j.find("silentHours")) s.silentHours = j.intv("silentHours", s.silentHours);
  if (j.find("alertNewNodes")) s.alertNewNodes = j.boolv("alertNewNodes", s.alertNewNodes);
  if (j.find("mentionMyNodes")) s.mentionMyNodes = j.boolv("mentionMyNodes", s.mentionMyNodes);
  if (j.find("idleMin")) s.idleMin = j.intv("idleMin", s.idleMin);
  if (j.find("dimMode")) s.dimMode = j.strv("dimMode", s.dimMode);
  if (j.find("feedFolded")) s.feedFolded = j.boolv("feedFolded", false);
  if (j.find("theme")) s.theme = j.strv("theme", s.theme);
  if (j.find("radioOn")) s.radioOn = j.boolv("radioOn", s.radioOn);
  if (j.find("useCoreScope")) s.useCoreScope = j.boolv("useCoreScope", s.useCoreScope);
  if (j.find("radioPin")) s.radioPin = j.intv("radioPin", s.radioPin);
  if (j.find("radioName")) s.radioName = j.strv("radioName");
  if (j.find("chatsToSd")) s.chatsToSd = j.boolv("chatsToSd", s.chatsToSd);
  if (j.find("phoneMode")) s.phoneMode = j.boolv("phoneMode", s.phoneMode);
  if (j.find("alertSound")) s.alertSound = j.boolv("alertSound", s.alertSound);
  if (j.find("dmTries")) {
    int n = j.intv("dmTries", s.dmTries);
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    s.dmTries = n;
  }
  if (j.find("demo")) s.demo = j.boolv("demo", s.demo);
  if (j.find("mutedChannels")) s.mutedChannels = j.strv("mutedChannels");
  if (j.find("blockedSenders")) s.blockedSenders = j.strv("blockedSenders");
  if (j.find("regionCodes")) s.regionCodes = j.strv("regionCodes");
  if (j.find("regionDefault")) s.regionDefault = j.strv("regionDefault");
  if (j.find("regionChannels")) s.regionChannels = j.strv("regionChannels");
  if (j.find("tz")) c.tz = j.strv("tz", c.tz);
  if (j.find("listen")) c.listen = j.strv("listen", c.listen);
  if (j.find("port")) c.port = j.intv("port", c.port);
  if (j.find("password")) c.password = j.strv("password");
  if (j.find("transport")) c.transport = j.strv("transport", c.transport);
  if (j.find("chatterScope")) c.chatterScope = j.strv("chatterScope", c.chatterScope);
  if (j.find("traceMin")) c.traceMin = j.intv("traceMin", c.traceMin);
  if (const Json *cut = j.find("traceClearAt")) c.traceClearAt = cut->i;
  if (const Json *pc = j.find("pktClearAt")) c.pktClearAt = pc->i;
  if (const Json *nc = j.find("nodeClearAt")) c.nodeClearAt = nc->i;
  if (j.find("serialDevice")) c.serialDevice = j.strv("serialDevice");
  if (j.find("radioAddr")) c.radioAddr = j.strv("radioAddr");
  if (j.find("groupMask")) c.groupMask = (uint8_t)j.intv("groupMask", c.groupMask);
  if (j.find("wxOn")) c.wxOn = j.boolv("wxOn", c.wxOn);
  if (j.find("wxSource")) c.wxSource = j.strv("wxSource", c.wxSource);
  if (j.find("wxLocation")) c.wxLocation = j.strv("wxLocation");
  if (j.find("wxMqtt")) c.wxMqtt = j.strv("wxMqtt");
  if (j.find("wxDb")) c.wxDb = j.strv("wxDb");
  if (j.find("wxCall")) c.wxCall = j.strv("wxCall", c.wxCall);
  if (j.find("wxTemplate")) c.wxTemplate = j.strv("wxTemplate", c.wxTemplate);
  if (j.find("wxUnits")) c.wxUnits = j.strv("wxUnits", c.wxUnits);
  if (j.find("wxChannel")) c.wxChannel = j.strv("wxChannel", c.wxChannel);
  if (j.find("wxEvery")) {
    int every = j.intv("wxEvery", c.wxEvery);
    c.wxEvery = every < 5 ? 5 : every;
  }
  c.myNodes.clear();
  c.mentions.clear();
  pairs(j, "myNodes", c.myNodes);
  pairs(j, "mentions", c.mentions);
  if (c.port < 1 || c.port > 65535) c.port = 8787;
  if (c.listen.empty()) c.listen = "0.0.0.0";
  if (c.transport != "auto" && c.transport != "serial" && c.transport != "ble") c.transport = "auto";
  if (c.chatterScope != "radio" && c.chatterScope != "area") c.chatterScope = "all";
  if (c.traceMin < 0) c.traceMin = 0;
  if (s.radioOnly()) s.radioOn = true;
  return true;
}

static bool writeAtomic(const std::string &path, const std::string &body) {
  std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(body.data(), (std::streamsize)body.size());
    if (!f) return false;
  }
  chmod(tmp.c_str(), 0600);
  if (rename(tmp.c_str(), path.c_str()) != 0) return false;
  chmod(path.c_str(), 0600);
  return true;
}

static int64_t i64(const Json &e, const char *k) {
  const Json *v = e.find(k);
  if (!v || !v->isNum()) return 0;
  return v->isInt ? v->i : (int64_t)v->n;
}

int loadNodes(st::Model &model) {
  if (dir_.empty()) return 0;
  std::ifstream f(dir_ + "/nodes.json", std::ios::binary);
  if (!f) return 0;
  std::string body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  Json j;
  if (!Json::parse(body, j) || !j.isObj()) return 0;
  const Json *arr = j.find("nodes");
  if (!arr || !arr->isArr()) return 0;
  int n = 0;
  for (auto &e : arr->a) {
    if (!e.isObj()) continue;
    std::string key = e.strv("key");
    if (key.empty()) continue;
    st::Node node;
    node.key = key;
    node.name = e.strv("name");
    node.role = st::parseRole(e.strv("role"));
    node.hasLoc = e.boolv("hasLoc", false);
    node.lat = e.numv("lat", 0);
    node.lon = e.numv("lon", 0);
    node.last = i64(e, "last");
    node.scopeLast = i64(e, "scopeLast");
    node.dirSeen = i64(e, "dirSeen");
    node.listedAt = i64(e, "listedAt");
    node.heardRadio = e.boolv("heardRadio", false);
    node.radioAdvert = e.boolv("radioAdvert", false);
    node.fromScope = e.boolv("fromScope", false);
    node.fromContact = e.boolv("fromContact", false);
    node.floodScopes = e.strv("floodScopes");
    if (!node.heardRadio) node.radioAdvert = false;
    if (model.restoreNode(std::move(node))) n++;
  }
  return n;
}

bool saveNodes(const st::Model &model) {
  if (dir_.empty()) return false;
  mkdirP(dir_);
  Json o = Json::obj();
  o["file"] = Json::integer(1);
  Json arr = Json::arr();
  for (auto &n : model.nodes) {
    if (n.key.empty()) continue;
    Json e = Json::obj();
    e["key"] = Json::str(n.key.str());
    e["name"] = Json::str(n.name.str());
    e["role"] = Json::str(st::roleName(n.role));
    e["hasLoc"] = Json::boolean(n.hasLoc);
    e["lat"] = Json::num(n.lat);
    e["lon"] = Json::num(n.lon);
    e["last"] = Json::integer(n.heardRadio ? n.last : 0);
    e["heardRadio"] = Json::boolean(n.heardRadio);
    e["radioAdvert"] = Json::boolean(n.heardRadio && n.radioAdvert);
    e["scopeLast"] = Json::integer(n.scopeLast);
    e["fromScope"] = Json::boolean(n.fromScope);
    e["dirSeen"] = Json::integer(n.dirSeen);
    e["floodScopes"] = Json::str(n.floodScopes);
    e["fromContact"] = Json::boolean(n.fromContact);
    e["listedAt"] = Json::integer(n.listedAt);
    arr.push(std::move(e));
  }
  o["nodes"] = std::move(arr);
  std::string body = o.dump();
  body.push_back('\n');
  return writeAtomic(dir_ + "/nodes.json", body);
}

std::string chatPath(const std::string &radioKey) {
  std::string k;
  for (char c : radioKey) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) k.push_back(c);
  }
  if (k.empty()) k = "radio";
  if (k.size() > 64) k.resize(64);
  return dir_ + "/chats/" + k + ".txt";
}

std::string readFile(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return "";
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool appendFile(const std::string &path, const std::string &data) {
  auto slash = path.rfind('/');
  if (slash != std::string::npos) mkdirP(path.substr(0, slash));
  std::ofstream f(path, std::ios::binary | std::ios::app);
  if (!f) return false;
  f.write(data.data(), (std::streamsize)data.size());
  return (bool)f;
}

}  // namespace store
