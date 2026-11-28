#pragma once
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

inline int64_t wallMs() {
  timespec ts{};
  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

inline std::string hexOf(const uint8_t *d, size_t n) {
  static const char *h = "0123456789abcdef";
  std::string s;
  s.resize(n * 2);
  for (size_t i = 0; i < n; i++) {
    s[i * 2] = h[d[i] >> 4];
    s[i * 2 + 1] = h[d[i] & 15];
  }
  return s;
}

inline std::string urlEnc(const std::string &s) {
  static const char *h = "0123456789ABCDEF";
  std::string o;
  for (unsigned char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
      o.push_back((char)c);
    else {
      o.push_back('%');
      o.push_back(h[c >> 4]);
      o.push_back(h[c & 15]);
    }
  }
  return o;
}

inline std::string urlDec(const std::string &s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size()) {
      auto hv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      int a = hv(s[i + 1]), b = hv(s[i + 2]);
      if (a >= 0 && b >= 0) {
        o.push_back((char)((a << 4) | b));
        i += 2;
        continue;
      }
    }
    if (s[i] == '+') o.push_back(' ');
    else o.push_back(s[i]);
  }
  return o;
}

inline bool startsWith(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }

inline std::string lowerCopy(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return s;
}

// ISO-8601-ish timestamps CoreScope sends, or epoch seconds / milliseconds. 0 if unknown.
inline int64_t parseTimeAny(const std::string &s, double asNum, bool isNum) {
  if (isNum) {
    if (asNum > 1e12) return (int64_t)asNum;
    if (asNum > 1e9) return (int64_t)(asNum * 1000.0);
    return 0;
  }
  if (s.size() < 10 || s[4] != '-') return 0;
  int Y = 0, M = 0, D = 0, h = 0, m = 0, sec = 0;
  if (std::sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) < 3 &&
      std::sscanf(s.c_str(), "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &m, &sec) < 3)
    return 0;
  std::tm t{};
  t.tm_year = Y - 1900;
  t.tm_mon = M - 1;
  t.tm_mday = D;
  t.tm_hour = h;
  t.tm_min = m;
  t.tm_sec = sec;
  time_t secUtc = timegm(&t);
  if (secUtc < 0) return 0;
  int off = 0;
  size_t z = s.find_first_of("Z+-", 19);
  if (z != std::string::npos && s[z] != 'Z') {
    int oh = 0, om = 0;
    char sign = s[z];
    if (std::sscanf(s.c_str() + z + 1, "%d:%d", &oh, &om) >= 1) off = (sign == '-' ? -1 : 1) * (oh * 3600 + om * 60);
  }
  return ((int64_t)secUtc - off) * 1000;
}
