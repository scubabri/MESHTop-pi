#include "app.hpp"
#include "corescope.hpp"
#include "fake_radio.hpp"
#include "json.hpp"
#include "privacy_gate.hpp"
#include "serial_framing.hpp"
#include "serial_link.hpp"

#include "core/companion.h"

#include <pty.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " " << #cond << "\n"; fails++; } } while (0)

static void testJson() {
  Json j;
  std::string err;
  CHECK(Json::parse("{\"a\":1,\"b\":\"x\\n\",\"c\":[true,null],\"d\":-2.5}", j, &err));
  CHECK(j.intv("a", 0) == 1);
  CHECK(j.strv("b") == "x\n");
  CHECK(j.find("c") && j.find("c")->a.size() == 2);
  CHECK(j.find("c")->a[0].b);
  CHECK(j.numv("d", 0) == -2.5);
  Json back;
  CHECK(Json::parse(j.dump(), back));
  CHECK(back.strv("b") == "x\n");
}

static void testFraming() {
  std::vector<uint8_t> payload = {0x16, 0x03};
  auto frame = encodeHostFrame(payload.data(), payload.size());
  CHECK(frame.size() == 5);
  CHECK(frame[0] == '<');
  CHECK(frame[1] == 2 && frame[2] == 0);
  std::vector<uint8_t> fromRadio = {'>', 2, 0, 0x0d, 0x09};
  fromRadio.insert(fromRadio.begin(), {'d', 'e', 'b', 'u', 'g', '\n'});
  SerialDecoder dec;
  std::vector<std::vector<uint8_t>> out;
  dec.feed(fromRadio.data(), fromRadio.size(), out);
  CHECK(out.size() == 1);
  CHECK(out[0].size() == 2 && out[0][0] == 0x0d);
  // a bogus length must not stall the next real frame
  std::vector<uint8_t> junk = {'>', 0xff, 0x7f};
  junk.push_back('>');
  junk.push_back(1);
  junk.push_back(0);
  junk.push_back(0x00);
  dec.reset();
  out.clear();
  dec.feed(junk.data(), junk.size(), out);
  CHECK(out.size() == 1 && out[0].size() == 1 && out[0][0] == 0x00);
}

static void testFakeRadio() {
  st::Companion radio;
  FakeRadio fake;
  radio.nowMs = [] { return (int64_t)1700000000000LL; };
  radio.clockValid = [] { return true; };
  radio.write = [&](const std::vector<uint8_t> &f) { fake.write(f); };
  auto drain = [&] {
    std::vector<uint8_t> fr;
    for (int pass = 0; pass < 6; pass++) {
      int g = 0;
      while (fake.take(fr) && g++ < 400) radio.frame(fr.data(), fr.size());
    }
  };
  fake.arm([] { return (int64_t)1700000000000LL; });
  radio.connected();
  drain();
  CHECK(radio.state == st::R_READY);
  CHECK(radio.contacts.size() == 6);
  CHECK(radio.selfName == "Heltec-V4");
  CHECK(radio.channels.size() >= 3);
  CHECK(radio.sendText("c:0", "ping from the desk"));
  drain();
  st::Conv *c = radio.conv("c:0");
  CHECK(c && !c->msgs.empty());
}

static void testPrivacyGate() {
  CHECK(coreScopeBlocked(false, false));
  CHECK(coreScopeBlocked(true, true));
  CHECK(!coreScopeBlocked(true, false));
  corescope::Config c;
  c.use = false;
  c.demo = false;
  c.server = "https://corescope.example.invalid";
  c.area = "41.88, -87.63";
  corescope::configure(c);
  corescope::start();
  corescope::requestChannels();
  corescope::requestHistory("Public", "Public");
  corescope::requestSearch("ridge");
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  auto n = corescope::counters();
  CHECK(n.connects == 0);
  CHECK(n.refused >= 1);
  corescope::stop();
}

static std::string httpGet(const std::string &host, int port, const std::string &path, const std::string &extra = "") {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
  if (connect(fd, (sockaddr *)&addr, sizeof addr) != 0) {
    ::close(fd);
    return "";
  }
  std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n" + extra + "\r\n";
  send(fd, req.data(), req.size(), MSG_NOSIGNAL);
  std::string raw;
  char buf[4096];
  for (;;) {
    ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n <= 0) break;
    raw.append(buf, buf + n);
  }
  ::close(fd);
  auto p = raw.find("\r\n\r\n");
  return p == std::string::npos ? raw : raw.substr(p + 4);
}

static void testSerialPty() {
  int master = -1, slave = -1;
  CHECK(openpty(&master, &slave, nullptr, nullptr, nullptr) == 0);
  char name[128] = {};
  CHECK(ttyname_r(slave, name, sizeof name) == 0);
  seriallink::configure(true, name);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::vector<uint8_t> radio = {'>', 2, 0, 0x0d, 0x09};
  CHECK(::write(master, radio.data(), radio.size()) == (ssize_t)radio.size());
  bool got = false;
  for (int i = 0; i < 20 && !got; i++) {
    seriallink::Event e;
    while (seriallink::poll(e))
      if (e.type == seriallink::Event::FRAME && e.data.size() == 2 && e.data[0] == 0x0d) got = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(got);
  seriallink::write({0x16, 0x03});
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  uint8_t buf[32];
  ssize_t n = ::read(master, buf, sizeof buf);
  CHECK(n >= 5);
  CHECK(buf[0] == '<' && buf[1] == 2 && buf[3] == 0x16);
  seriallink::configure(false, "");
  ::close(master);
  ::close(slave);
}

static void testDemoHttp() {
  app::Options opt;
  opt.dataDir = "/tmp/meshtop-pi-test-" + std::to_string(getpid());
  opt.listen = "127.0.0.1";
  opt.port = 0;
  opt.demo = true;
  // make -C pi runs with cwd = pi/. A GitHub checkout is not /workspace.
  if (access("web/index.html", R_OK) == 0) opt.webRoot = "web";
  else if (access("pi/web/index.html", R_OK) == 0) opt.webRoot = "pi/web";
  std::thread t([&] { app::run(opt); });
  for (int i = 0; i < 50 && app::boundPort() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
  int port = app::boundPort();
  CHECK(port > 0);
  std::string body;
  for (int i = 0; i < 30; i++) {
    body = httpGet("127.0.0.1", port, "/api/state");
    if (body.find("\"conn\":\"demo\"") != std::string::npos && body.find("Heltec-V4") != std::string::npos && body.find("Ridge-RPT") != std::string::npos)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  CHECK(body.find("\"conn\":\"demo\"") != std::string::npos);
  CHECK(body.find("Heltec-V4") != std::string::npos);
  CHECK(body.find("Ridge-RPT") != std::string::npos);
  CHECK(body.find("Public") != std::string::npos);
  CHECK(body.find("\"source\":\"both\"") != std::string::npos);
  std::string page = httpGet("127.0.0.1", port, "/");
  if (page.find("MESHtop") == std::string::npos) std::cerr << "index page was: " << page.substr(0, 180) << "\n";
  CHECK(page.find("MESHtop") != std::string::npos);
  CHECK(page.find("My Nodes") != std::string::npos);
  // switch to radio only and confirm the published source
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  CHECK(connect(fd, (sockaddr *)&addr, sizeof addr) == 0);
  std::string cmd = "{\"op\":\"source\",\"mode\":\"radio\"}";
  std::string req = "POST /api/cmd HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nX-MESHtop: 1\r\nConnection: close\r\nContent-Length: " +
                    std::to_string(cmd.size()) + "\r\n\r\n" + cmd;
  send(fd, req.data(), req.size(), MSG_NOSIGNAL);
  char buf[1024];
  recv(fd, buf, sizeof buf, 0);
  ::close(fd);
  std::string after;
  for (int i = 0; i < 20; i++) {
    after = httpGet("127.0.0.1", port, "/api/state");
    if (after.find("\"source\":\"radio\"") != std::string::npos) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  CHECK(after.find("\"source\":\"radio\"") != std::string::npos);
  Json st;
  CHECK(Json::parse(after, st));
  bool sawPublic = false, sawDesk = false, sawMsg = false;
  if (const Json *chs = st.find("channels"))
    for (auto &c : chs->a) {
      if (c.strv("name") == "Public" && c.intv("idx", -1) == 0) sawPublic = true;
      if (c.strv("name") == "Desk Crew") sawDesk = true;
    }
  if (const Json *hist = st.find("histories"))
    if (const Json *pub = hist->find("public"))
      for (auto &m : pub->a)
        if (m.strv("text").find("Good signal") != std::string::npos) sawMsg = true;
  CHECK(sawPublic);
  CHECK(sawDesk);
  CHECK(sawMsg);
  auto n = corescope::counters();
  CHECK(n.connects == 0);
  app::requestStop();
  t.join();
}

int main() {
  testJson();
  testFraming();
  testFakeRadio();
  testPrivacyGate();
  testSerialPty();
  testDemoHttp();
  if (fails) {
    std::cerr << fails << " checks failed\n";
    return 1;
  }
  std::cout << "meshtop-pi tests OK\n";
  return 0;
}
