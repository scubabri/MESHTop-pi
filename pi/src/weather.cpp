#include "weather.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include <openssl/ssl.h>

#ifdef MESHTOP_HAVE_SQLITE
#include <sqlite3.h>
#endif

namespace weather {

static std::mutex mu;
static Cfg cfg;
static bool sendNow = false;
static int64_t lastFetch = 0;
static int64_t lastSent = 0;
static int64_t nextDue = 0;
static bool inFlight = false;
static int64_t armedAt = 0;
static std::string status = "off";
static std::string lastLine;

struct Obs {
  bool ok = false;
  int64_t ts = 0;
  double tempF = NAN, rh = NAN, baroIn = NAN, deg = NAN, mph = NAN, gust = NAN, rainIn = NAN;
};
static Obs obs;

static std::string mqttPayload;
static std::string mqttKey;
static std::atomic<bool> mqttStop{false};
static std::thread mqttThread;
struct MqttJoin {
  ~MqttJoin() {
    mqttStop = true;
    if (mqttThread.joinable()) mqttThread.join();
  }
};
static MqttJoin mqttJoin;

static bool freshLocked(int64_t now) { return obs.ok && obs.ts > 0 && now - obs.ts <= 10 * 60 * 1000; }

static double numAt(const Json &o, const char *k) {
  const Json *p = o.find(k);
  if (!p || p->isNull()) return NAN;
  if (p->isNum()) return p->n;
  if (p->isStr()) {
    char *e = nullptr;
    double v = std::strtod(p->s.c_str(), &e);
    if (e && e != p->s.c_str()) return v;
  }
  return NAN;
}

static const Json *objectAt(const Json &o, const char *k) {
  const Json *p = o.find(k);
  return p && p->isObj() ? p : nullptr;
}

static void fromUs(Obs &o, int us, double temp, double rh, double baro, double deg, double speed, double gust, double rain) {
  o.rh = rh;
  o.deg = deg;
  if (us == 0x10) {  // metric: C, cm, m/s, mbar
    o.tempF = std::isnan(temp) ? NAN : temp * 9.0 / 5.0 + 32.0;
    o.baroIn = std::isnan(baro) ? NAN : baro / 33.8638866667;
    o.mph = std::isnan(speed) ? NAN : speed * 2.2369362921;
    o.gust = std::isnan(gust) ? NAN : gust * 2.2369362921;
    o.rainIn = std::isnan(rain) ? NAN : rain / 2.54;
  } else if (us == 0x11) {  // metricwx: C, mm, m/s, mbar
    o.tempF = std::isnan(temp) ? NAN : temp * 9.0 / 5.0 + 32.0;
    o.baroIn = std::isnan(baro) ? NAN : baro / 33.8638866667;
    o.mph = std::isnan(speed) ? NAN : speed * 2.2369362921;
    o.gust = std::isnan(gust) ? NAN : gust * 2.2369362921;
    o.rainIn = std::isnan(rain) ? NAN : rain / 25.4;
  } else {
    o.tempF = temp;
    o.baroIn = baro;
    o.mph = speed;
    o.gust = gust;
    o.rainIn = rain;
  }
  o.ok = !std::isnan(o.tempF);
}

static bool fillFromObject(const Json &o, Obs &out, int64_t nowMs) {
  int us = (int)numAt(o, "usUnits");
  if (us == 0) us = 1;
  double rain = numAt(o, "dayRain");
  if (std::isnan(rain)) rain = numAt(o, "rain");
  fromUs(out, us, numAt(o, "outTemp"), numAt(o, "outHumidity"), numAt(o, "barometer"), numAt(o, "windDir"),
         numAt(o, "windSpeed"), numAt(o, "windGust"), rain);
  double ts = numAt(o, "dateTime");
  if (std::isnan(ts)) ts = numAt(o, "time");
  if (!std::isnan(ts)) out.ts = ts < 1e12 ? (int64_t)ts * 1000 : (int64_t)ts;
  else out.ts = nowMs;
  return out.ok;
}

bool parseObservation(const std::string &body, int64_t nowMs) {
  Json doc;
  if (!Json::parse(body, doc)) return false;
  const Json *obj = &doc;
  if (const Json *cur = objectAt(doc, "current")) obj = cur;
  else if (const Json *loop = objectAt(doc, "loop")) obj = loop;
  Obs next;
  bool got = false;
  if (obj->isObj() && obj->find("outTemp")) got = fillFromObject(*obj, next, nowMs);
  if (!got && doc.isObj()) {
    const Json *arr = doc.find("observations");
    if (!arr && objectAt(doc, "current")) arr = objectAt(doc, "current")->find("observations");
    if (arr && arr->isArr()) {
      double temp = NAN, rh = NAN, baro = NAN, deg = NAN, speed = NAN, gust = NAN, rain = NAN;
      int us = 1;
      for (auto &row : arr->a) {
        if (!row.isObj()) continue;
        std::string id = row.strv("obs_id");
        if (id.empty()) id = row.strv("observation");
        double v = numAt(row, "value");
        if (id == "outTemp") temp = v;
        else if (id == "outHumidity") rh = v;
        else if (id == "barometer") baro = v;
        else if (id == "windDir") deg = v;
        else if (id == "windSpeed") speed = v;
        else if (id == "windGust") gust = v;
        else if (id == "dayRain" || id == "rain") rain = v;
        else if (id == "usUnits") us = (int)v;
      }
      fromUs(next, us, temp, rh, baro, deg, speed, gust, rain);
      double ts = numAt(doc, "dateTime");
      next.ts = std::isnan(ts) ? nowMs : (ts < 1e12 ? (int64_t)ts * 1000 : (int64_t)ts);
      got = next.ok;
    }
  }
  if (!got) return false;
  std::lock_guard<std::mutex> g(mu);
  obs = next;
  status = "observation loaded";
  return true;
}

static std::string cardinal(double deg) {
  if (std::isnan(deg)) return "--";
  static const char *d[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  int i = (int)std::lround(deg / 45.0);
  i = ((i % 8) + 8) % 8;
  return d[i];
}

static std::string n0(double v) {
  if (std::isnan(v)) return "--";
  char b[32];
  std::snprintf(b, sizeof b, "%.0f", v);
  return b;
}
static std::string n2(double v) {
  if (std::isnan(v)) return "--";
  char b[32];
  std::snprintf(b, sizeof b, "%.2f", v);
  return b;
}

static std::string formatUnlocked() {
  bool metric = cfg.units == "metric";
  double temp = metric ? (obs.tempF - 32.0) * 5.0 / 9.0 : obs.tempF;
  double baro = metric ? obs.baroIn * 33.8638866667 : obs.baroIn;
  double speed = metric ? obs.mph * 1.609344 : obs.mph;
  double gust = metric ? obs.gust * 1.609344 : obs.gust;
  double rain = metric ? obs.rainIn * 25.4 : obs.rainIn;
  std::string tempS = n0(temp) + (metric ? "C" : "F");
  std::string rhS = n0(obs.rh) + "%";
  std::string baroS = (metric ? n0(baro) + "hPa" : n2(baro) + "in");
  std::string dirS = cardinal(obs.deg);
  std::string rainS = metric ? n2(rain) + "mm" : n2(rain) + "in";
  std::string windS = dirS + " " + n0(speed) + "g" + n0(gust) + (metric ? "kmh" : "mph");
  std::string call = cfg.callsign.empty() ? "WX" : cfg.callsign;
  std::string t = cfg.templ.empty() ? "{call} WX {temp} {rh} {baro} {wind} R{rain}" : cfg.templ;
  auto put = [&](const char *k, const std::string &v) {
    std::string token = std::string("{") + k + "}";
    for (size_t at = 0; (at = t.find(token, at)) != std::string::npos; at += v.size()) t.replace(at, token.size(), v);
  };
  put("call", call);
  put("temp", tempS);
  put("rh", rhS);
  put("baro", baroS);
  put("dir", dirS);
  put("speed", n0(speed));
  put("gust", n0(gust));
  put("wind", windS);
  put("rain", rainS);
  if (t.size() > 130) t.resize(130);
  return t;
}

std::string formatLine() {
  std::lock_guard<std::mutex> g(mu);
  return formatUnlocked();
}

bool observationFresh(int64_t nowMs) {
  std::lock_guard<std::mutex> g(mu);
  return freshLocked(nowMs);
}

static bool readFile(const std::string &path, std::string &body, std::string &err) {
  std::ifstream in(path);
  if (!in) {
    err = "can't read " + path;
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  body = ss.str();
  return true;
}

static bool httpGet(const std::string &url, std::string &body, std::string &err) {
  bool tls = url.compare(0, 8, "https://") == 0;
  if (!tls && url.compare(0, 7, "http://") != 0) {
    err = "weather URL must start with http:// or https://";
    return false;
  }
  std::string rest = url.substr(tls ? 8 : 7);
  std::string hostport, path = "/";
  auto slash = rest.find('/');
  if (slash == std::string::npos) hostport = rest;
  else {
    hostport = rest.substr(0, slash);
    path = rest.substr(slash);
  }
  std::string host = hostport;
  int port = tls ? 443 : 80;
  auto colon = hostport.rfind(':');
  if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
    host = hostport.substr(0, colon);
    port = std::atoi(hostport.c_str() + colon + 1);
  }
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *res = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
    err = "can't resolve " + host;
    return false;
  }
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd < 0) {
    freeaddrinfo(res);
    err = "socket failed";
    return false;
  }
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  int rc = connect(fd, res->ai_addr, res->ai_addrlen);
  int cerr = errno;
  freeaddrinfo(res);
  if (rc < 0 && cerr != EINPROGRESS) {
    close(fd);
    err = "can't connect to " + host;
    return false;
  }
  if (rc < 0) {
    pollfd waitc{fd, POLLOUT, 0};
    if (poll(&waitc, 1, 4000) <= 0) {
      close(fd);
      err = "weather server timed out";
      return false;
    }
    int soerr = 0;
    socklen_t sl = sizeof soerr;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
    if (soerr) {
      close(fd);
      err = "can't connect to " + host;
      return false;
    }
  }
  fcntl(fd, F_SETFL, flags);
  timeval tv{4, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  SSL_CTX *ctx = nullptr;
  SSL *ssl = nullptr;
  if (tls) {
    ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
      close(fd);
      err = "tls setup failed";
      return false;
    }
    SSL_CTX_set_default_verify_paths(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, host.c_str());
    SSL_set1_host(ssl, host.c_str());
    if (SSL_connect(ssl) != 1) {
      err = "tls handshake failed";
      SSL_free(ssl);
      SSL_CTX_free(ctx);
      close(fd);
      return false;
    }
  }
  std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
  bool wrote = true;
  if (tls) wrote = SSL_write(ssl, req.data(), (int)req.size()) == (int)req.size();
  else wrote = ::send(fd, req.data(), req.size(), MSG_NOSIGNAL) == (ssize_t)req.size();
  if (!wrote) {
    err = "request failed";
    if (ssl) SSL_free(ssl);
    if (ctx) SSL_CTX_free(ctx);
    close(fd);
    return false;
  }
  std::string raw;
  char buf[2048];
  for (;;) {
    int n = 0;
    if (tls) n = SSL_read(ssl, buf, sizeof buf);
    else n = (int)::recv(fd, buf, sizeof buf, 0);
    if (n <= 0) break;
    raw.append(buf, buf + n);
    if (raw.size() > 256 * 1024) break;
  }
  if (ssl) {
    SSL_shutdown(ssl);
    SSL_free(ssl);
  }
  if (ctx) SSL_CTX_free(ctx);
  close(fd);
  auto hdr = raw.find("\r\n\r\n");
  if (hdr == std::string::npos) {
    err = "weather server returned no header";
    return false;
  }
  body = raw.substr(hdr + 4);
  if (raw.compare(0, 12, "HTTP/1.0 200") != 0 && raw.compare(0, 12, "HTTP/1.1 200") != 0 &&
      raw.compare(0, 5, "HTTP/") == 0) {
    err = "weather server rejected the request";
    return false;
  }
  return true;
}

#ifdef MESHTOP_HAVE_SQLITE
static bool readSqlite(const std::string &path, int64_t nowMs, std::string &err) {
  sqlite3 *db = nullptr;
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
    err = db ? sqlite3_errmsg(db) : "can't open weewx database";
    if (db) sqlite3_close(db);
    return false;
  }
  const char *sql =
      "SELECT dateTime, usUnits, outTemp, outHumidity, barometer, windDir, windSpeed, windGust FROM archive "
      "ORDER BY dateTime DESC LIMIT 1";
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) {
    err = sqlite3_errmsg(db);
    sqlite3_close(db);
    return false;
  }
  if (sqlite3_step(st) != SQLITE_ROW) {
    sqlite3_finalize(st);
    sqlite3_close(db);
    err = "weewx archive is empty";
    return false;
  }
  int64_t ts = sqlite3_column_int64(st, 0);
  int us = sqlite3_column_int(st, 1);
  auto col = [&](int i) { return sqlite3_column_type(st, i) == SQLITE_NULL ? NAN : sqlite3_column_double(st, i); };
  double temp = col(2), rh = col(3), baro = col(4), deg = col(5), speed = col(6), gust = col(7);
  sqlite3_finalize(st);
  std::time_t sec = (std::time_t)ts;
  std::tm local{};
  localtime_r(&sec, &local);
  local.tm_hour = local.tm_min = local.tm_sec = 0;
  int64_t midnight = (int64_t)std::mktime(&local);
  double rain = 0;
  if (sqlite3_prepare_v2(db, "SELECT SUM(rain) FROM archive WHERE dateTime >= ?1", -1, &st, nullptr) == SQLITE_OK) {
    sqlite3_bind_int64(st, 1, midnight);
    if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL) rain = sqlite3_column_double(st, 0);
    sqlite3_finalize(st);
  }
  sqlite3_close(db);
  Obs next;
  fromUs(next, us ? us : 1, temp, rh, baro, deg, speed, gust, rain);
  next.ts = ts * 1000;
  if (!next.ok) {
    err = "latest archive row has no temperature";
    return false;
  }
  std::lock_guard<std::mutex> g(mu);
  obs = next;
  status = "archive row loaded";
  (void)nowMs;
  return true;
}
#else
static bool readSqlite(const std::string &, int64_t, std::string &err) {
  err = "this build has no SQLite (install libsqlite3-dev and rebuild)";
  return false;
}
#endif

static void mqttLoop(std::string host, int port, std::string user, std::string pass, std::string topic) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return;
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *res = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
    close(fd);
    return;
  }
  bool up = connect(fd, res->ai_addr, res->ai_addrlen) == 0;
  freeaddrinfo(res);
  if (!up) {
    close(fd);
    return;
  }
  auto sendAll = [&](const std::string &b) { return ::send(fd, b.data(), b.size(), MSG_NOSIGNAL) == (ssize_t)b.size(); };
  std::string id = "meshtop";
  std::string conn;
  auto addStr = [&](const std::string &s) {
    conn.push_back((char)(s.size() >> 8));
    conn.push_back((char)s.size());
    conn += s;
  };
  conn += std::string("\x00\x04MQTT\x04", 7);
  conn.push_back(user.empty() ? 0x02 : 0xC2);
  conn.push_back(0);
  conn.push_back(60);
  addStr(id);
  if (!user.empty()) {
    addStr(user);
    addStr(pass);
  }
  std::string pkt;
  pkt.push_back(0x10);
  size_t n = conn.size();
  do {
    uint8_t b = n & 0x7f;
    n >>= 7;
    if (n) b |= 0x80;
    pkt.push_back((char)b);
  } while (n);
  pkt += conn;
  if (!sendAll(pkt)) {
    close(fd);
    return;
  }
  std::string sub;
  sub.push_back(0);
  sub.push_back(1);
  sub.push_back((char)(topic.size() >> 8));
  sub.push_back((char)topic.size());
  sub += topic;
  sub.push_back(0);
  std::string sp;
  sp.push_back((char)0x82);
  sp.push_back((char)sub.size());
  sp += sub;
  sendAll(sp);
  std::string buf;
  while (!mqttStop) {
    pollfd p{fd, POLLIN, 0};
    if (poll(&p, 1, 500) <= 0) continue;
    char tmp[2048];
    int r = (int)::recv(fd, tmp, sizeof tmp, 0);
    if (r <= 0) break;
    buf.append(tmp, tmp + r);
    while (buf.size() >= 2) {
      uint8_t type = (uint8_t)buf[0];
      size_t mul = 1, rem = 0, i = 1;
      bool ok = false;
      for (; i < buf.size() && i < 5; i++) {
        uint8_t b = (uint8_t)buf[i];
        rem += (b & 0x7f) * mul;
        mul *= 128;
        if (!(b & 0x80)) {
          ok = true;
          i++;
          break;
        }
      }
      if (!ok || buf.size() < i + rem) break;
      if ((type & 0xF0) == 0x30 && rem >= 2) {
        size_t tlen = ((uint8_t)buf[i] << 8) | (uint8_t)buf[i + 1];
        size_t off = i + 2 + tlen;
        if (off <= i + rem) {
          std::string payload = buf.substr(off, i + rem - off);
          std::lock_guard<std::mutex> g(mu);
          mqttPayload = std::move(payload);
        }
      }
      buf.erase(0, i + rem);
    }
  }
  close(fd);
}

static void ensureMqtt(const Cfg &c) {
  if (c.source != "mqtt" || c.mqtt == mqttKey) return;
  mqttStop = true;
  if (mqttThread.joinable()) mqttThread.join();
  mqttStop = false;
  mqttKey = c.mqtt;
  std::string url = c.mqtt;
  if (url.compare(0, 7, "mqtt://") == 0) url = url.substr(7);
  std::string user, pass, hostport, topic;
  auto at = url.find('@');
  std::string rest = url;
  if (at != std::string::npos) {
    std::string auth = url.substr(0, at);
    rest = url.substr(at + 1);
    auto colon = auth.find(':');
    if (colon == std::string::npos) user = auth;
    else {
      user = auth.substr(0, colon);
      pass = auth.substr(colon + 1);
    }
  }
  auto slash = rest.find('/');
  if (slash == std::string::npos) {
    hostport = rest;
    topic = "wx/loop";
  } else {
    hostport = rest.substr(0, slash);
    topic = rest.substr(slash + 1);
  }
  std::string host = hostport;
  int port = 1883;
  auto colon = hostport.rfind(':');
  if (colon != std::string::npos) {
    host = hostport.substr(0, colon);
    port = std::atoi(hostport.c_str() + colon + 1);
  }
  mqttThread = std::thread(mqttLoop, host, port, user, pass, topic);
}

static void fetch(int64_t now) {
  Cfg c;
  {
    std::lock_guard<std::mutex> g(mu);
    c = cfg;
  }
  ensureMqtt(c);
  std::string body, err;
  bool ok = false;
  if (c.source == "file") ok = readFile(c.location, body, err) && parseObservation(body, now);
  else if (c.source == "http") ok = httpGet(c.location, body, err) && parseObservation(body, now);
  else if (c.source == "mqtt") {
    std::string payload;
    {
      std::lock_guard<std::mutex> g(mu);
      payload = mqttPayload;
    }
    if (payload.empty()) err = "waiting for MQTT";
    else ok = parseObservation(payload, now);
  } else if (c.source == "sqlite") ok = readSqlite(c.db, now, err);
  else err = "unknown weather source";
  if (!ok) {
    std::lock_guard<std::mutex> g(mu);
    status = err.empty() ? "weather data wasn't readable" : err;
  }
}

void setCfg(const Cfg &c) {
  std::lock_guard<std::mutex> g(mu);
  cfg = c;
  if (cfg.everyMin < 5) cfg.everyMin = 5;
  if (cfg.channel.empty()) cfg.channel = "#weather";
  if (cfg.channel[0] != '#') cfg.channel = "#" + cfg.channel;
  if (!cfg.on) status = "off";
}

void requestSend() {
  std::lock_guard<std::mutex> g(mu);
  sendNow = true;
}

void tick(int64_t nowMs) {
  Cfg c;
  bool want = false;
  bool force = false;
  {
    std::lock_guard<std::mutex> g(mu);
    c = cfg;
    force = sendNow;
    want = force || (cfg.on && (lastFetch == 0 || nowMs - lastFetch >= 60000));
    if (cfg.on && nextDue == 0) nextDue = nowMs;
  }
  if (!c.on && !force) return;
  if (want) {
    fetch(nowMs);
    std::lock_guard<std::mutex> g(mu);
    lastFetch = nowMs;
  }
}

bool takeSend(int64_t nowMs, std::string &channel, std::string &line) {
  std::lock_guard<std::mutex> g(mu);
  if (inFlight) return false;
  bool force = sendNow;
  if (!cfg.on && !force) return false;
  if (!force && nowMs < nextDue) return false;
  sendNow = false;
  if (!freshLocked(nowMs)) {
    status = obs.ok ? "stale, not sent" : (status == "off" ? "no weather data yet" : status);
    if (!force) nextDue = nowMs + (int64_t)cfg.everyMin * 60000;
    return false;
  }
  channel = cfg.channel;
  line = formatUnlocked();
  lastLine = line;
  armedAt = nowMs;
  inFlight = true;
  return true;
}

void noteResult(bool ok, const std::string &text) {
  std::lock_guard<std::mutex> g(mu);
  inFlight = false;
  status = text;
  int64_t now = armedAt ? armedAt : (lastFetch ? lastFetch : obs.ts);
  if (ok) {
    lastSent = now;
    nextDue = now + (int64_t)cfg.everyMin * 60000;
  } else {
    nextDue = now + 60000;
  }
}

Json statusJson(int64_t nowMs) {
  std::lock_guard<std::mutex> g(mu);
  bool metric = cfg.units == "metric";
  Json o = Json::obj();
  o["on"] = Json::boolean(cfg.on);
  o["ok"] = Json::boolean(obs.ok);
  o["stale"] = Json::boolean(obs.ok && !freshLocked(nowMs));
  o["source"] = Json::str(cfg.source);
  o["channel"] = Json::str(cfg.channel);
  o["every"] = Json::integer(cfg.everyMin);
  o["call"] = Json::str(cfg.callsign);
  o["template"] = Json::str(cfg.templ);
  o["units"] = Json::str(cfg.units);
  o["location"] = Json::str(cfg.location);
  o["mqtt"] = Json::str(cfg.mqtt);
  o["db"] = Json::str(cfg.db);
  o["status"] = Json::str(status);
  o["line"] = Json::str(obs.ok ? formatUnlocked() : lastLine);
  o["lastSent"] = Json::integer(lastSent);
  o["obsAt"] = Json::integer(obs.ts);
  if (obs.ok) {
    double temp = metric ? (obs.tempF - 32.0) * 5.0 / 9.0 : obs.tempF;
    double baro = metric ? obs.baroIn * 33.8638866667 : obs.baroIn;
    double speed = metric ? obs.mph * 1.609344 : obs.mph;
    double gust = metric ? obs.gust * 1.609344 : obs.gust;
    double rain = metric ? obs.rainIn * 25.4 : obs.rainIn;
    o["temp"] = Json::str(n0(temp) + (metric ? "C" : "F"));
    o["rh"] = Json::str(n0(obs.rh) + "%");
    o["baro"] = Json::str(metric ? n0(baro) + "hPa" : n2(baro) + "in");
    o["wind"] = Json::str(cardinal(obs.deg) + " " + n0(speed) + "g" + n0(gust) + (metric ? "kmh" : "mph"));
    o["rain"] = Json::str(metric ? n2(rain) + "mm" : n2(rain) + "in");
  }
  return o;
}

}  // namespace weather
