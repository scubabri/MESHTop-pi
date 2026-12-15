// Small HTTP + WebSocket server for the browser UI. LAN-facing; no TLS (use Tailscale or a password).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace http {

struct Request {
  std::string method, path, query, body;
  std::vector<std::pair<std::string, std::string>> headers;  // names are lower-case
  std::string hdr(const std::string &name) const;
};

struct Response {
  int status = 200;
  std::string type = "text/plain; charset=utf-8";
  std::string body;
  std::vector<std::pair<std::string, std::string>> extra;
  std::string file;  // if set, send this file (Range supported) instead of body
};

// Return true if the request was handled. False serves a file from the web root.
using Handler = std::function<bool(const Request &, Response &)>;
using WsSend = std::function<void(const std::string &)>;

class Server {
 public:
  bool start(const std::string &host, int port);
  int port() const { return port_; }
  void stop();
  void setWebRoot(std::string root) { root_ = std::move(root); }
  void setHandler(Handler h) { handler_ = std::move(h); }
  void onWebsocket(std::function<void(WsSend)> open, std::function<void(const std::string &)> message);
  void broadcast(const std::string &text);
  void dropClients();  // close every socket; each client thread logs the close
  struct WsStats {
    int clients = 0;
    uint64_t connects = 0, disconnects = 0, droppedFrames = 0;
  };
  WsStats wsStats() const;

 private:
  int listen_ = -1;
  int port_ = 0;
  bool run_ = false;
  std::string root_;
  Handler handler_;
  std::function<void(WsSend)> wsOpen_;
  std::function<void(const std::string &)> wsMsg_;
  struct Shared;
  Shared *shared_ = nullptr;
  void acceptLoop();
  void client(int fd);
};

}  // namespace http
