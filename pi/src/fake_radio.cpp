#include "fake_radio.hpp"

#include <cstring>
#include <string>

#include "core/companion.h"
#include "core/sha256.h"

static void p32(std::vector<uint8_t> &v, uint32_t x) {
  for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
}
static void pstr(std::vector<uint8_t> &v, const std::string &s, size_t n) {
  for (size_t i = 0; i < n; i++) v.push_back(i < s.size() ? (uint8_t)s[i] : 0);
}

void FakeRadio::arm(std::function<int64_t()> now) {
  now_ = std::move(now);
  armed_ = true;
  lastMsg_ = now_();
  slots_[0].name = "Public";
  std::memcpy(slots_[0].sec, st::PUBLIC_CHANNEL_KEY, 16);
  slots_[1].name = "#chicago";
  st::hashtagKey("#chicago", slots_[1].sec);
  slots_[2].name = "Desk Crew";
  for (int i = 0; i < 16; i++) slots_[2].sec[i] = (uint8_t)(0x40 + i * 7);
  for (int i = 3; i < 8; i++) slots_[i].name.clear();
  auto qch = [&](int idx, const std::string &text, uint32_t ago) {
    std::vector<uint8_t> f = {17, (uint8_t)(int8_t)22, 0, 0, (uint8_t)idx, 2, 0};
    p32(f, (uint32_t)(now_() / 1000 - ago));
    for (char ch : text) f.push_back((uint8_t)ch);
    pendingMsgs_.push_back(std::move(f));
  };
  qch(0, "Ridge: Good signal here", 400);
  qch(0, "Harbor: Net tonight at 8", 120);
  std::vector<uint8_t> dm = {16, (uint8_t)(int8_t)18, 0, 0};
  for (int i = 0; i < 6; i++) dm.push_back((uint8_t)(0x22 + i));
  dm.push_back(2);
  dm.push_back(0);
  p32(dm, (uint32_t)(now_() / 1000 - 80));
  for (char ch : std::string("On my way to the water tower")) dm.push_back((uint8_t)ch);
  pendingMsgs_.push_back(std::move(dm));
}

static std::vector<uint8_t> contactFrame(uint8_t code, uint8_t keyByte, const std::string &name, uint8_t type, int8_t path, double lat, double lon,
                                         int64_t nowMs) {
  std::vector<uint8_t> f = {code};
  for (int i = 0; i < 32; i++) f.push_back((uint8_t)(keyByte + i));
  f.push_back(type);
  f.push_back(0);
  f.push_back((uint8_t)path);
  static const uint8_t hops[] = {0xA1, 0xB2, 0xC3, 0xD4};
  for (int i = 0; i < 64; i++) f.push_back(path > 0 && i < (path & 63) && i < 4 ? hops[i] : 0);
  pstr(f, name, 32);
  p32(f, (uint32_t)(nowMs / 1000 - 600));
  p32(f, (uint32_t)(int32_t)(lat * 1e6));
  p32(f, (uint32_t)(int32_t)(lon * 1e6));
  p32(f, 0);
  return f;
}

void FakeRadio::write(const std::vector<uint8_t> &c) {
  if (c.empty()) return;
  uint8_t cmd = c[0];
  std::vector<uint8_t> r;
  switch (cmd) {
    case 22:
      r = {13, (uint8_t)fwCode, 175, 8};
      p32(r, 123456);
      pstr(r, "16 Nov 2026", 12);
      pstr(r, "Heltec V4", 40);
      pstr(r, fwVersion, 20);
      r.push_back(0);  // repeater flag, v9+
      if (fwCode >= 10) r.push_back((uint8_t)pathHashMode);  // path_hash_mode, v10+
      break;
    case 59:  // CMD_GET_AUTOADD_CONFIG
      if (fwCode < 10) r = {1, 6};
      else r = {25, (uint8_t)autoaddConfig, (uint8_t)autoaddMaxHops};
      break;
    case 58:  // CMD_SET_AUTOADD_CONFIG [58, bitmask, optional max hops]
      if (fwCode < 10 || c.size() < 2) r = {1, 6};
      else {
        autoaddConfig = c[1];
        if (c.size() >= 3) autoaddMaxHops = c[2] > 64 ? 64 : c[2];
        r = {0};
      }
      break;
    case 61:  // CMD_SET_PATH_HASH_MODE [61, 0, mode]
      if (fwCode < 10 || c.size() < 3 || c[1] != 0 || c[2] >= 3 || rejectPathHash) r = {1, 6};
      else {
        pathHashMode = c[2];
        r = {0};
      }
      break;
    case 1: {
      r = {5, 1, 17, 22};
      for (int i = 0; i < 32; i++) r.push_back((uint8_t)(0xD0 + i));
      p32(r, (uint32_t)(int32_t)(41.88 * 1e6));
      p32(r, (uint32_t)(int32_t)(-87.63 * 1e6));
      r.push_back(0);
      r.push_back(1);
      r.push_back(0);
      r.push_back(0);
      p32(r, 910525);
      p32(r, 62500);
      r.push_back(7);
      r.push_back(5);
      for (char ch : std::string("Heltec-V4")) r.push_back((uint8_t)ch);
      break;
    }
    case 4: {
      std::vector<uint8_t> st = {2};
      p32(st, 6);
      out_.push_back(st);
      auto fav = contactFrame(3, 0x22, "KD9XYZ Mobile", 1, 2, 41.8, -87.6, now());
      fav[34] = 1;
      out_.push_back(fav);
      out_.push_back(contactFrame(3, 0x11, "Ridge-RPT", 2, 0, 41.9, -87.7, now()));
      out_.push_back(contactFrame(3, 0x33, "N0CALL Base", 1, -1, 41.95, -87.8, now()));
      out_.push_back(contactFrame(3, 0x44, "Tower-RPT", 2, 1, 41.75, -88.15, now()));
      out_.push_back(contactFrame(3, 0x55, "Chicagoland Room", 3, 2, 41.88, -87.63, now()));
      out_.push_back(contactFrame(3, 0x66, "Sarah HT", 1, 3, 0, 0, now()));
      // 3 hops with 2-byte hashes: length byte 0x43, not the raw value 67.
      auto wide = contactFrame(3, 0x88, "Wide-Path Mobile", 1, 3, 41.7, -87.5, now());
      wide[35] = 0x43;
      const uint8_t widePath[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
      for (int i = 0; i < 6; i++) wide[36 + i] = widePath[i];
      out_.push_back(wide);
      // Heard advert that is not in the table. PUSH_CODE_NEW_ADVERT (0x8A).
      out_.push_back(contactFrame(0x8A, 0x77, "Lakeshore Sensor", 4, 1, 41.86, -87.61, now()));
      r = {4};
      p32(r, 0);
      break;
    }
    case 31:
      if (c.size() > 1 && c[1] < 8 && !slots_[c[1]].name.empty()) {
        r = {18, c[1]};
        pstr(r, slots_[c[1]].name, 32);
        for (int i = 0; i < 16; i++) r.push_back(slots_[c[1]].sec[i]);
      } else r = {1, 2};
      break;
    case 32:
      if (c.size() >= 50 && c[1] < 8) {
        slots_[c[1]].name = std::string((const char *)&c[2], strnlen((const char *)&c[2], 32));
        std::memcpy(slots_[c[1]].sec, &c[34], 16);
        r = {0};
      } else r = {1, 6};
      break;
    case 20:
      r = {12};
      r.push_back(4012 & 255);
      r.push_back(4012 >> 8);
      p32(r, 120);
      p32(r, 2048);
      break;
    case 10:
      if (pendingMsgs_.empty()) r = {10};
      else {
        r = pendingMsgs_.front();
        pendingMsgs_.pop_front();
      }
      break;
    case 3:
      lastChIdx = c.size() > 2 ? c[2] : -1;
      lastChLen = c.size() > 7 ? (int)c.size() - 7 : 0;
      r = {0};
      break;
    case 2:
      if (c.size() > 1 && c[1] == 1) {
        r = {6, 0};
        p32(r, 0x5151);
        p32(r, 3000);
        out_.push_back(r);
        std::string cmdTxt = c.size() > 13 ? std::string((const char *)&c[13], c.size() - 13) : "";
        std::string ans = cmdTxt == "ver" ? "v1.18.0 (Build: 14-Nov-2026)" : cmdTxt == "clock" ? "06:12 - 19/11/2026 UTC" : "OK";
        std::vector<uint8_t> m = {16, 24, 0, 0};
        for (int i = 0; i < 6 && 7 + i < (int)c.size(); i++) m.push_back(c[7 + i]);
        while (m.size() < 10) m.push_back(0);
        m.push_back(1);
        m.push_back(1);
        p32(m, (uint32_t)(now() / 1000));
        for (char ch : ans) m.push_back((uint8_t)ch);
        pendingMsgs_.push_back(m);
        r = {0x83};
        break;
      }
      {
        int attempt = c.size() > 2 ? (int)c[2] : 0;
        bool give = dmScript == 0 || (dmScript == 2 && attempt + 1 >= dmAckFrom);
        int est = dmScript == 0 ? 4000 : dmEstMs;
        if (est < 200) est = 200;
        uint32_t tag = 0xA1000000u + (uint32_t)(++attempt) + (uint32_t)(now() & 0xFFFF);
        static uint32_t seq = 1;
        tag ^= seq++ << 8;
        r = {6, 0};
        p32(r, tag);
        p32(r, (uint32_t)est);
        if (give) {
          out_.push_back(r);
          r = {0x82};
          p32(r, tag);
          p32(r, 1800);
        }
      }
      break;
    case 50: {
      r = {6, 0};
      p32(r, 0x6060);
      p32(r, 4000);
      out_.push_back(r);
      r = {0x8C, 0};
      p32(r, 0x6060);
      r.push_back(5);
      r.push_back(0);
      r.push_back(3);
      r.push_back(0);
      struct N {
        uint8_t k;
        uint32_t ago;
        int8_t snr4;
      } ns[] = {{0x44, 40, 38}, {0x90, 300, 10}, {0xEE, 5400, -22}};
      for (auto &n : ns) {
        for (int i = 0; i < 6; i++) r.push_back((uint8_t)(n.k + i));
        p32(r, n.ago);
        r.push_back((uint8_t)n.snr4);
      }
      break;
    }
    case 52: {
      r = {6, 1};
      p32(r, 0x5252);
      p32(r, (uint32_t)(pathScript ? pathEstMs : 6000));
      if (pathScript) break;
      out_.push_back(r);
      r = {0x8D, 0};
      for (int i = 0; i < 6 && 2 + i < (int)c.size(); i++) r.push_back(c[2 + i]);
      while (r.size() < 8) r.push_back(0);
      r.push_back(2);
      r.push_back(0x11);
      r.push_back(0x44);
      r.push_back(2);
      r.push_back(0x44);
      r.push_back(0x11);
      break;
    }
    case 26:
    case 27: {
      std::vector<uint8_t> sent = {6, 0};
      p32(sent, 77);
      p32(sent, 3000);
      out_.push_back(sent);
      if (cmd == 26) {
        r = {0x85, 0};
        for (int i = 0; i < 6 && 1 + i < (int)c.size(); i++) r.push_back(c[1 + i]);
        while (r.size() < 8) r.push_back(0);
        p32(r, 0);
        r.push_back(0);
        r.push_back(1);
      } else {
        r = {0x87, 0};
        for (int i = 0; i < 6 && 1 + i < (int)c.size(); i++) r.push_back(c[1 + i]);
        while (r.size() < 8) r.push_back(0);
        auto p16 = [&](uint16_t v) {
          r.push_back(v & 255);
          r.push_back(v >> 8);
        };
        p16(4105);
        p16(0);
        p16((uint16_t)(int16_t)-112);
        p16((uint16_t)(int16_t)-78);
        p32(r, 18234);
        p32(r, 9120);
        p32(r, 3800);
        p32(r, 3 * 86400 + 5 * 3600 + 12 * 60);
        p32(r, 4000);
        p32(r, 5120);
        p32(r, 9000);
        p32(r, 9234);
        p16(2);
        p16((uint16_t)(int16_t)(6.5 * 4));
        p16(10);
        p16(40);
      }
      break;
    }
    case 36: {
      if (c.size() < 10) {
        r = {1, 6};
        break;
      }
      uint32_t tag = c[1] | c[2] << 8 | c[3] << 16 | (uint32_t)c[4] << 24;
      std::vector<uint8_t> sent = {6, 0};
      p32(sent, tag);
      p32(sent, 2500);
      out_.push_back(sent);
      uint8_t flags = c[9], sz = flags & 3;
      size_t plen = c.size() - 10, hops = sz ? plen >> sz : plen;
      static const int8_t snr[] = {38, 22, -14, 6, 30, 12};
      auto heard = [&](size_t done) {
        std::vector<uint8_t> f = {0x88, (uint8_t)(int8_t)26, (uint8_t)(int8_t)-70, (uint8_t)((0x09 << 2) | 0x02), (uint8_t)done};
        for (size_t i = 0; i < done; i++) f.push_back((uint8_t)snr[i % 6]);
        p32(f, tag);
        p32(f, 0);
        f.push_back(flags);
        for (size_t i = 0; i < plen; i++) f.push_back(c[10 + i]);
        return f;
      };
      if (hops > 1) out_.push_back(heard(1));
      out_.push_back(heard(hops));
      r = {0x89, 0, (uint8_t)plen, flags};
      p32(r, tag);
      p32(r, 0);
      for (size_t i = 0; i < plen; i++) r.push_back(c[10 + i]);
      for (size_t i = 0; i < hops; i++) r.push_back((uint8_t)snr[i % 6]);
      r.push_back((uint8_t)(int8_t)26);
      break;
    }
    case 56: {
      auto p16 = [&](uint16_t v) {
        r.push_back(v & 255);
        r.push_back(v >> 8);
      };
      uint8_t kind = c.size() > 1 ? c[1] : 0;
      if (kind == 0) {
        r = {24, 0};
        p16(4012);
        p32(r, 3 * 86400 + 4 * 3600 + 17 * 60);
        p16(0);
        r.push_back(0);
      } else if (kind == 1) {
        r = {24, 1};
        p16((uint16_t)(int16_t)-112);
        r.push_back((uint8_t)(int8_t)-78);
        r.push_back((uint8_t)(int8_t)26);
        p32(r, 1234);
        p32(r, 21000);
      } else {
        r = {24, 2};
        for (uint32_t v : {18234u, 9120u, 4000u, 5120u, 9000u, 9234u, 40u}) p32(r, v);
      }
      break;
    }
    case 55: {
      r = {0};
      out_.push_back(r);
      struct A {
        uint8_t key;
        int8_t they, we, rssi;
      } ans[] = {{0x11, 34, 26, -71}, {0x44, -10, -6, -104}};
      for (auto &a : ans) {
        std::vector<uint8_t> f = {0x8E, (uint8_t)a.we, (uint8_t)a.rssi, 0, (uint8_t)(0x90 | 2), (uint8_t)a.they};
        if (c.size() > 6) {
          f.push_back(c[3]);
          f.push_back(c[4]);
          f.push_back(c[5]);
          f.push_back(c[6]);
        } else {
          f.push_back(0);
          f.push_back(0);
          f.push_back(0);
          f.push_back(0);
        }
        for (int i = 0; i < 8; i++) f.push_back((uint8_t)(a.key + i));
        out_.push_back(f);
      }
      return;
    }
    case 54: {  // CMD_SET_FLOOD_SCOPE_KEY. Code 8+. [54,1] is code 12+.
      if (fwCode < 8 || c.size() < 2 || (c[1] != 0 && c[1] != 1)) r = {1, 1};
      else if (c[1] == 1 && fwCode < 12) r = {1, 6};
      else if (c[1] == 0 && c.size() != 2 && c.size() < 18) r = {1, 1};
      else {
        lastScope = c;
        r = {0};
      }
      break;
    }
    case 63: {  // CMD_SET_DEFAULT_FLOOD_SCOPE. Code 11+.
      if (fwCode < 11) r = {1, 6};
      else if (c.size() >= 1 + 31 + 16) {
        defaultScopeName.clear();
        for (int i = 0; i < 31 && c[1 + i]; i++) defaultScopeName.push_back((char)c[1 + i]);
        memcpy(defaultScopeKey, c.data() + 1 + 31, 16);
        defaultScopeSet = !defaultScopeName.empty();
        r = {0};
      } else {
        defaultScopeName.clear();
        memset(defaultScopeKey, 0, 16);
        defaultScopeSet = false;
        r = {0};
      }
      break;
    }
    case 64: {  // CMD_GET_DEFAULT_FLOOD_SCOPE
      if (fwCode < 11) r = {1, 6};
      else {
        r = {28};
        if (defaultScopeSet) {
          for (int i = 0; i < 31; i++) r.push_back(i < (int)defaultScopeName.size() ? (uint8_t)defaultScopeName[i] : 0);
          r.insert(r.end(), defaultScopeKey, defaultScopeKey + 16);
        }
      }
      break;
    }
    case 6:
    case 7:
    case 8:
    case 9:
    case 11:
    case 12:
    case 13:
    case 14:
    case 15:
    case 16:
    case 19:
    case 37:
    case 38: r = {0}; break;
    default: r = {1, 1};
  }
  out_.push_back(std::move(r));
}

bool FakeRadio::take(std::vector<uint8_t> &frame) {
  if (out_.empty()) return false;
  frame = std::move(out_.front());
  out_.pop_front();
  return true;
}

static void pushRx(std::deque<std::vector<uint8_t>> &out, int snr4, int rssi, const std::vector<uint8_t> &pkt) {
  std::vector<uint8_t> f = {0x88, (uint8_t)(int8_t)snr4, (uint8_t)(int8_t)rssi};
  f.insert(f.end(), pkt.begin(), pkt.end());
  out.push_back(std::move(f));
}

void FakeRadio::seedSignal() {
  // One flood payload, heard twice: strongly via the last hop 7d88, and faintly
  // direct from 3d92. The strong frame is queued twice; the second is the same
  // reception and must not become a second row.
  const std::vector<uint8_t> viaRepeater = {0x15, 0x43, 0x25, 0x00, 0x3d, 0x92, 0x7d, 0x88, 0xca, 0x11, 0x00, 0x01};
  const std::vector<uint8_t> viaTooele = {0x15, 0x42, 0x25, 0x00, 0x3d, 0x92, 0xca, 0x11, 0x00, 0x01};
  pushRx(out_, 47, -49, viaRepeater);
  pushRx(out_, -25, -86, viaTooele);
  pushRx(out_, 47, -49, viaRepeater);
  const int rssi[] = {-100, -104, -108, -111, -112, -116, -120, -125, -102, -107, -109, -118};
  const int snr4[] = {32, 24, 16, 8, 4, 0, -4, -12, 28, 12, 6, -8};
  for (int i = 0; i < 12; i++) {
    // Flood, payload type REQ, no hops: a packet this radio heard, with its own RSSI.
    pushRx(out_, snr4[i], rssi[i], {0x01, 0x00, (uint8_t)(i + 1)});
  }
}

void FakeRadio::tick() {
  if (!armed_) return;
  int64_t t = now();
  if (t - lastMsg_ < 14000) return;
  lastMsg_ = t;
  static const char *lines[] = {"Anyone on?", "Copy that", "73", "Hearing you 2 hops out"};
  static int n = 0;
  std::string text = std::string(n % 2 ? "Harbor: " : "Ridge: ") + lines[n % 4];
  n++;
  std::vector<uint8_t> f = {17, (uint8_t)(int8_t)16, 0, 0, 0, 2, 0};
  p32(f, (uint32_t)(t / 1000));
  for (char ch : text) f.push_back((uint8_t)ch);
  pendingMsgs_.push_back(std::move(f));
  out_.push_back({0x83});
}
