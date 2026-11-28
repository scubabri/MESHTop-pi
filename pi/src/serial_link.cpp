#include "serial_link.hpp"

#include "serial_framing.hpp"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <deque>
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
  if (evs.size() > 500) evs.pop_front();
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

std::vector<std::string> candidates(const std::string &preferred) {
  std::vector<std::string> out;
  auto add = [&](const std::string &p) {
    if (p.empty()) return;
    if (access(p.c_str(), R_OK | W_OK) != 0) return;
    for (auto &e : out)
      if (e == p) return;
    out.push_back(p);
  };
  add(preferred);
  DIR *d = opendir("/dev/serial/by-id");
  if (d) {
    while (auto *de = readdir(d)) {
      std::string name = de->d_name;
      if (name == "." || name == "..") continue;
      add("/dev/serial/by-id/" + name);
    }
    closedir(d);
  }
  for (int i = 0; i < 8; i++) add("/dev/ttyACM" + std::to_string(i));
  for (int i = 0; i < 8; i++) add("/dev/ttyUSB" + std::to_string(i));
  return out;
}

}  // namespace seriallink
