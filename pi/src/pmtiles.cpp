#include "pmtiles.hpp"

#include <algorithm>
#include <cstring>
#include <zlib.h>

static bool gunzip(const uint8_t *in, size_t n, std::vector<uint8_t> &out) {
  z_stream s{};
  s.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(in));
  s.avail_in = (uInt)n;
  if (inflateInit2(&s, 16 + MAX_WBITS) != Z_OK) return false;
  out.clear();
  uint8_t buf[4096];
  int rc;
  do {
    s.next_out = buf;
    s.avail_out = sizeof buf;
    rc = inflate(&s, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) {
      inflateEnd(&s);
      return false;
    }
    out.insert(out.end(), buf, buf + (sizeof buf - s.avail_out));
    if (out.size() > 8 * 1024 * 1024) {
      inflateEnd(&s);
      return false;
    }
  } while (rc != Z_STREAM_END);
  inflateEnd(&s);
  return true;
}

static uint64_t le64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
  return v;
}
static bool varint(const uint8_t *&p, const uint8_t *end, uint64_t &v) {
  v = 0;
  for (int shift = 0; p < end && shift < 64; shift += 7) {
    uint8_t b = *p++;
    v |= (uint64_t)(b & 0x7F) << shift;
    if (!(b & 0x80)) return true;
  }
  return false;
}

uint64_t PmPack::tileId(int z, uint32_t x, uint32_t y) {
  uint64_t acc = (((uint64_t)1 << (2 * z)) - 1) / 3;
  uint64_t d = 0;
  for (uint64_t s = ((uint64_t)1 << z) / 2; s > 0; s /= 2) {
    uint64_t rx = (x & s) ? 1 : 0, ry = (y & s) ? 1 : 0;
    d += s * s * ((3 * rx) ^ ry);
    if (ry == 0) {
      if (rx == 1) {
        x = (uint32_t)(s - 1 - x);
        y = (uint32_t)(s - 1 - y);
      }
      std::swap(x, y);
    }
  }
  return acc + d;
}

bool PmPack::readDir(uint64_t off, uint64_t len, std::vector<Entry> &d) {
  if (len == 0 || len > 4 * 1024 * 1024) return false;
  std::vector<uint8_t> raw(len);
  if (!read(off, (uint32_t)len, raw.data())) return false;
  std::vector<uint8_t> plain;
  const uint8_t *p, *end;
  if (internalComp_ == 2) {
    if (!gunzip(raw.data(), raw.size(), plain)) return false;
    p = plain.data();
    end = p + plain.size();
  } else if (internalComp_ == 1 || internalComp_ == 0) {
    p = raw.data();
    end = p + raw.size();
  } else return false;
  uint64_t n, v;
  if (!varint(p, end, n) || n > 2000000) return false;
  d.assign(n, Entry{});
  uint64_t last = 0;
  for (uint64_t i = 0; i < n; i++) {
    if (!varint(p, end, v)) return false;
    last += v;
    d[i].id = last;
  }
  for (uint64_t i = 0; i < n; i++) {
    if (!varint(p, end, v)) return false;
    d[i].run = (uint32_t)v;
  }
  for (uint64_t i = 0; i < n; i++) {
    if (!varint(p, end, v)) return false;
    d[i].len = (uint32_t)v;
  }
  for (uint64_t i = 0; i < n; i++) {
    if (!varint(p, end, v)) return false;
    d[i].off = (v == 0 && i > 0) ? d[i - 1].off + d[i - 1].len : v - 1;
  }
  return true;
}

const PmPack::Entry *PmPack::find(const std::vector<Entry> &d, uint64_t id) {
  auto it = std::upper_bound(d.begin(), d.end(), id, [](uint64_t v, const Entry &e) { return v < e.id; });
  if (it == d.begin()) return nullptr;
  const Entry &e = *(it - 1);
  if (e.run == 0) return &e;
  if (id - e.id < e.run) return &e;
  return nullptr;
}

bool PmPack::open() {
  uint8_t h[127];
  if (!read || !read(0, sizeof h, h)) {
    error = "can't read the file";
    return false;
  }
  if (std::memcmp(h, "PMTiles", 7) != 0 || h[7] != 3) {
    error = "not a PMTiles v3 archive";
    return false;
  }
  uint64_t rootOff = le64(h + 8), rootLen = le64(h + 16);
  leafOff_ = le64(h + 40);
  dataOff_ = le64(h + 56);
  internalComp_ = h[97];
  tileComp_ = h[98];
  tileType = h[99];
  minZoom = h[100];
  maxZoom = h[101];
  if (tileType != 2 && tileType != 3) {
    error = "tiles aren't PNG or JPEG";
    return false;
  }
  if (!readDir(rootOff, rootLen, root_)) {
    error = "can't read its directory";
    return false;
  }
  return true;
}

bool PmPack::get(int z, uint32_t x, uint32_t y, std::vector<uint8_t> &tile, std::string &mime) {
  if (z < minZoom || z > maxZoom) return false;
  uint64_t id = tileId(z, x, y);
  const std::vector<Entry> *dir = &root_;
  std::vector<Entry> leaf;
  for (int depth = 0; depth < 4; depth++) {
    const Entry *e = find(*dir, id);
    if (!e) return false;
    if (e->run > 0) {
      if (e->len == 0 || e->len > 1024 * 1024) return false;
      std::vector<uint8_t> raw(e->len);
      if (!read(dataOff_ + e->off, e->len, raw.data())) return false;
      if (tileComp_ == 2) {
        if (!gunzip(raw.data(), raw.size(), tile)) return false;
      } else tile.swap(raw);
      mime = tileType == 3 ? "image/jpeg" : "image/png";
      return true;
    }
    if (!readDir(leafOff_ + e->off, e->len, leaf)) return false;
    dir = &leaf;
  }
  return false;
}
