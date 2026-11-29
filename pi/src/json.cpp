#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

Json Json::nul() { return {}; }
Json Json::boolean(bool v) {
  Json j;
  j.type = BOOL;
  j.b = v;
  return j;
}
Json Json::num(double v) {
  Json j;
  j.type = NUM;
  j.n = v;
  return j;
}
Json Json::integer(long long v) {
  Json j;
  j.type = NUM;
  j.n = (double)v;
  j.isInt = true;
  j.i = v;
  return j;
}
Json Json::str(std::string v) {
  Json j;
  j.type = STR;
  j.s = std::move(v);
  return j;
}
Json Json::arr() {
  Json j;
  j.type = ARR;
  return j;
}
Json Json::obj() {
  Json j;
  j.type = OBJ;
  return j;
}

const Json *Json::find(const std::string &k) const {
  if (type != OBJ) return nullptr;
  auto it = o.find(k);
  return it == o.end() ? nullptr : &it->second;
}
Json &Json::operator[](const std::string &k) {
  if (type != OBJ) {
    type = OBJ;
    o.clear();
    a.clear();
  }
  return o[k];
}
void Json::push(Json v) {
  if (type != ARR) {
    type = ARR;
    o.clear();
  }
  a.push_back(std::move(v));
}

std::string Json::strv(const char *k, const std::string &def) const {
  const Json *p = find(k);
  if (!p || p->isNull()) return def;
  if (p->isStr()) return p->s;
  if (p->isNum()) return p->isInt ? std::to_string(p->i) : std::to_string(p->n);
  if (p->isBool()) return p->b ? "true" : "false";
  return def;
}
double Json::numv(const char *k, double def) const {
  const Json *p = find(k);
  if (!p || p->isNull()) return def;
  if (p->isNum()) return p->n;
  if (p->isStr()) {
    char *e = nullptr;
    double v = std::strtod(p->s.c_str(), &e);
    if (e && e != p->s.c_str() && *e == 0) return v;
  }
  return def;
}
int Json::intv(const char *k, int def) const {
  double v = numv(k, NAN);
  return std::isnan(v) ? def : (int)v;
}
bool Json::boolv(const char *k, bool def) const {
  const Json *p = find(k);
  if (!p || p->isNull()) return def;
  if (p->isBool()) return p->b;
  if (p->isNum()) return p->n != 0;
  if (p->isStr()) return p->s == "true" || p->s == "1" || p->s == "yes";
  return def;
}

static void dumpU(std::string &o, unsigned c) {
  char b[8];
  std::snprintf(b, sizeof b, "\\u%04x", c & 0xFFFF);
  o += b;
}
// Text websocket frames must be valid UTF-8. A node name with a stray byte makes
// the browser close the socket the moment that frame arrives.
static void dumpStr(std::string &o, const std::string &s) {
  o.push_back('"');
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    if (c == '"') { o += "\\\""; i++; continue; }
    if (c == '\\') { o += "\\\\"; i++; continue; }
    if (c == '\n') { o += "\\n"; i++; continue; }
    if (c == '\r') { o += "\\r"; i++; continue; }
    if (c == '\t') { o += "\\t"; i++; continue; }
    if (c < 0x20 || c == 0x7F) { dumpU(o, c); i++; continue; }
    if (c < 0x80) { o.push_back((char)c); i++; continue; }
    int need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 0;
    bool ok = need > 0 && i + (size_t)need <= s.size();
    for (int k = 1; ok && k < need; k++)
      if (((unsigned char)s[i + k] & 0xC0) != 0x80) ok = false;
    if (!ok) { dumpU(o, c); i++; continue; }
    o.append(s, i, (size_t)need);
    i += (size_t)need;
  }
  o.push_back('"');
}

static void dumpInto(const Json &j, std::string &o) {
  switch (j.type) {
    case Json::NUL: o += "null"; break;
    case Json::BOOL: o += j.b ? "true" : "false"; break;
    case Json::NUM: {
      if (j.isInt) {
        o += std::to_string(j.i);
        break;
      }
      char b[64];
      std::snprintf(b, sizeof b, "%.9g", j.n);
      o += b;
      break;
    }
    case Json::STR: dumpStr(o, j.s); break;
    case Json::ARR: {
      o.push_back('[');
      for (size_t i = 0; i < j.a.size(); i++) {
        if (i) o.push_back(',');
        dumpInto(j.a[i], o);
      }
      o.push_back(']');
      break;
    }
    case Json::OBJ: {
      o.push_back('{');
      bool first = true;
      for (auto &kv : j.o) {
        if (!first) o.push_back(',');
        first = false;
        dumpStr(o, kv.first);
        o.push_back(':');
        dumpInto(kv.second, o);
      }
      o.push_back('}');
      break;
    }
  }
}
std::string Json::dump() const {
  std::string o;
  o.reserve(64);
  dumpInto(*this, o);
  return o;
}

struct Parser {
  const char *p, *end;
  std::string err;
  void skip() {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
  }
  bool fail(const char *m) {
    err = m;
    return false;
  }
  bool parse(Json &j) {
    skip();
    if (p >= end) return fail("truncated");
    char c = *p;
    if (c == 'n') return lit("null", Json::nul(), j);
    if (c == 't') return lit("true", Json::boolean(true), j);
    if (c == 'f') return lit("false", Json::boolean(false), j);
    if (c == '"') return str(j);
    if (c == '[') return arr(j);
    if (c == '{') return obj(j);
    if (c == '-' || (c >= '0' && c <= '9')) return num(j);
    return fail("bad value");
  }
  bool lit(const char *w, Json v, Json &j) {
    for (const char *q = w; *q; q++)
      if (p >= end || *p++ != *q) return fail("bad literal");
    j = std::move(v);
    return true;
  }
  bool str(Json &j) {
    p++;
    std::string s;
    while (p < end) {
      unsigned char c = (unsigned char)*p++;
      if (c == '"') {
        j = Json::str(std::move(s));
        return true;
      }
      if (c == '\\') {
        if (p >= end) return fail("bad escape");
        char e = *p++;
        switch (e) {
          case '"':
          case '\\':
          case '/': s.push_back(e); break;
          case 'b': s.push_back('\b'); break;
          case 'f': s.push_back('\f'); break;
          case 'n': s.push_back('\n'); break;
          case 'r': s.push_back('\r'); break;
          case 't': s.push_back('\t'); break;
          case 'u': {
            if (p + 4 > end) return fail("bad unicode");
            int cp = 0;
            for (int k = 0; k < 4; k++) {
              char h = *p++;
              cp <<= 4;
              if (h >= '0' && h <= '9') cp += h - '0';
              else if (h >= 'a' && h <= 'f') cp += h - 'a' + 10;
              else if (h >= 'A' && h <= 'F') cp += h - 'A' + 10;
              else return fail("bad unicode");
            }
            if (cp < 0x80) s.push_back((char)cp);
            else if (cp < 0x800) {
              s.push_back((char)(0xC0 | (cp >> 6)));
              s.push_back((char)(0x80 | (cp & 0x3F)));
            } else {
              s.push_back((char)(0xE0 | (cp >> 12)));
              s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
              s.push_back((char)(0x80 | (cp & 0x3F)));
            }
            break;
          }
          default: return fail("bad escape");
        }
      } else s.push_back((char)c);
    }
    return fail("unterminated string");
  }
  bool num(Json &j) {
    const char *s = p;
    if (*p == '-') p++;
    if (p >= end || *p < '0' || *p > '9') return fail("bad number");
    if (*p == '0') p++;
    else while (p < end && *p >= '0' && *p <= '9') p++;
    bool frac = false;
    if (p < end && *p == '.') {
      frac = true;
      p++;
      if (p >= end || *p < '0' || *p > '9') return fail("bad number");
      while (p < end && *p >= '0' && *p <= '9') p++;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
      frac = true;
      p++;
      if (p < end && (*p == '+' || *p == '-')) p++;
      if (p >= end || *p < '0' || *p > '9') return fail("bad number");
      while (p < end && *p >= '0' && *p <= '9') p++;
    }
    std::string t(s, p);
    if (!frac) {
      char *e = nullptr;
      long long v = std::strtoll(t.c_str(), &e, 10);
      if (e && *e == 0) {
        j = Json::integer(v);
        return true;
      }
    }
    char *e = nullptr;
    double v = std::strtod(t.c_str(), &e);
    if (!e || *e) return fail("bad number");
    j = Json::num(v);
    return true;
  }
  bool arr(Json &j) {
    p++;
    j = Json::arr();
    skip();
    if (p < end && *p == ']') {
      p++;
      return true;
    }
    for (;;) {
      Json e;
      if (!parse(e)) return false;
      j.a.push_back(std::move(e));
      skip();
      if (p >= end) return fail("unterminated array");
      if (*p == ',') {
        p++;
        continue;
      }
      if (*p == ']') {
        p++;
        return true;
      }
      return fail("expected comma");
    }
  }
  bool obj(Json &j) {
    p++;
    j = Json::obj();
    skip();
    if (p < end && *p == '}') {
      p++;
      return true;
    }
    for (;;) {
      skip();
      Json key;
      if (!str(key)) return false;
      skip();
      if (p >= end || *p++ != ':') return fail("expected colon");
      Json e;
      if (!parse(e)) return false;
      j.o.emplace(key.s, std::move(e));
      skip();
      if (p >= end) return fail("unterminated object");
      if (*p == ',') {
        p++;
        continue;
      }
      if (*p == '}') {
        p++;
        return true;
      }
      return fail("expected comma");
    }
  }
};

bool Json::parse(const char *p, size_t n, Json &out, std::string *err) {
  Parser ps;
  ps.p = p;
  ps.end = p + n;
  if (!ps.parse(out)) {
    if (err) *err = ps.err;
    out = Json::nul();
    return false;
  }
  return true;
}
bool Json::parse(const std::string &in, Json &out, std::string *err) { return parse(in.data(), in.size(), out, err); }
