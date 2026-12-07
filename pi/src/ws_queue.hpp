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

}  // namespace http
