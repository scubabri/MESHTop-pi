// MeshCore companion frames on a byte stream (USB CDC, and the same envelope Wi-Fi/Ethernet use).
// The radio sends '>' (0x3E), then a little-endian length, then the payload. The host sends '<' (0x3C)
// the same way. BLE does not use this envelope: one notification is one payload.
// Some notes swap the two markers. Both are accepted on the way in, and we always transmit '<'.
#pragma once
#include <cstdint>
#include <vector>

inline std::vector<uint8_t> encodeHostFrame(const uint8_t *d, size_t n) {
  std::vector<uint8_t> f;
  f.reserve(n + 3);
  f.push_back('<');
  f.push_back((uint8_t)(n & 0xFF));
  f.push_back((uint8_t)((n >> 8) & 0xFF));
  f.insert(f.end(), d, d + n);
  return f;
}

// Pull payloads out of a byte stream. Over-long lengths drop one byte and hunt again, so a debug
// line that happens to contain '>' cannot stall the reader.
class SerialDecoder {
 public:
  static constexpr size_t kMax = 1024;
  void feed(const uint8_t *d, size_t n, std::vector<std::vector<uint8_t>> &out) {
    for (size_t i = 0; i < n; i++) byte(d[i], out);
  }
  void reset() {
    st_ = HUNT;
    need_ = 0;
    buf_.clear();
  }

 private:
  enum { HUNT, LO, HI, BODY } st_ = HUNT;
  size_t need_ = 0;
  std::vector<uint8_t> buf_;
  void byte(uint8_t b, std::vector<std::vector<uint8_t>> &out) {
    switch (st_) {
      case HUNT:
        if (b == '>' || b == '<') st_ = LO;
        break;
      case LO:
        need_ = b;
        st_ = HI;
        break;
      case HI:
        need_ |= (size_t)b << 8;
        if (need_ == 0 || need_ > kMax) {
          st_ = HUNT;
          if (b == '>' || b == '<') st_ = LO;
          break;
        }
        buf_.clear();
        buf_.reserve(need_);
        st_ = BODY;
        break;
      case BODY:
        buf_.push_back(b);
        if (buf_.size() >= need_) {
          out.push_back(std::move(buf_));
          buf_.clear();
          st_ = HUNT;
        }
        break;
    }
  }
};
