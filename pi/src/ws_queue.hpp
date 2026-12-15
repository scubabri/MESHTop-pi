#pragma once
// Outbound WebSocket queue. A full state or node snapshot is replaced, not
// stacked: the browser only needs the latest one. Small frames (packet
// deltas, pings) stay ahead of that snapshot so a slow client does not lose
// them behind a pile of ~130 KB copies.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace http {

struct WsQueue {
  static constexpr size_t kCap = 1536 * 1024;
  struct Item {
    uint8_t op = 0x1;
    std::string payload;
  };
  enum class Kind { Small, State, Nodes };

  std::deque<Item> small;
  Item state, nodes;
  bool hasState = false, hasNodes = false;
  size_t smallBytes = 0;
  uint64_t replaced = 0;
  uint64_t droppedSmall = 0;

  static Kind classify(uint8_t op, const std::string &payload) {
    if (op != 0x1) return Kind::Small;
    if (payload.find("\"t\":\"state\"") != std::string::npos) return Kind::State;
    if (payload.find("\"t\":\"nodes\"") != std::string::npos) return Kind::Nodes;
    return Kind::Small;
  }

  size_t bytes() const { return smallBytes + (hasState ? state.payload.size() : 0) + (hasNodes ? nodes.payload.size() : 0); }

  void clear() {
    small.clear();
    smallBytes = 0;
    hasState = hasNodes = false;
    state = {};
    nodes = {};
  }

  // True when the only queued payload is the one resync frame.
  bool onlyResync() const {
    if (hasState || hasNodes || small.size() != 1) return false;
    return small.front().payload == "{\"t\":\"resync\"}";
  }

  void push(uint8_t op, std::string payload) {
    Kind k = classify(op, payload);
    if (k == Kind::State) {
      if (hasState) replaced++;
      state = Item{op, std::move(payload)};
      hasState = true;
      return;
    }
    if (k == Kind::Nodes) {
      if (hasNodes) replaced++;
      nodes = Item{op, std::move(payload)};
      hasNodes = true;
      return;
    }
    if (bytes() + payload.size() > kCap) {
      // A snapshot can be rebuilt on the next publish. A packet delta cannot.
      if (hasState) replaced++;
      if (hasNodes) replaced++;
      hasState = hasNodes = false;
      state = {};
      nodes = {};
    }
    while (!small.empty() && bytes() + payload.size() > kCap) {
      smallBytes -= small.front().payload.size();
      small.pop_front();
      droppedSmall++;
    }
    if (bytes() + payload.size() > kCap) {
      droppedSmall++;
      return;
    }
    smallBytes += payload.size();
    small.push_back(Item{op, std::move(payload)});
  }

  // Small frames first, then the newest state, then the newest node list.
  bool pop(Item &out) {
    if (!small.empty()) {
      out = std::move(small.front());
      small.pop_front();
      smallBytes -= out.payload.size();
      return true;
    }
    if (hasState) {
      out = std::move(state);
      hasState = false;
      state = {};
      return true;
    }
    if (hasNodes) {
      out = std::move(nodes);
      hasNodes = false;
      nodes = {};
      return true;
    }
    return false;
  }
};

// Bytes actually handed to the socket. A frame is framed before it is written,
// and a frame that has already started must be finished. Dropping the tail of
// `cur` is what made browsers close with 1002 (invalid UTF-8): the next frame's
// bytes were read as the rest of the cut text payload.
struct WsOut {
  std::string cur;
  size_t off = 0;
  WsQueue q;

  static std::string frame(uint8_t op, const std::string &payload) {
    const size_t n = payload.size();
    std::string fr;
    fr.push_back((char)(0x80 | op));
    if (n < 126) fr.push_back((char)n);
    else if (n < 65536) {
      fr.push_back((char)126);
      fr.push_back((char)((n >> 8) & 0xFF));
      fr.push_back((char)(n & 0xFF));
    } else {
      fr.push_back((char)127);
      for (int i = 7; i >= 0; i--) fr.push_back((char)((n >> (8 * i)) & 0xFF));
    }
    fr.append(payload);
    return fr;
  }

  size_t pending() const {
    size_t n = cur.size() > off ? cur.size() - off : 0;
    return n + q.bytes();
  }

  bool writing() const { return off < cur.size(); }

  void enqueue(uint8_t op, std::string payload) { q.push(op, std::move(payload)); }

  // Drop whole frames that have not been written. The frame already partly on
  // the wire (off > 0) stays until it is finished. Then one resync frame is queued.
  size_t dropUnsentAndResync() {
    size_t dropped = 0;
    if (off == 0 && !cur.empty()) {
      dropped += cur.size();
      cur.clear();
    }
    dropped += q.bytes();
    q.clear();
    q.push(0x1, "{\"t\":\"resync\"}");
    return dropped;
  }

  // sink(ptr, len) writes some of those bytes and returns how many, or <= 0 to stop.
  template <class Sink>
  void pump(Sink &&sink) {
    for (;;) {
      if (off >= cur.size()) {
        cur.clear();
        off = 0;
        WsQueue::Item next;
        if (!q.pop(next)) return;
        cur = frame(next.op, next.payload);
      }
      int n = sink(cur.data() + off, cur.size() - off);
      if (n <= 0) return;
      if ((size_t)n > cur.size() - off) n = (int)(cur.size() - off);
      off += (size_t)n;
    }
  }
};

}  // namespace http
