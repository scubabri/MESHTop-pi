#include "http.hpp"

#include "util.hpp"
#include "ws_queue.hpp"

#include <openssl/sha.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <thread>
#include <unistd.h>

#include <poll.h>

namespace http {

std::string Request::hdr(const std::string &name) const {
  for (auto &h : headers)
    if (h.first == name) return h.second;
  return "";
}

struct WsConn {
  int fd = -1;
  std::mutex mu;
  std::atomic<bool> open{true};
  WsOut box;  // whole frames only; a frame that has started writing is finished
  std::string host;
  std::string peer;
  std::string clientIp;
  std::string ua;
  std::string why = "server stopped";
  std::string tab;
  int whyErrno = 0;
  unsigned closeCode = 0;
  int64_t openedAt = 0;
  int64_t seenAt = 0;   // last ping, pong, or any other frame from this client
  int64_t wroteAt = 0;  // last time a byte actually left for this client
};

// One stalled browser must not freeze the radio loop. Sends are non-blocking.
// A full snapshot replaces the previous unsent one instead of filling this queue.
static std::atomic<uint64_t> gWsConnects{0}, gWsDisconnects{0}, gWsDropped{0};

struct Server::Shared {
  std::mutex mu;
  std::vector<std::shared_ptr<WsConn>> clients;
};

static bool writeAll(int fd, const uint8_t *d, size_t n) {
  size_t off = 0;
  while (off < n) {
    ssize_t w = ::send(fd, d + off, n - off, MSG_NOSIGNAL);
    if (w < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (w == 0) return false;
    off += (size_t)w;
  }
  return true;
}
static bool writeAll(int fd, const std::string &s) { return writeAll(fd, (const uint8_t *)s.data(), s.size()); }

static std::string b64(const uint8_t *d, size_t n) {
  static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)d[i] << 16;
    if (i + 1 < n) v |= (uint32_t)d[i + 1] << 8;
    if (i + 2 < n) v |= d[i + 2];
    o.push_back(t[(v >> 18) & 63]);
    o.push_back(t[(v >> 12) & 63]);
    o.push_back(i + 1 < n ? t[(v >> 6) & 63] : '=');
    o.push_back(i + 2 < n ? t[v & 63] : '=');
  }
  return o;
}

static std::string wsAccept(const std::string &key) {
  std::string in = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  uint8_t md[SHA_DIGEST_LENGTH];
  SHA1((const uint8_t *)in.data(), in.size(), md);
  return b64(md, SHA_DIGEST_LENGTH);
}

static void flushWs(WsConn &c) {
  c.box.pump([&](const char *p, size_t n) -> int {
    for (;;) {
      ssize_t w = ::send(c.fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
      if (w < 0) {
        if (errno == EINTR) continue;
        // A full socket or a slow phone is a write timeout, not a dead client.
        // Leave the socket up; the idle timer (60s, more than two pings) is what closes it.
        if (errno == EAGAIN || errno == EWOULDBLOCK) return -1;
        if (c.why != "send") {
          c.why = "send";
          c.whyErrno = errno;
          std::fprintf(stderr, "[ws] error code=0 reason=send errno=%d (%s) client=%s ua=%s\n", errno, std::strerror(errno),
                       c.clientIp.c_str(), c.ua.c_str());
        }
        return -1;
      }
      if (w == 0) {
        c.why = "send returned 0";
        return -1;
      }
      c.wroteAt = wallMs();
      return (int)w;
    }
  });
}

static bool sendWs(WsConn &c, uint8_t op, const uint8_t *d, size_t n) {
  std::lock_guard<std::mutex> g(c.mu);
  if (!c.open || c.fd < 0) return false;
  uint64_t before = c.box.q.droppedSmall;
  c.box.enqueue(op, std::string((const char *)d, n));
  if (c.box.q.droppedSmall > before) {
    gWsDropped += c.box.q.droppedSmall - before;
    std::fprintf(stderr, "[ws] skipped a %zu byte frame; send queue is full\n", n);
  }
  flushWs(c);
  return (bool)c.open;
}

// Over the budget: throw away frames that have not started, keep the one
// already partly written, and queue a single resync. Never clears `cur`
// after the first byte has been sent.
static void resyncBacklog(WsConn &c) {
  size_t inflight = c.box.cur.size() > c.box.off ? c.box.cur.size() - c.box.off : 0;
  size_t queued = c.box.q.bytes();
  if (inflight + queued <= 48 * 1024) return;
  if (queued == 0 || c.box.q.onlyResync()) return;
  size_t dropped = c.box.dropUnsentAndResync();
  std::fprintf(stderr, "[ws] resync client=%s dropped=%zu\n", c.clientIp.c_str(), dropped);
  flushWs(c);
}

static const char *mimeOf(const std::string &path) {
  auto dot = path.rfind('.');
  std::string e = dot == std::string::npos ? "" : lowerCopy(path.substr(dot));
  if (e == ".html") return "text/html; charset=utf-8";
  if (e == ".js") return "text/javascript; charset=utf-8";
  if (e == ".css") return "text/css; charset=utf-8";
  if (e == ".json") return "application/json";
  if (e == ".png") return "image/png";
  if (e == ".svg") return "image/svg+xml";
  if (e == ".pmtiles") return "application/octet-stream";
  if (e == ".jpg" || e == ".jpeg") return "image/jpeg";
  return "application/octet-stream";
}

static bool sendFile(int fd, const std::string &path, const std::string &range) {
  int f = ::open(path.c_str(), O_RDONLY);
  if (f < 0) return false;
  off_t sz = lseek(f, 0, SEEK_END);
  if (sz < 0) {
    ::close(f);
    return false;
  }
  off_t a = 0, b = sz - 1;
  int status = 200;
  if (startsWith(range, "bytes=") && sz > 0) {
    std::string spec = range.substr(6);
    auto dash = spec.find('-');
    if (dash != std::string::npos) {
      std::string as = spec.substr(0, dash), bs = spec.substr(dash + 1);
      if (!as.empty()) a = std::atoll(as.c_str());
      if (!bs.empty()) b = std::atoll(bs.c_str());
      else b = sz - 1;
      if (a < 0) a = 0;
      if (b >= sz) b = sz - 1;
      if (a <= b) status = 206;
      else a = 0, b = sz - 1;
    }
  }
  off_t len = sz == 0 ? 0 : b - a + 1;
  std::string hdr = "HTTP/1.1 " + std::to_string(status) + (status == 206 ? " Partial Content" : " OK") + "\r\nContent-Type: " + mimeOf(path) +
                    "\r\nAccept-Ranges: bytes\r\nContent-Length: " + std::to_string(len) + "\r\nCache-Control: no-cache\r\nConnection: close\r\n";
  if (status == 206) hdr += "Content-Range: bytes " + std::to_string(a) + "-" + std::to_string(b) + "/" + std::to_string(sz) + "\r\n";
  hdr += "\r\n";
  bool ok = writeAll(fd, hdr);
  if (ok && len > 0) {
    if (lseek(f, a, SEEK_SET) < 0) ok = false;
    char buf[16384];
    off_t left = len;
    while (ok && left > 0) {
      ssize_t n = ::read(f, buf, (size_t)std::min<off_t>(left, (off_t)sizeof buf));
      if (n <= 0) {
        ok = false;
        break;
      }
      ok = writeAll(fd, (uint8_t *)buf, (size_t)n);
      left -= n;
    }
  }
  ::close(f);
  return ok;
}

static void sendResp(int fd, const Response &r) {
  if (!r.file.empty()) {
    if (sendFile(fd, r.file, "")) return;
  }
  std::string msg = r.status == 200 ? "OK" : r.status == 401 ? "Unauthorized" : r.status == 204 ? "No Content" : r.status == 400 ? "Bad Request" : r.status == 404 ? "Not Found" : "Error";
  std::string hdr = "HTTP/1.1 " + std::to_string(r.status) + " " + msg + "\r\nContent-Type: " + r.type + "\r\nContent-Length: " + std::to_string(r.body.size()) +
                    "\r\nCache-Control: no-cache\r\nConnection: close\r\n";
  for (auto &h : r.extra) hdr += h.first + ": " + h.second + "\r\n";
  hdr += "\r\n";
  writeAll(fd, hdr);
  if (!r.body.empty()) writeAll(fd, r.body);
}

bool Server::start(const std::string &host, int port) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  if (host.empty() || host == "0.0.0.0") addr.sin_addr.s_addr = htonl(INADDR_ANY);
  else if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
    ::close(fd);
    return false;
  }
  if (bind(fd, (sockaddr *)&addr, sizeof addr) != 0) {
    ::close(fd);
    return false;
  }
  if (listen(fd, 32) != 0) {
    ::close(fd);
    return false;
  }
  sockaddr_in bound{};
  socklen_t bl = sizeof bound;
  getsockname(fd, (sockaddr *)&bound, &bl);
  listen_ = fd;
  port_ = ntohs(bound.sin_port);
  run_ = true;
  if (!shared_) shared_ = new Shared();
  std::thread(&Server::acceptLoop, this).detach();
  return true;
}

void Server::stop() {
  run_ = false;
  if (listen_ >= 0) {
    ::shutdown(listen_, SHUT_RDWR);
    ::close(listen_);
    listen_ = -1;
  }
  if (!shared_) return;
  std::lock_guard<std::mutex> g(shared_->mu);
  for (auto &c : shared_->clients) {
    c->open = false;
    ::shutdown(c->fd, SHUT_RDWR);
  }
}

void Server::onWebsocket(std::function<void(WsSend)> open, std::function<void(const std::string &)> message) {
  wsOpen_ = std::move(open);
  wsMsg_ = std::move(message);
}

Server::WsStats Server::wsStats() const {
  WsStats s;
  s.connects = gWsConnects.load();
  s.disconnects = gWsDisconnects.load();
  s.droppedFrames = gWsDropped.load();
  if (!shared_) return s;
  std::lock_guard<std::mutex> g(shared_->mu);
  s.clients = (int)shared_->clients.size();
  return s;
}

void Server::broadcast(const std::string &text) {
  if (!shared_) return;
  // One frame. A payload this large is fetched over HTTP instead; never split it.
  std::string body = text.size() > 32 * 1024 ? std::string("{\"t\":\"resync\"}") : text;
  std::vector<std::shared_ptr<WsConn>> copy;
  {
    std::lock_guard<std::mutex> g(shared_->mu);
    copy = shared_->clients;
  }
  for (auto &c : copy) {
    if (!c->open) continue;
    std::lock_guard<std::mutex> g(c->mu);
    if (c->box.pending() + body.size() > 48 * 1024) {
      resyncBacklog(*c);
      // The frame already on the wire is left alone. Queue one resync behind it.
      if (c->box.q.bytes() == 0) c->box.enqueue(0x1, "{\"t\":\"resync\"}");
      flushWs(*c);
      continue;
    }
    c->box.enqueue(0x1, body);
    flushWs(*c);
  }
}

void Server::dropClients() {
  if (!shared_) return;
  std::vector<std::shared_ptr<WsConn>> copy;
  {
    std::lock_guard<std::mutex> g(shared_->mu);
    copy = shared_->clients;
  }
  for (auto &c : copy) {
    std::lock_guard<std::mutex> g(c->mu);
    c->why = "dropped";
    c->closeCode = 1001;
    c->open = false;
    if (c->fd >= 0) ::shutdown(c->fd, SHUT_RDWR);
  }
}

void Server::acceptLoop() {
  while (run_) {
    pollfd pfd{listen_, POLLIN, 0};
    if (poll(&pfd, 1, 200) <= 0) continue;
    int fd = ::accept(listen_, nullptr, nullptr);
    if (fd < 0) continue;
    std::thread(&Server::client, this, fd).detach();
  }
}

static bool readHeaders(int fd, std::string &buf) {
  char tmp[2048];
  int64_t deadline = wallMs() + 10000;
  while (buf.find("\r\n\r\n") == std::string::npos) {
    if (wallMs() > deadline || buf.size() > 65536) return false;
    pollfd pfd{fd, POLLIN, 0};
    if (poll(&pfd, 1, 200) <= 0) continue;
    ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
    if (n <= 0) return false;
    buf.append(tmp, tmp + n);
  }
  return true;
}

void Server::client(int fd) {
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
  std::string buf;
  if (!readHeaders(fd, buf)) {
    ::close(fd);
    return;
  }
  auto end = buf.find("\r\n\r\n");
  std::string head = buf.substr(0, end);
  std::string rest = buf.substr(end + 4);
  Request req;
  {
    auto nl = head.find("\r\n");
    std::string line = head.substr(0, nl);
    auto s1 = line.find(' '), s2 = line.find(' ', s1 == std::string::npos ? 0 : s1 + 1);
    if (s1 == std::string::npos) {
      ::close(fd);
      return;
    }
    req.method = line.substr(0, s1);
    std::string target = line.substr(s1 + 1, s2 == std::string::npos ? std::string::npos : s2 - s1 - 1);
    auto q = target.find('?');
    req.path = q == std::string::npos ? target : target.substr(0, q);
    req.query = q == std::string::npos ? "" : target.substr(q + 1);
    size_t at = nl == std::string::npos ? head.size() : nl + 2;
    while (at < head.size()) {
      auto n2 = head.find("\r\n", at);
      std::string h = head.substr(at, n2 == std::string::npos ? std::string::npos : n2 - at);
      auto c = h.find(':');
      if (c != std::string::npos) {
        std::string name = lowerCopy(h.substr(0, c));
        std::string val = h.substr(c + 1);
        while (!val.empty() && val.front() == ' ') val.erase(val.begin());
        req.headers.push_back({name, val});
      }
      if (n2 == std::string::npos) break;
      at = n2 + 2;
    }
  }
  if (req.path.empty() || req.path[0] != '/' || req.path.find("..") != std::string::npos) {
    Response r;
    r.status = 400;
    r.body = "bad path";
    sendResp(fd, r);
    ::close(fd);
    return;
  }
  size_t need = 0;
  std::string cl = req.hdr("content-length");
  if (!cl.empty()) need = (size_t)std::atoll(cl.c_str());
  if (need > 1024 * 1024) {
    Response r;
    r.status = 400;
    r.body = "too big";
    sendResp(fd, r);
    ::close(fd);
    return;
  }
  req.body = rest;
  while (req.body.size() < need) {
    char tmp[2048];
    ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
    if (n <= 0) break;
    req.body.append(tmp, tmp + n);
  }
  if (req.body.size() > need) req.body.resize(need);

  bool upgrade = lowerCopy(req.hdr("upgrade")) == "websocket" && req.path == "/ws";
  if (upgrade) {
    Response deny;
    bool ok = !handler_ || handler_(req, deny);
    if (handler_ && deny.status == 401) {
      std::fprintf(stderr, "[ws] rejected host=%s origin=%s\n", req.hdr("host").c_str(), req.hdr("origin").c_str());
      sendResp(fd, deny);
      ::close(fd);
      return;
    }
    (void)ok;
    std::string key = req.hdr("sec-websocket-key");
    if (key.empty()) {
      ::close(fd);
      return;
    }
    std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + wsAccept(key) + "\r\n\r\n";
    if (!writeAll(fd, resp)) {
      std::fprintf(stderr, "[ws] handshake write failed host=%s\n", req.hdr("host").c_str());
      ::close(fd);
      return;
    }
    gWsConnects++;
    std::string peer = "unknown";
    {
      sockaddr_storage ss{};
      socklen_t sl = sizeof ss;
      if (getpeername(fd, (sockaddr *)&ss, &sl) == 0 && ss.ss_family == AF_INET) {
        char ip[64];
        auto *in = (sockaddr_in *)&ss;
        inet_ntop(AF_INET, &in->sin_addr, ip, sizeof ip);
        peer = std::string(ip) + ":" + std::to_string(ntohs(in->sin_port));
      }
    }
    std::string clientIp = peer;
    std::string xff = req.hdr("x-forwarded-for");
    if (!xff.empty()) {
      auto comma = xff.find(',');
      clientIp = xff.substr(0, comma == std::string::npos ? xff.size() : comma);
      while (!clientIp.empty() && clientIp.front() == ' ') clientIp.erase(clientIp.begin());
      while (!clientIp.empty() && clientIp.back() == ' ') clientIp.pop_back();
    }
    std::string ua = req.hdr("user-agent");
    std::string tab;
    {
      std::string q = req.query;
      auto at = q.find("tab=");
      if (at != std::string::npos) {
        tab = q.substr(at + 4);
        auto amp = tab.find('&');
        if (amp != std::string::npos) tab.resize(amp);
        if (tab.size() > 64) tab.resize(64);
      }
    }
    std::fprintf(stderr, "[ws] open peer=%s client=%s host=%s forwarded=%s origin=%s ua=%s tab=%s\n", peer.c_str(),
                 clientIp.c_str(), req.hdr("host").c_str(), req.hdr("x-forwarded-host").c_str(), req.hdr("origin").c_str(),
                 ua.c_str(), tab.c_str());
    std::string peerHost = req.hdr("host");
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    auto conn = std::make_shared<WsConn>();
    conn->fd = fd;
    conn->host = peerHost;
    conn->peer = peer;
    conn->clientIp = clientIp;
    conn->ua = ua;
    conn->tab = tab;
    conn->openedAt = wallMs();
    conn->seenAt = conn->openedAt;
    conn->wroteAt = conn->openedAt;
    {
      std::lock_guard<std::mutex> g(shared_->mu);
      if (!tab.empty()) {
        for (auto &old : shared_->clients) {
          if (old->tab == tab && old->open) {
            old->why = "replaced by a new socket from the same tab";
            old->closeCode = 1001;
            old->open = false;
            if (old->fd >= 0) ::shutdown(old->fd, SHUT_RDWR);
          }
        }
      }
      shared_->clients.push_back(conn);
    }
    if (wsOpen_) {
      std::weak_ptr<WsConn> weak = conn;
      wsOpen_([weak](const std::string &s) {
        if (auto c = weak.lock())
          if (c->open) sendWs(*c, 0x1, (const uint8_t *)s.data(), s.size());
      });
    }
    std::string acc, frag;
    uint8_t fragOp = 0;
    auto deliver = [&](uint8_t op, const std::string &pl) {
      conn->seenAt = wallMs();  // ping, pong, or any data frame
      if (op == 0xA) return;    // pong: the browser answered our ping
      if (op == 0x8) {
        unsigned code = 0;
        if (pl.size() >= 2) code = ((unsigned char)pl[0] << 8) | (unsigned char)pl[1];
        conn->closeCode = code;
        conn->why = "client close" + (pl.size() > 2 ? " " + pl.substr(2) : std::string());
        conn->open = false;
        return;
      }
      if (op == 0x9) sendWs(*conn, 0xA, (const uint8_t *)pl.data(), pl.size());
      else if (op == 0x1 && wsMsg_) wsMsg_(pl);
    };
    auto takeFrames = [&](const std::string &chunk) {
      acc += chunk;
      if (acc.size() > 2 * 1024 * 1024) {
        conn->why = "rx buffer too large";
        conn->open = false;
        return;
      }
      while (conn->open && acc.size() >= 2) {
        const uint8_t *d = (const uint8_t *)acc.data();
        bool fin = d[0] & 0x80;
        uint8_t op = d[0] & 0x0F;
        bool masked = d[1] & 0x80;
        uint64_t len = d[1] & 0x7F;
        size_t hdr = 2;
        if (len == 126) {
          if (acc.size() < 4) return;
          len = ((uint64_t)d[2] << 8) | d[3];
          hdr = 4;
        } else if (len == 127) {
          if (acc.size() < 10) return;
          len = 0;
          for (int i = 0; i < 8; i++) len = (len << 8) | d[2 + i];
          hdr = 10;
        }
        size_t mask = masked ? 4 : 0;
        if (len > 1024 * 1024) {
          conn->why = "frame too large";
          conn->open = false;
          return;
        }
        if (acc.size() < hdr + mask + len) return;
        std::string pl(acc, hdr + mask, (size_t)len);
        if (masked) {
          const uint8_t *m = d + hdr;
          for (size_t i = 0; i < pl.size(); i++) pl[i] = (char)(pl[i] ^ m[i & 3]);
        }
        acc.erase(0, hdr + mask + (size_t)len);
        if (op == 0) {
          frag += pl;
          if (fin) {
            deliver(fragOp, frag);
            frag.clear();
          }
          continue;
        }
        if (!fin) {
          frag = pl;
          fragOp = op;
          continue;
        }
        deliver(op, pl);
      }
    };
    if (!rest.empty() && rest.size() > need) {
      // leftover bytes after the HTTP body (there is no body on a GET upgrade)
    }
    // The bytes after the headers that weren't part of a body are the start of WS frames.
    // For an upgrade, Content-Length is absent and `rest` may already hold frames.
    if (need == 0 && !rest.empty()) takeFrames(rest);
    char tmp[4096];
    int64_t nextPing = wallMs() + 20000;
    while (conn->open && run_) {
      short ev = POLLIN;
      {
        std::lock_guard<std::mutex> g(conn->mu);
        if (conn->box.writing()) ev = (short)(POLLIN | POLLOUT);
      }
      pollfd pfd{fd, ev, 0};
      int pr = poll(&pfd, 1, 200);
      if (!conn->open || !run_) break;
      if (pr < 0) {
        if (errno == EINTR) continue;
        conn->why = "poll";
        conn->whyErrno = errno;
        break;
      }
      if (pfd.revents & POLLOUT) {
        std::lock_guard<std::mutex> g(conn->mu);
        flushWs(*conn);
      }
      if (pfd.revents & POLLIN) {
        ssize_t n = ::recv(fd, tmp, sizeof tmp, MSG_DONTWAIT);
        if (n < 0) {
          if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            conn->why = "recv";
            conn->whyErrno = errno;
            break;
          }
        } else if (n == 0) {
          conn->why = "peer closed tcp";
          break;
        } else {
          conn->seenAt = wallMs();  // pong, ping reply, or any other client frame
          takeFrames(std::string(tmp, tmp + n));
        }
      } else if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        conn->why = "poll hangup revents=" + std::to_string(pfd.revents);
        break;
      }
      if (conn->open && wallMs() >= nextPing) {
        static const uint8_t ping[] = {'h', 'b'};
        sendWs(*conn, 0x9, ping, sizeof ping);
        nextPing = wallMs() + 20000;
      }
      // A background tab can be throttled to about one timer a minute, and a
      // proxy may swallow ping/pong. 180s still drops a socket that is really gone.
      if (conn->open && conn->seenAt && wallMs() - conn->seenAt > 180000) {
        conn->why = "idle";
        conn->closeCode = 1001;
        break;
      }
      if (conn->open) {
        std::lock_guard<std::mutex> g(conn->mu);
        // Still writing, so a ping may be sitting behind our own bytes. That is
        // not an idle client. Any byte the client sends (pong included) already
        // reset seenAt. resyncBacklog never discards a frame that has started.
        resyncBacklog(*conn);
      }
    }
    size_t queued = 0;
    {
      std::lock_guard<std::mutex> g(conn->mu);
      queued = conn->box.pending();
    }
    long long alive = conn->openedAt ? (wallMs() - conn->openedAt) / 1000 : 0;
    std::fprintf(stderr, "[ws] close code=%u reason=%s after %llds client=%s ua=%s errno=%d queued=%zu\n", conn->closeCode,
                 conn->why.c_str(), alive, conn->clientIp.c_str(), conn->ua.c_str(), conn->whyErrno, queued);
    gWsDisconnects++;
    {
      std::lock_guard<std::mutex> g(conn->mu);
      conn->open = false;
      if (conn->fd >= 0) {
        ::shutdown(conn->fd, SHUT_RDWR);
        ::close(conn->fd);
        conn->fd = -1;
      }
    }
    {
      std::lock_guard<std::mutex> g(shared_->mu);
      auto &v = shared_->clients;
      v.erase(std::remove_if(v.begin(), v.end(), [&](auto &c) { return c.get() == conn.get(); }), v.end());
    }
    return;
  }

  Response resp;
  bool handled = handler_ && handler_(req, resp);
  if (!handled) {
    std::string rel = req.path == "/" ? "/index.html" : req.path;
    std::string path = root_ + rel;
    if (rel == "/index.html") {
      std::ifstream in(path);
      if (in) {
        std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
#ifndef MESHTOP_BUILD
#define MESHTOP_BUILD "dev"
#endif
        const std::string build = MESHTOP_BUILD;
        for (size_t at = 0; (at = body.find("__MESHTOP_BUILD__", at)) != std::string::npos;) body.replace(at, 17, build);
        Response page;
        page.status = 200;
        page.type = "text/html; charset=utf-8";
        page.body = std::move(body);
        sendResp(fd, page);
        ::close(fd);
        return;
      }
    }
    if (root_.empty() || rel.find("..") != std::string::npos) {
      resp.status = 404;
      resp.body = "not found";
      sendResp(fd, resp);
    } else if (!sendFile(fd, path, req.hdr("range"))) {
      resp.status = 404;
      resp.type = "text/plain; charset=utf-8";
      resp.body = "not found";
      sendResp(fd, resp);
    }
    ::close(fd);
    return;
  }
  if (!resp.file.empty()) {
    if (!sendFile(fd, resp.file, req.hdr("range"))) {
      resp.status = 404;
      resp.file.clear();
      resp.body = "not found";
      sendResp(fd, resp);
    }
  } else sendResp(fd, resp);
  ::close(fd);
}

}  // namespace http
