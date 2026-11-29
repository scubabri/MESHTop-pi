#include "serial_link.hpp"

#include "serial_framing.hpp"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace seriallink {

static std::mutex cfgMu;
static bool enabled = false;
static std::string device;
static std::atomic<bool> run{false};
static std::thread worker;

static std::mutex fdMu;
static int fd = -1;

static std::mutex evMu;
static std::deque<Event> evs;

static void post(Event e) {
  std::lock_guard<std::mutex> g(evMu);
  // RX log frames were the oldest events and got dropped once CoreScope
  // packets kept the main thread in path resolution.
  if (evs.size() > 4000) evs.pop_front();
  evs.push_back(std::move(e));
}
bool poll(Event &e) {
  std::lock_guard<std::mutex> g(evMu);
  if (evs.empty()) return false;
  e = std::move(evs.front());
  evs.pop_front();
  return true;
}

static void status(bool up, const std::string &t) {
  Event e;
  e.type = Event::STATUS;
  e.up = up;
  e.text = t;
  post(std::move(e));
}

void write(const std::vector<uint8_t> &frame) {
  auto bytes = encodeHostFrame(frame.data(), frame.size());
  std::lock_guard<std::mutex> g(fdMu);
  if (fd < 0) return;
  size_t off = 0;
  while (off < bytes.size()) {
    ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    off += (size_t)n;
  }
}

static bool openPort(const std::string &path) {
  int f = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (f < 0) return false;
  termios t{};
  if (tcgetattr(f, &t) == 0) {
    cfmakeraw(&t);
    cfsetspeed(&t, B115200);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(f, TCSANOW, &t);
  }
  std::lock_guard<std::mutex> g(fdMu);
  if (fd >= 0) ::close(fd);
  fd = f;
  return true;
}
static void closePort() {
  std::lock_guard<std::mutex> g(fdMu);
  if (fd >= 0) ::close(fd);
  fd = -1;
}

static void loop() {
  SerialDecoder dec;
  std::string cur;
  bool announced = false;
  while (run) {
    std::string want;
    bool on;
    {
      std::lock_guard<std::mutex> g(cfgMu);
      on = enabled;
      want = device;
    }
    if (!on || want.empty()) {
      if (announced) {
        closePort();
        status(false, "Serial radio off");
        announced = false;
        dec.reset();
      }
      pollfd dummy{-1, 0, 0};
      poll(&dummy, 0, 200);
      continue;
    }
    int curFd;
    {
      std::lock_guard<std::mutex> g(fdMu);
      curFd = fd;
    }
    if (cur != want || curFd < 0) {
      closePort();
      dec.reset();
      if (!openPort(want)) {
        if (cur != want || !announced) status(false, "Waiting for " + want + " ...");
        announced = true;
        cur = want;
        pollfd dummy{-1, 0, 0};
        poll(&dummy, 0, 1000);
        continue;
      }
      cur = want;
      announced = true;
      status(true, "Serial open " + want);
    }
    int f;
    {
      std::lock_guard<std::mutex> g(fdMu);
      f = fd;
    }
    pollfd pfd{f, POLLIN, 0};
    int pr = poll(&pfd, 1, 200);
    if (pr < 0) continue;
    if (pr == 0) continue;
    uint8_t buf[512];
    ssize_t n = ::read(f, buf, sizeof buf);
    if (n < 0) {
      if (errno == EAGAIN || errno == EINTR) continue;
      closePort();
      status(false, "Serial read failed on " + want);
      continue;
    }
    if (n == 0) {
      closePort();
      status(false, "Serial closed " + want);
      continue;
    }
    std::vector<std::vector<uint8_t>> frames;
    dec.feed(buf, (size_t)n, frames);
    for (auto &fr : frames) {
      Event e;
      e.type = Event::FRAME;
      e.up = true;
      e.data = std::move(fr);
      post(std::move(e));
    }
  }
  closePort();
}

void configure(bool on, const std::string &dev) {
  {
    std::lock_guard<std::mutex> g(cfgMu);
    enabled = on;
    device = dev;
  }
  if (!run) {
    run = true;
    worker = std::thread(loop);
    worker.detach();
  }
}

static std::string lowerCopy(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return s;
}

int portRank(const std::string &path) {
  std::string s = lowerCopy(path);
  auto has = [&](const char *n) { return s.find(n) != std::string::npos; };
  if (s == "/dev/meshtop") return 0;
  bool byid = has("/dev/serial/by-id/");
  // Heltec V3 is usually a CP210x (10c4:ea60). Some boards are CH340 (1a86:7523) or
  // the ESP32-S3 USB-JTAG port (303a:1001), which shows up as Espressif in by-id.
  bool chip = has("cp210") || has("silicon_labs") || has("silicon labs") || has("10c4") || has("ch340") ||
              has("ch341") || has("qinheng") || has("1a86") || has("espressif") || has("303a") ||
              has("usb_jtag") || has("jtag") || has("esp32") || has("heltec");
  if (chip && byid) return 1;
  if (byid) return 2;
  if (chip) return 3;
  if (has("ttyacm") || has("ttyusb")) return 4;
  return 5;
}

static void scanPorts(const std::function<void(const std::string &)> &add) {
  if (access("/dev/meshtop", F_OK) == 0) add("/dev/meshtop");
  DIR *d = opendir("/dev/serial/by-id");
  if (d) {
    while (auto *de = readdir(d)) {
      std::string name = de->d_name;
      if (name == "." || name == "..") continue;
      add("/dev/serial/by-id/" + name);
    }
    closedir(d);
  }
  for (int i = 0; i < 8; i++) {
    std::string acm = "/dev/ttyACM" + std::to_string(i);
    std::string usb = "/dev/ttyUSB" + std::to_string(i);
    if (access(acm.c_str(), F_OK) == 0) add(acm);
    if (access(usb.c_str(), F_OK) == 0) add(usb);
  }
}

static std::vector<std::string> sortedUnique(std::vector<std::string> raw) {
  std::sort(raw.begin(), raw.end(), [](const std::string &a, const std::string &b) {
    int ra = portRank(a), rb = portRank(b);
    if (ra != rb) return ra < rb;
    return a < b;
  });
  raw.erase(std::unique(raw.begin(), raw.end()), raw.end());
  return raw;
}

std::vector<std::string> listPorts() {
  std::vector<std::string> raw;
  scanPorts([&](const std::string &p) { raw.push_back(p); });
  return sortedUnique(std::move(raw));
}

std::vector<std::string> candidates(const std::string &preferred) {
  std::vector<std::string> raw;
  scanPorts([&](const std::string &p) {
    if (access(p.c_str(), R_OK | W_OK) == 0) raw.push_back(p);
  });
  raw = sortedUnique(std::move(raw));
  std::vector<std::string> out;
  if (!preferred.empty() && access(preferred.c_str(), R_OK | W_OK) == 0) out.push_back(preferred);
  for (auto &p : raw)
    if (out.empty() || p != out[0]) out.push_back(p);
  return out;
}

}  // namespace seriallink
