#include "corescope.hpp"

#include "json.hpp"
#include "privacy_gate.hpp"
#include "util.hpp"

#include "app/platform.h"

#include <cmath>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include <cstdio>

namespace corescope {

static constexpr const char *UA = "MESHtop-pi/3.1.4 (MeshCore desk screen)";

static std::atomic<int> refused_{0};
static std::atomic<int> connects_{0};
static std::atomic<bool> run_{false};

struct Shared {
  std::mutex mu;
  Config cfg;
  bool configured = false;
  bool reload = true;
  std::string areaDone;
  struct Rq {
    int kind = 0;  // 1 channels, 2 history, 3 health, 4 search
    std::string a, b;
    std::vector<std::string> keys;
  };
  std::deque<Rq> q;
};
static Shared sh;

static std::mutex evMu;
static std::deque<Event> evs;

static void post(Event e) {
  std::lock_guard<std::mutex> g(evMu);
  if (evs.size() > 400) evs.pop_front();
  evs.push_back(std::move(e));
}
bool poll(Event &e) {
  std::lock_guard<std::mutex> g(evMu);
  if (evs.empty()) return false;
  e = std::move(evs.front());
  evs.pop_front();
  return true;
}
Counters counters() { return {refused_.load(), connects_.load()}; }

static Config snap(bool *reload = nullptr) {
  std::lock_guard<std::mutex> g(sh.mu);
  if (reload) {
    *reload = sh.reload;
    sh.reload = false;
  }
  return sh.cfg;
}

void configure(const Config &c) {
  std::lock_guard<std::mutex> g(sh.mu);
  if (!sh.configured || c.server != sh.cfg.server || c.use != sh.cfg.use || c.demo != sh.cfg.demo || c.area != sh.cfg.area) sh.reload = true;
  sh.configured = true;
  sh.cfg = c;
  while (!sh.cfg.server.empty() && sh.cfg.server.back() == '/') sh.cfg.server.pop_back();
}
static void enqueue(Shared::Rq r) {
  std::lock_guard<std::mutex> g(sh.mu);
  sh.q.push_back(std::move(r));
}
void requestChannels() { enqueue({1, {}, {}, {}}); }
void requestHistory(const std::string &name, const std::string &hash) { enqueue({2, name, hash, {}}); }
void requestHealth(const std::vector<std::string> &keys) { enqueue({3, {}, {}, keys}); }
void requestSearch(const std::string &q) { enqueue({4, q, {}, {}}); }

static void status(int conn, const std::string &msg) {
  Event e;
  e.type = EV_STATUS;
  e.conn = conn;
  e.status = msg;
  post(std::move(e));
}

// ---------------------------------------------------------------- TLS / HTTP
struct Url {
  bool tls = true;
  std::string host;
  int port = 443;
  std::string path = "/";
};
static bool parseUrl(const std::string &in, Url &u) {
  std::string s = in;
  if (startsWith(s, "https://")) {
    u.tls = true;
    u.port = 443;
    s = s.substr(8);
  } else if (startsWith(s, "http://")) {
    u.tls = false;
    u.port = 80;
    s = s.substr(7);
  } else return false;
  auto slash = s.find('/');
  std::string hostport = slash == std::string::npos ? s : s.substr(0, slash);
  u.path = slash == std::string::npos ? "/" : s.substr(slash);
  if (hostport.empty()) return false;
  auto colon = hostport.rfind(':');
  if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
    u.host = hostport.substr(0, colon);
    u.port = std::atoi(hostport.c_str() + colon + 1);
    if (u.port <= 0) return false;
  } else u.host = hostport;
  return !u.host.empty();
}

struct Sock {
  int fd = -1;
  SSL_CTX *ctx = nullptr;
  SSL *ssl = nullptr;
  bool tls = false;
  void close() {
    if (ssl) {
      SSL_shutdown(ssl);
      SSL_free(ssl);
      ssl = nullptr;
    }
    if (ctx) {
      SSL_CTX_free(ctx);
      ctx = nullptr;
    }
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
  }
  ~Sock() { close(); }
  bool dial(const std::string &host, int port, bool wantTls, std::string &err) {
    close();
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    addrinfo *res = nullptr;
    std::string portS = std::to_string(port);
    if (getaddrinfo(host.c_str(), portS.c_str(), &hints, &res) != 0) {
      err = "DNS lookup failed for " + host;
      return false;
    }
    for (addrinfo *p = res; p; p = p->ai_next) {
      fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
      if (fd < 0) continue;
      timeval tv{};
      tv.tv_sec = 20;
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      if (::connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
      ::close(fd);
      fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
      err = "no connection to " + host;
      return false;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    tls = wantTls;
    if (!wantTls) return true;
    ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
      err = "TLS init failed";
      close();
      return false;
    }
    SSL_CTX_set_default_verify_paths(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    ssl = SSL_new(ctx);
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, host.c_str());
    SSL_set1_host(ssl, host.c_str());
    int64_t deadline = wallMs() + 20000;
    for (;;) {
      int r = SSL_connect(ssl);
      if (r == 1) return true;
      int e = SSL_get_error(ssl, r);
      short ev = 0;
      if (e == SSL_ERROR_WANT_READ) ev = POLLIN;
      else if (e == SSL_ERROR_WANT_WRITE) ev = POLLOUT;
      else {
        err = "secure connection failed";
        unsigned long er = ERR_get_error();
        if (er) err += std::string(" (") + ERR_error_string(er, nullptr) + ")";
        close();
        return false;
      }
      int wait = (int)(deadline - wallMs());
      if (wait <= 0) {
        err = "secure connection timed out";
        close();
        return false;
      }
      pollfd pfd{fd, ev, 0};
      poll(&pfd, 1, std::min(wait, 1000));
    }
  }
  bool writeAll(const uint8_t *d, size_t n) {
    size_t off = 0;
    int64_t deadline = wallMs() + 20000;
    while (off < n) {
      int r;
      if (tls) {
        r = SSL_write(ssl, d + off, (int)(n - off));
        if (r <= 0) {
          int e = SSL_get_error(ssl, r);
          if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) return false;
          r = 0;
        }
      } else {
        r = (int)::send(fd, d + off, n - off, MSG_NOSIGNAL);
        if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return false;
        if (r < 0) r = 0;
      }
      off += r;
      if (off < n) {
        if (wallMs() > deadline) return false;
        pollfd pfd{fd, POLLOUT, 0};
        poll(&pfd, 1, 200);
      }
    }
    return true;
  }
  // Append newly received bytes. false = closed or error.
  bool readSome(std::string &buf, int waitMs) {
    pollfd pfd{fd, POLLIN, 0};
    poll(&pfd, 1, waitMs);
    if (!(pfd.revents & (POLLIN | POLLHUP | POLLERR))) return true;
    char tmp[8192];
    int r;
    if (tls) {
      r = SSL_read(ssl, tmp, sizeof tmp);
      if (r <= 0) {
        int e = SSL_get_error(ssl, r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return true;
        return false;
      }
    } else {
      r = (int)::recv(fd, tmp, sizeof tmp, 0);
      if (r == 0) return false;
      if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
    }
    buf.append(tmp, tmp + r);
    return true;
  }
};

// allow() is checked before any socket. Callers are coreGet (after the privacy gate) and
// nominatimGet (area lookup only, host fixed to nominatim.openstreetmap.org).
static int httpGetCode(const std::string &url, std::string &body, bool (*allow)(const std::string &)) {
  if (!allow(url)) return -101;
  Url u;
  if (!parseUrl(url, u)) return -101;
  for (int hop = 0; hop < 2; hop++) {
    Sock s;
    std::string err;
    connects_++;
    if (!s.dial(u.host, u.port, u.tls, err)) return -1;
    std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + "\r\nUser-Agent: " + UA +
                      "\r\nAccept: application/json\r\nConnection: close\r\n\r\n";
    if (!s.writeAll((const uint8_t *)req.data(), req.size())) return -1;
    std::string raw;
    int64_t deadline = wallMs() + 25000;
    while (raw.find("\r\n\r\n") == std::string::npos) {
      if (wallMs() > deadline) return -2;
      if (!s.readSome(raw, 200)) return -2;
      if (raw.size() > 1024 * 1024) return -2;
    }
    auto hdrEnd = raw.find("\r\n\r\n");
    std::string headers = raw.substr(0, hdrEnd);
    int code = 0;
    if (headers.size() >= 12) code = std::atoi(headers.c_str() + 9);
    if (code >= 300 && code < 400 && hop == 0) {
      auto lp = lowerCopy(headers).find("\nlocation:");
      if (lp == std::string::npos) return code;
      lp = headers.find(':', lp);
      auto eol = headers.find("\r\n", lp);
      std::string loc = headers.substr(lp + 1, eol - lp - 1);
      while (!loc.empty() && loc.front() == ' ') loc.erase(loc.begin());
      if (startsWith(loc, "/")) loc = std::string(u.tls ? "https://" : "http://") + u.host + loc;
      if (!allow(loc) || !parseUrl(loc, u)) return -101;
      continue;
    }
    std::string rest = raw.substr(hdrEnd + 4);
    bool chunked = lowerCopy(headers).find("transfer-encoding: chunked") != std::string::npos;
    auto clpos = lowerCopy(headers).find("content-length:");
    if (chunked) {
      raw = std::move(rest);
      std::string out;
      for (;;) {
        while (raw.find("\r\n") == std::string::npos) {
          if (wallMs() > deadline || !s.readSome(raw, 200)) return -2;
        }
        size_t line = raw.find("\r\n");
        size_t sz = std::strtoul(raw.c_str(), nullptr, 16);
        raw.erase(0, line + 2);
        if (sz == 0) break;
        if (out.size() + sz > 32 * 1024 * 1024) return -3;
        while (raw.size() < sz + 2) {
          if (wallMs() > deadline || !s.readSome(raw, 200)) return -2;
        }
        out.append(raw, 0, sz);
        raw.erase(0, sz + 2);
      }
      body = std::move(out);
    } else if (clpos != std::string::npos) {
      size_t need = (size_t)std::atoll(headers.c_str() + clpos + 15);
      if (need > 32 * 1024 * 1024) return -3;
      raw = std::move(rest);
      while (raw.size() < need) {
        if (wallMs() > deadline || !s.readSome(raw, 200)) return -2;
      }
      raw.resize(need);
      body = std::move(raw);
    } else {
      raw = std::move(rest);
      while (wallMs() < deadline) {
        size_t before = raw.size();
        if (!s.readSome(raw, 80)) break;
        if (raw.size() == before) {
          pollfd pfd{s.fd, POLLIN, 0};
          if (poll(&pfd, 1, 40) == 0) break;
        }
        if (raw.size() > 32 * 1024 * 1024) return -3;
      }
      body = std::move(raw);
    }
    return code;
  }
  return -1;
}

static std::string serverBase() {
  std::lock_guard<std::mutex> g(sh.mu);
  return sh.cfg.server;
}
static bool allowCore(const std::string &url) {
  std::string base = serverBase();
  return !base.empty() && (url == base || startsWith(url, base + "/"));
}
static bool allowNominatim(const std::string &url) { return startsWith(url, "https://nominatim.openstreetmap.org/"); }

// Privacy gate: radio-only and demo return before any socket. The URL must be this server.
static int coreGet(const std::string &url, std::string &body) {
  bool demo, use;
  {
    std::lock_guard<std::mutex> g(sh.mu);
    demo = sh.cfg.demo;
    use = sh.cfg.use;
  }
  if (coreScopeBlocked(use, demo)) {
    refused_++;
    return -100;
  }
  return httpGetCode(url, body, allowCore);
}

static int nominatimGet(const std::string &url, std::string &body) { return httpGetCode(url, body, allowNominatim); }

// ---------------------------------------------------------------- WebSocket (CoreScope /ws only)
struct Ws {
  Sock sock;
  std::string buf;
  std::string frag;
  bool open = false;
  int64_t lastRx = 0, lastPing = 0;
  void close() {
    sock.close();
    buf.clear();
    frag.clear();
    open = false;
  }
};

static bool b64(const uint8_t *d, size_t n, std::string &o) {
  static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  o.clear();
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)d[i] << 16;
    if (i + 1 < n) v |= (uint32_t)d[i + 1] << 8;
    if (i + 2 < n) v |= d[i + 2];
    o.push_back(t[(v >> 18) & 63]);
    o.push_back(t[(v >> 12) & 63]);
    o.push_back(i + 1 < n ? t[(v >> 6) & 63] : '=');
    o.push_back(i + 2 < n ? t[v & 63] : '=');
  }
  return true;
}

static bool wsSend(Sock &s, uint8_t op, const uint8_t *d, size_t n) {
  uint8_t mask[4];
  FILE *f = std::fopen("/dev/urandom", "rb");
  if (!f || std::fread(mask, 1, 4, f) != 4) {
    if (f) std::fclose(f);
    mask[0] = 1;
    mask[1] = 2;
    mask[2] = 3;
    mask[3] = 4;
  } else std::fclose(f);
  std::vector<uint8_t> fr;
  fr.push_back((uint8_t)(0x80 | op));
  if (n < 126) fr.push_back((uint8_t)(0x80 | n));
  else if (n < 65536) {
    fr.push_back(0x80 | 126);
    fr.push_back((uint8_t)(n >> 8));
    fr.push_back((uint8_t)n);
  } else return false;
  fr.insert(fr.end(), mask, mask + 4);
  for (size_t i = 0; i < n; i++) fr.push_back(d[i] ^ mask[i & 3]);
  return s.writeAll(fr.data(), fr.size());
}

// First line is the privacy gate. No socket until CoreScope is allowed, and only to this server's /ws.
static bool startWs(Ws &ws) {
  bool demo, use;
  std::string base;
  {
    std::lock_guard<std::mutex> g(sh.mu);
    demo = sh.cfg.demo;
    use = sh.cfg.use;
    base = sh.cfg.server;
  }
  if (coreScopeBlocked(use, demo)) {
    refused_++;
    return false;
  }
  std::string url = base + "/ws";
  if (!allowCore(url)) return false;
  Url u;
  if (!parseUrl(url, u)) return false;
  ws.close();
  std::string err;
  connects_++;
  if (!ws.sock.dial(u.host, u.port, u.tls, err)) {
    status(st::CONN_ERR, "Live feed: " + err);
    return false;
  }
  uint8_t rnd[16];
  FILE *f = std::fopen("/dev/urandom", "rb");
  if (!f || std::fread(rnd, 1, 16, f) != 16) {
    if (f) std::fclose(f);
    for (int i = 0; i < 16; i++) rnd[i] = (uint8_t)(i * 17 + 3);
  } else std::fclose(f);
  std::string key;
  b64(rnd, 16, key);
  std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " +
                    key + "\r\nSec-WebSocket-Version: 13\r\nUser-Agent: " + UA + "\r\n\r\n";
  if (!ws.sock.writeAll((const uint8_t *)req.data(), req.size())) {
    ws.close();
    return false;
  }
  int64_t deadline = wallMs() + 15000;
  while (ws.buf.find("\r\n\r\n") == std::string::npos) {
    if (wallMs() > deadline || !ws.sock.readSome(ws.buf, 200)) {
      ws.close();
      status(st::CONN_ERR, "Live feed handshake failed");
      return false;
    }
  }
  if (ws.buf.find("101") == std::string::npos) {
    ws.close();
    status(st::CONN_ERR, "Live feed was refused");
    return false;
  }
  auto end = ws.buf.find("\r\n\r\n");
  ws.buf.erase(0, end + 4);
  ws.open = true;
  ws.lastRx = ws.lastPing = wallMs();
  std::string host = u.host;
  status(st::CONN_LIVE, "Live from " + host);
  return true;
}

static bool nextFrame(Ws &ws, uint8_t &op, std::string &payload) {
  for (;;) {
    if (ws.buf.size() < 2) return false;
    const uint8_t *d = (const uint8_t *)ws.buf.data();
    bool fin = d[0] & 0x80;
    uint8_t opcode = d[0] & 0x0F;
    bool masked = d[1] & 0x80;
    uint64_t len = d[1] & 0x7F;
    size_t hdr = 2;
    if (len == 126) {
      if (ws.buf.size() < 4) return false;
      len = ((uint16_t)d[2] << 8) | d[3];
      hdr = 4;
    } else if (len == 127) {
      if (ws.buf.size() < 10) return false;
      len = 0;
      for (int i = 0; i < 8; i++) len = (len << 8) | d[2 + i];
      hdr = 10;
    }
    size_t mask = masked ? 4 : 0;
    if (len > 8 * 1024 * 1024 || ws.buf.size() < hdr + mask + len) return false;
    std::string pl(ws.buf, hdr + mask, len);
    if (masked) {
      const uint8_t *m = d + hdr;
      for (size_t i = 0; i < pl.size(); i++) pl[i] = (char)(pl[i] ^ m[i & 3]);
    }
    ws.buf.erase(0, hdr + mask + (size_t)len);
    if (opcode == 0) opcode = op;  // continuation keeps the caller's last opcode via frag
    if (!fin) {
      ws.frag += pl;
      op = opcode ? opcode : op;
      continue;
    }
    if (!ws.frag.empty()) {
      pl = ws.frag + pl;
      ws.frag.clear();
    }
    op = opcode;
    payload = std::move(pl);
    return true;
  }
}

// ---------------------------------------------------------------- JSON helpers
static std::string js(const Json &o, const char *k) {
  const Json *p = o.find(k);
  if (!p || p->isNull()) return "";
  if (p->isStr()) return p->s;
  if (p->isNum()) return p->isInt ? std::to_string(p->i) : std::to_string(p->n);
  return "";
}
static double jn(const Json &o, const char *k) {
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
static int64_t jt(const Json &o, const char *k) {
  const Json *p = o.find(k);
  if (!p || p->isNull()) return 0;
  if (p->isNum()) return parseTimeAny("", p->n, true);
  if (p->isStr()) return parseTimeAny(p->s, 0, false);
  return 0;
}
static bool validLL(double la, double lo) { return la >= -85 && la <= 85 && lo >= -180 && lo <= 180 && !(la == 0 && lo == 0); }

static void strList(const Json *v, std::vector<std::string> &out) {
  if (!v || v->isNull()) return;
  if (v->isArr()) {
    for (auto &e : v->a) {
      if (e.isStr()) out.push_back(e.s);
      else if (e.isNum()) out.push_back(e.isInt ? std::to_string(e.i) : std::to_string(e.n));
    }
    return;
  }
  if (v->isStr() && !v->s.empty() && v->s[0] == '[') {
    Json d;
    if (Json::parse(v->s, d)) strList(&d, out);
  }
}

static std::string normScopeToken(std::string s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '#')) s.erase(s.begin());
  while (!s.empty() && s.back() == ' ') s.pop_back();
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  if (s.empty() || s == "*" || s.size() > 30) return "";
  if (s.front() == '-' || s.back() == '-') return "";
  for (char c : s) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    if (!ok) return "";
  }
  return s;
}
static void addScopeToken(std::string &out, const std::string &raw) {
  std::string piece;
  auto flush = [&] {
    std::string code = normScopeToken(piece);
    piece.clear();
    if (code.empty()) return;
    size_t at = 0;
    while (at <= out.size()) {
      size_t comma = out.find(',', at);
      std::string one = out.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
      if (one == code) return;
      if (comma == std::string::npos) break;
      at = comma + 1;
    }
    if (!out.empty()) out.push_back(',');
    out += code;
  };
  for (char c : raw) {
    if (c == ',' || c == ' ' || c == ';' || c == '|') flush();
    else piece.push_back(c);
  }
  flush();
}
static std::string scopesFrom(const Json &o) {
  std::string out;
  addScopeToken(out, js(o, "default_scope"));
  addScopeToken(out, js(o, "configured_scope"));
  const Json *cfg = o.find("configured_scope");
  if (cfg && cfg->isArr())
    for (auto &e : cfg->a)
      if (e.isStr()) addScopeToken(out, e.s);
  const Json *decl = o.find("declared_regions");
  if (decl && decl->isArr())
    for (auto &e : decl->a)
      if (e.isStr()) addScopeToken(out, e.s);
  return out;
}
static st::Node nodeFrom(const Json &o) {
  st::Node n;
  std::string key = js(o, "public_key");
  if (key.empty()) key = js(o, "pubKey");
  for (char &c : key)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  n.key = key;
  n.name = js(o, "name");
  double la = jn(o, "lat"), lo = jn(o, "lon");
  if (!std::isnan(la) && validLL(la, lo)) {
    n.hasLoc = true;
    n.lat = la;
    n.lon = lo;
  }
  n.last = std::max(jt(o, "last_heard"), jt(o, "last_seen"));
  std::string role = js(o, "role");
  n.role = st::parseRole(role);
  if (n.role == st::ROLE_REPEATER || n.role == st::ROLE_ROOM) n.floodScopes = scopesFrom(o);
  return n;
}

static void onPacketText(const std::string &text) {
  if (text.size() >= 20 && text.compare(0, 20, "{\"type\":\"heartbeat\"}") == 0) return;
  Json doc;
  if (!Json::parse(text, doc) || !doc.isObj()) return;
  if (doc.strv("type") != "packet") return;
  const Json *data = doc.find("data");
  if (!data || !data->isObj()) return;
  st::PacketIn p;
  p.hash = js(*data, "hash");
  p.observerId = js(*data, "observer_id");
  p.observerName = js(*data, "observer_name");
  double snr = jn(*data, "snr");
  if (!std::isnan(snr)) {
    p.hasSnr = true;
    p.snr = (float)snr;
  }
  const Json *dec = data->find("decoded");
  const Json *pl = nullptr;
  if (dec && dec->isObj()) {
    const Json *header = dec->find("header");
    if (header && header->isObj()) p.typeName = js(*header, "payloadTypeName");
    pl = dec->find("payload");
    const Json *path = dec->find("path");
    if (path && path->isObj()) strList(path->find("hops"), p.hops);
  }
  if (p.typeName.empty()) p.typeName = "UNKNOWN";
  p.origin = "corescope";
  Json decodedStr;
  if ((!pl || !pl->isObj()) && data->find("decoded_json") && data->find("decoded_json")->isStr()) {
    if (Json::parse(data->find("decoded_json")->s, decodedStr) && decodedStr.isObj()) pl = &decodedStr;
  }
  auto takePayload = [&](const Json &src) {
    if (p.pubKey.empty()) p.pubKey = js(src, "pubKey");
    if (p.name.empty()) p.name = js(src, "name");
    if (p.channel.empty()) p.channel = js(src, "channel");
    if (p.sender.empty()) p.sender = js(src, "sender");
    if (p.text.empty()) p.text = js(src, "text");
    if (!p.hasLoc) {
      double la = jn(src, "lat"), lo = jn(src, "lon");
      if (!std::isnan(la) && validLL(la, lo)) {
        p.hasLoc = true;
        p.lat = la;
        p.lon = lo;
      }
    }
    if (p.typeName.empty() || p.typeName == "UNKNOWN" || p.typeName == "GRP_TXT") {
      std::string kind = js(src, "type");
      if (kind == "CHAN") p.typeName = "GRP_TXT";
    }
  };
  if (pl && pl->isObj()) {
    takePayload(*pl);
    const Json *inner = pl->find("payload");
    if (inner && inner->isObj() && p.channel.empty() && p.text.empty()) takePayload(*inner);
  }
  if (p.channel.empty() && p.text.empty() && data->find("decoded_json") && data->find("decoded_json")->isStr()) {
    Json decodedStr;
    if (Json::parse(data->find("decoded_json")->s, decodedStr) && decodedStr.isObj()) takePayload(decodedStr);
  }
  double rssi = jn(*data, "rssi");
  if (!std::isnan(rssi)) {
    p.hasRssi = true;
    p.rssi = (int)rssi;
  }
  p.rawHex = js(*data, "raw");
  if (p.rawHex.empty()) p.rawHex = js(*data, "payload_hex");
  if (p.rawHex.size() > 480) p.rawHex.resize(480);
  strList(data->find("path_json"), p.hops);
  strList(data->find("resolved_path"), p.resolved);
  if (p.resolved.size() != p.hops.size()) p.resolved.clear();
  Event e;
  e.type = EV_PACKET;
  e.pkt = std::move(p);
  post(std::move(e));
}

static bool loadDirectory(const std::string &base) {
  status(st::CONN_WAIT, "Loading observers...");
  std::string body;
  int code = coreGet(base + "/api/observers", body);
  if (code == -100) return false;
  if (code != 200) {
    status(st::CONN_ERR, code > 0 ? "Server error " + std::to_string(code) : "No connection to CoreScope");
    return false;
  }
  Json doc;
  if (!Json::parse(body, doc)) {
    status(st::CONN_ERR, "Observer list wasn't readable");
    return false;
  }
  Event ev;
  ev.type = EV_OBSERVERS;
  const Json *arr = doc.find("observers");
  if (arr && arr->isArr()) {
    for (auto &ob : arr->a) {
      if (!ob.isObj()) continue;
      st::Observer o;
      o.id = js(ob, "id");
      o.name = js(ob, "name");
      o.iata = js(ob, "iata");
      double la = jn(ob, "lat"), lo = jn(ob, "lon");
      if (!std::isnan(la) && validLL(la, lo)) {
        o.hasLoc = true;
        o.lat = la;
        o.lon = lo;
      }
      o.last = std::max(jt(ob, "last_packet_at"), jt(ob, "last_seen"));
      double pkh = jn(ob, "packetsLastHour");
      o.pkh = std::isnan(pkh) ? 0 : (int)pkh;
      ev.observers.push_back(std::move(o));
    }
  }
  post(std::move(ev));
  int total = 0;
  for (int page = 0, offset = 0; page < 40; page++) {
    status(st::CONN_WAIT, "Loading nodes... " + std::to_string(total));
    code = coreGet(base + "/api/nodes?limit=500&offset=" + std::to_string(offset), body);
    if (code == -100) return false;
    if (code != 200) {
      if (total == 0) {
        status(st::CONN_ERR, "Node list failed");
        return false;
      }
      break;
    }
    if (!Json::parse(body, doc)) break;
    Event ne;
    ne.type = EV_NODES;
    const Json *nodes = doc.find("nodes");
    if (nodes && nodes->isArr()) {
      for (auto &o : nodes->a) {
        if (!o.isObj()) continue;
        st::Node n = nodeFrom(o);
        if (!n.key.empty()) ne.nodes.push_back(std::move(n));
      }
    }
    int got = (int)ne.nodes.size();
    total += got;
    bool more = doc.boolv("has_more", false) || doc.boolv("hasMore", false);
    post(std::move(ne));
    offset += got;
    if (!more || got == 0) break;
  }
  Event done;
  done.type = EV_DIR_DONE;
  post(std::move(done));
  std::fprintf(stderr, "[corescope] directory: %d nodes\n", total);
  return true;
}

static void doChannels(const std::string &base) {
  std::string body;
  if (coreGet(base + "/api/channels", body) != 200) return;
  Json doc;
  if (!Json::parse(body, doc)) return;
  Event e;
  e.type = EV_CHANNELS;
  const Json *arr = doc.find("channels");
  if (arr && arr->isArr()) {
    for (auto &c : arr->a) {
      if (!c.isObj()) continue;
      st::ChannelInfo ci;
      ci.hash = js(c, "hash");
      ci.name = js(c, "name");
      if (ci.hash.empty()) ci.hash = ci.name;
      if (ci.name.empty()) ci.name = ci.hash;
      if (ci.hash.empty()) continue;
      ci.last = js(c, "lastMessage").substr(0, 80);
      ci.who = js(c, "lastSender").substr(0, 30);
      double count = jn(c, "messageCount");
      ci.count = std::isnan(count) ? 0 : (int)count;
      ci.ts = jt(c, "lastActivity");
      e.channels.push_back(std::move(ci));
    }
  }
  post(std::move(e));
}

static void doHistory(const std::string &base, const std::string &name, const std::string &hash) {
  std::string body;
  std::string id = hash.empty() ? name : hash;
  if (coreGet(base + "/api/channels/" + urlEnc(id) + "/messages?limit=60", body) != 200) return;
  Json doc;
  if (!Json::parse(body, doc)) return;
  Event e;
  e.type = EV_HISTORY;
  e.text = name;
  const Json *arr = doc.find("messages");
  if (arr && arr->isArr()) {
    for (auto &m : arr->a) {
      if (!m.isObj()) continue;
      st::ChatMsg c;
      c.id = js(m, "packetHash");
      c.who = js(m, "sender").substr(0, 30);
      if (c.who.empty()) c.who = "unknown";
      c.text = js(m, "text").substr(0, 300);
      c.ts = jt(m, "timestamp");
      if (!c.ts) c.ts = jt(m, "first_seen");
      if (c.id.empty()) c.id = std::to_string(c.ts);
      double rep = jn(m, "repeats");
      c.rep = std::isnan(rep) ? 1 : (int)rep;
      double h = jn(m, "hops");
      c.hops = std::isnan(h) ? -1 : (int)h;
      double sn = jn(m, "snr");
      if (!std::isnan(sn)) {
        c.hasSnr = true;
        c.snr = (float)sn;
      }
      const Json *obs = m.find("observers");
      if (obs && obs->isArr())
        for (auto &ob : obs->a)
          if (c.obs.size() < 12 && ob.isStr()) c.obs.push_back(ob.s.substr(0, 30));
      e.msgs.push_back(std::move(c));
    }
  }
  std::sort(e.msgs.begin(), e.msgs.end(), [](const st::ChatMsg &a, const st::ChatMsg &b) { return a.ts < b.ts; });
  post(std::move(e));
}

static void doHealth(const std::string &base, const std::vector<std::string> &keys) {
  Event e;
  e.type = EV_HEALTH;
  for (auto &k : keys) {
    Health h;
    h.key = k;
    std::string body;
    if (coreGet(base + "/api/nodes/" + urlEnc(k) + "/health", body) == 200) {
      Json doc;
      if (Json::parse(body, doc) && doc.isObj()) {
        const Json *node = doc.find("node");
        const Json *stats = doc.find("stats");
        if (node && node->isObj()) {
          h.name = js(*node, "name");
          h.role = js(*node, "role");
          double la = jn(*node, "lat"), lo = jn(*node, "lon");
          if (!std::isnan(la) && validLL(la, lo)) {
            h.hasLoc = true;
            h.lat = la;
            h.lon = lo;
          }
          h.last = jt(*node, "last_seen");
        }
        if (stats && stats->isObj()) {
          h.last = std::max(h.last, jt(*stats, "lastHeard"));
          double s = jn(*stats, "avgSnr");
          if (!std::isnan(s)) {
            h.hasSnr = true;
            h.snr = (float)s;
          }
          double t = jn(*stats, "packetsToday");
          h.today = std::isnan(t) ? -1 : (int)t;
        }
        const Json *obs = doc.find("observers");
        if (obs && obs->isArr()) h.observers = (int)obs->a.size();
      }
    }
    e.health.push_back(std::move(h));
  }
  post(std::move(e));
}

static void doSearch(const std::string &base, const std::string &q) {
  std::string body;
  if (coreGet(base + "/api/nodes/search?q=" + urlEnc(q), body) != 200) return;
  Json doc;
  if (!Json::parse(body, doc)) return;
  Event e;
  e.type = EV_SEARCH;
  e.text = q;
  const Json *nodes = doc.find("nodes");
  if (nodes && nodes->isArr()) {
    for (auto &o : nodes->a) {
      if (!o.isObj()) continue;
      st::Node n = nodeFrom(o);
      if (!n.key.empty()) e.nodes.push_back(std::move(n));
    }
  }
  post(std::move(e));
}

static void geocode(const std::string &area) {
  Event e;
  e.type = EV_CENTER;
  e.text = area;
  double a, b;
  char tail;
  if (std::sscanf(area.c_str(), "%lf , %lf %c", &a, &b, &tail) == 2 && validLL(a, b)) {
    e.ok = true;
    e.lat = a;
    e.lon = b;
    post(std::move(e));
    return;
  }
  std::string url = "https://nominatim.openstreetmap.org/search?format=json&limit=1&q=" + urlEnc(area);
  std::string body;
  if (nominatimGet(url, body) == 200) {
    Json doc;
    if (Json::parse(body, doc) && doc.isArr() && !doc.a.empty() && doc.a[0].isObj()) {
      double la = jn(doc.a[0], "lat"), lo = jn(doc.a[0], "lon");
      if (!std::isnan(la) && validLL(la, lo)) {
        e.ok = true;
        e.lat = la;
        e.lon = lo;
      }
    }
  }
  post(std::move(e));
}

static void pumpWs(Ws &ws) {
  if (!ws.open) return;
  if (!ws.sock.readSome(ws.buf, 50)) {
    ws.close();
    status(st::CONN_WAIT, "Live feed disconnected, retrying...");
    return;
  }
  uint8_t op = 1;
  std::string payload;
  while (nextFrame(ws, op, payload)) {
    ws.lastRx = wallMs();
    if (op == 0x9) {
      wsSend(ws.sock, 0xA, (const uint8_t *)payload.data(), payload.size());
    } else if (op == 0x8) {
      ws.close();
      status(st::CONN_WAIT, "Live feed closed, retrying...");
      return;
    } else if (op == 0x1) onPacketText(payload);
  }
  int64_t t = wallMs();
  if (t - ws.lastPing > 25000) {
    ws.lastPing = t;
    wsSend(ws.sock, 0x9, (const uint8_t *)"pi", 2);
  }
  if (t - ws.lastRx > 90000) {
    ws.close();
    status(st::CONN_WAIT, "Live feed went quiet, retrying...");
  }
}

static void threadMain() {
  Ws ws;
  bool haveDir = false;
  std::string loadedServer;
  while (run_) {
    bool reload = false;
    bool configured = false;
    Config cfg;
    {
      std::lock_guard<std::mutex> g(sh.mu);
      configured = sh.configured;
      reload = sh.reload;
      sh.reload = false;
      cfg = sh.cfg;
    }
    if (!configured) {
      pollfd dummy{-1, 0, 0};
      poll(&dummy, 0, 100);
      continue;
    }
    if (reload) {
      ws.close();
      haveDir = false;
      loadedServer.clear();
    }
    if (coreScopeBlocked(cfg.use, cfg.demo)) {
      if (ws.open) ws.close();
      haveDir = false;
      if (!cfg.demo) {
        bool need = false;
        {
          std::lock_guard<std::mutex> g(sh.mu);
          need = sh.areaDone != cfg.area;
          if (need) sh.areaDone = cfg.area;
        }
        if (need && !cfg.area.empty()) geocode(cfg.area);
        static int offPosted = 0;
        if (!offPosted) {
          offPosted = 1;
          status(-1, "CoreScope is off");
        }
      }
      Shared::Rq rq;
      bool have = false;
      {
        std::lock_guard<std::mutex> g(sh.mu);
        if (!sh.q.empty()) {
          rq = std::move(sh.q.front());
          sh.q.pop_front();
          have = true;
        }
      }
      // Still call the gated helpers so a queued fetch cannot skip the privacy check.
      if (have && !cfg.demo) {
        if (rq.kind == 1) doChannels(cfg.server);
        else if (rq.kind == 2) doHistory(cfg.server, rq.a, rq.b);
        else if (rq.kind == 3) doHealth(cfg.server, rq.keys);
        else if (rq.kind == 4) doSearch(cfg.server, rq.a);
      }
      pollfd dummy{-1, 0, 0};
      poll(&dummy, 0, 200);
      continue;
    }
    if (cfg.server != loadedServer) {
      haveDir = false;
      loadedServer = cfg.server;
      bool need = false;
      {
        std::lock_guard<std::mutex> g(sh.mu);
        need = sh.areaDone != cfg.area;
        if (need) sh.areaDone = cfg.area;
      }
      if (need && !cfg.area.empty()) geocode(cfg.area);
    }
    if (!haveDir) {
      if (!loadDirectory(cfg.server)) {
        pollfd dummy{-1, 0, 0};
        poll(&dummy, 0, 3000);
        continue;
      }
      haveDir = true;
      doChannels(cfg.server);
    }
    if (!ws.open) {
      if (!startWs(ws)) {
        pollfd dummy{-1, 0, 0};
        poll(&dummy, 0, 4000);
        continue;
      }
    }
    pumpWs(ws);
    Shared::Rq rq;
    bool have = false;
    {
      std::lock_guard<std::mutex> g(sh.mu);
      if (!sh.q.empty()) {
        rq = std::move(sh.q.front());
        sh.q.pop_front();
        have = true;
      }
    }
    if (!have) continue;
    if (coreScopeBlocked(snap().use, snap().demo)) continue;
    if (rq.kind == 1) doChannels(cfg.server);
    else if (rq.kind == 2) doHistory(cfg.server, rq.a, rq.b);
    else if (rq.kind == 3) doHealth(cfg.server, rq.keys);
    else if (rq.kind == 4) doSearch(cfg.server, rq.a);
  }
  ws.close();
}

static std::thread worker;

void start() {
  if (run_) return;
  run_ = true;
  worker = std::thread(threadMain);
}
void stop() {
  if (!run_) return;
  run_ = false;
  if (worker.joinable()) worker.join();
}

}  // namespace corescope
