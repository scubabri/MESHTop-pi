// ScopeThing core model: portable C++ (no Arduino), shared by the panel firmware and the desktop simulator.
// Everything here runs on ONE thread (the UI loop). The network task only hands over parsed data.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "pstr.h"

namespace st {

struct LatLon {
  double lat = 0, lon = 0;
};

enum Role : uint8_t { ROLE_UNKNOWN = 0, ROLE_COMPANION, ROLE_REPEATER, ROLE_ROOM, ROLE_SENSOR, ROLE_OBSERVER };
Role parseRole(const std::string &r);
const char *roleName(Role r);

// Packet groups used by the feed filter (same as the Car Thing version)
enum Group : uint8_t { G_ADVERT = 0, G_CHANNEL, G_DM, G_TRACE, G_PATH, G_CONTROL, G_COUNT };
const char *groupName(Group g);
uint32_t groupColor(Group g);  // 0xRRGGBB

struct Node {
  PStr key;  // full public key, lower-case hex (stored in external RAM)
  PStr name;
  Role role = ROLE_UNKNOWN;
  bool hasLoc = false;
  double lat = 0, lon = 0;
  int64_t last = 0;       // radio hear time, epoch ms. 0 = this radio has not heard it
  int64_t scopeLast = 0;  // CoreScope packet or advert time on the Pi clock. Directory last_seen is not this
  int64_t dirSeen = 0;    // directory last_seen, kept for labels only. Not a hear and not map activity
  bool heardRadio = false;   // an advert or an unambiguous hop on a packet this radio received
  bool radioAdvert = false;  // an advert frame from the companion radio, not the contact list
  bool fromScope = false;
  bool fromContact = false;  // in the radio's contact list; not itself a radio hear
  int64_t listedAt = 0;      // Pi clock when this station was first known. Clear nodes clamps it.
  // Repeater/room flood scopes seen in a CoreScope directory row. Comma-separated
  // lowercase codes, no '*'. Empty when the directory did not say.
  std::string floodScopes;
};

struct Observer {
  std::string id, name, iata;
  bool hasLoc = false;
  double lat = 0, lon = 0;
  int64_t last = 0;
  int pkh = 0;  // packets last hour
};

// One decoded packet from CoreScope's live feed (already parsed from JSON)
struct PacketIn {
  std::string hash, typeName, observerId, observerName;
  std::vector<std::string> hops;      // hop prefixes (hex), 1-3 bytes, sender's side first
  std::vector<std::string> resolved;  // full keys per hop, "" when unknown
  bool hasSnr = false;
  float snr = 0;
  bool hasRssi = false;
  int rssi = 0;
  // Noise floor of THIS radio when the packet was heard. Only set for packets
  // the companion received. CoreScope RSSI is someone else's receiver.
  bool hasNoise = false;
  int noiseFloor = 0;
  std::string origin;   // "radio", "corescope", or ""
  std::string rawHex;   // payload hex, capped by the producer
  // decoded payload
  std::string pubKey, name, channel, sender, text;
  bool hasLoc = false;
  double lat = 0, lon = 0;
  bool noChatter = false;  // radio only: CHATTER is hidden, so the message isn't added there (alerts still run)
};

struct Route {
  std::vector<LatLon> pts;
  Group group = G_CONTROL;
  std::string label, who, txt, obs, senderKey;
  int hops = 0;
  bool hasSnr = false;
  float snr = 0;
  bool hasRssi = false;
  int rssi = 0;
  bool hasNoise = false;
  int noiseFloor = 0;
  bool mine = false;
  bool feed = true;  // first copy of this transmission (others only draw streaks)
  int64_t ts = 0;
  std::string src;  // "radio", "corescope", "demo", or ""
  struct PathLeg {
    double lat = 0, lon = 0;
    bool dash = false;  // the segment arriving here is an unplaced hop
    std::string name;
    std::string key;  // directory key, so the map can require a marker for this vertex
  };
  std::vector<PathLeg> legs;
};

struct ChannelInfo {
  std::string hash, name, last, who;
  int count = 0;
  int64_t ts = 0;
  int unread = 0;
};

struct ChatMsg {
  std::string id, who, text;
  int64_t ts = 0;
  int rep = 1, hops = -1;
  bool hasSnr = false;
  float snr = 0;
  std::vector<std::string> obs;
  bool fresh = false;
};

enum AlertKind : uint8_t { A_BACK = 0, A_SILENT, A_KEYWORD, A_NEWNODE, A_MENTION, A_TEST };
struct Alert {
  AlertKind kind = A_TEST;
  std::string title, body, channel, key;
  bool hasLoc = false;
  double lat = 0, lon = 0;
  uint32_t color = 0xE6EDF3;
  int64_t ts = 0;
  bool openChannel = false;
  std::string radioConv;  // MeshThing conversation to open
};

struct MyNodeCard {
  std::string key, name;
  Role role = ROLE_UNKNOWN;
  int64_t last = 0;
  bool hasSnr = false;
  float avgSnr = 0;
  int today = -1, observers = -1;
  bool hasLoc = false;
  double lat = 0, lon = 0;
  int status = 2;  // 0 active, 1 degraded, 2 silent
};

struct Watch {  // a node watched for @mentions
  std::string key, name;
  int src = 0;  // 0 picked, 1 settings, 2 my node
};

struct Settings {
  std::string server = "https://corescope.chicagolandmesh.org";
  std::string area = "Chicago, IL";
  int radiusMi = 60;
  std::string watchRepeater;
  std::string myNodesText;   // comma list from the setup page
  std::string keywords;      // comma list
  std::string mentionNames;  // comma list
  std::string mapStyle = "dark";  // dark | light | none
  bool showControl = false;
  bool alertMyNodes = true;
  int quietMin = 60;
  int silentHours = 6;
  bool alertNewNodes = false;
  bool mentionMyNodes = true;
  int idleMin = 5;                // minutes untouched before going back to the map and dimming (0 = never)
  std::string dimMode = "auto";  // when idle: auto (at night) | always | off
  bool feedFolded = false;       // the map's live traffic panel folded down to one line
  std::string theme = "auto";    // auto (day after sunrise) | dark | day
  bool radioOn = false;          // connect to a MeshCore companion radio over Bluetooth
  bool useCoreScope = true;      // false = radio only: CoreScope is never contacted (forces radioOn)
  bool radioOnly() const { return !useCoreScope; }
  int radioPin = 123456;
  std::string radioName;         // optional BLE name filter
  bool chatsToSd = true;         // keep your radio's chats on the SD card (survive restarts; the web page shows them)
  bool phoneMode = false;        // leave messages in the radio's inbox for the phone app
  bool alertSound = true;
  // Direct-message tries before giving up. 3 matches the MeshCore phone app:
  // earlier tries use the saved path, the last try resets it and floods.
  int dmTries = 3;
  bool demo = false;
  std::string mutedChannels;  // comma list of channel names that never alert (CoreScope chatter and your radio alike)
  std::string blockedSenders; // comma list of sender names hidden in Chatter and Mesh on every browser
  // Flood region scopes (MeshCore transport codes). Codes are lowercase.
  // "*" is unscoped and always kept. A missing settings key starts as just "*".
  // A saved regionCodes value, including an older list, is left as stored.
  // regionDefault "" is None. regionChannels is name=code pairs separated by '|'.
  std::string regionCodes = "*";
  std::string regionDefault;
  std::string regionChannels;
};

double milesBetween(const LatLon &a, const LatLon &b);
std::string lower(std::string s);
std::vector<std::string> splitList(const std::string &s);
bool mentionMatch(const std::string &text, const std::string &name);

class Model {
 public:
  Settings cfg;
  LatLon center{41.8781, -87.6298};
  std::string areaLabel = "Chicago, IL";
  std::string repeaterKey, repeaterName;
  bool directoryReady = false;

  std::vector<Node, ExtAlloc<Node>> nodes;
  std::unordered_map<uint64_t, int, std::hash<uint64_t>, std::equal_to<uint64_t>, ExtAlloc<std::pair<const uint64_t, int>>> nodeIndex;
  std::vector<Observer> observers;

  std::vector<Route> feed;  // newest first, max 60
  std::vector<ChannelInfo> channels;
  std::unordered_map<std::string, std::vector<ChatMsg>> messages;  // by lower(channel name without #)
  std::vector<Alert> alerts;                                       // newest first
  std::vector<MyNodeCard> myCards;
  std::vector<std::pair<std::string, std::string>> savedMyNodes;   // key, name
  std::vector<std::pair<std::string, std::string>> savedMentions;  // key, name
  std::vector<std::string> myKeys;  // resolved My Nodes keys
  bool groupOn[G_COUNT] = {true, true, true, true, true, false};

  // stats
  std::vector<int64_t> pktTimes;
  int pktPerMin(int64_t now);
  uint32_t linesSeen = 0;         // packets offered to the map
  uint32_t linesDrawn = 0;        // paths with at least two positions, kept
  uint32_t linesUnresolved = 0;   // not enough located hops to draw a line
  uint32_t linesOutside = 0;      // a line existed but nothing on it was inside the area

  // Filled in handlePacket next to linesSeen, so the raw log cannot drift from the map counter.
  // The panel leaves pktLogOn off and the vector stays empty.
  struct PktLog {
    int64_t seq = 0;
    int64_t ts = 0;
    std::string src, type, from, to, hops, detail, hex;
    std::string id;     // same for every air copy of one transmission
    std::string route;  // hop prefixes only, so a second log of the same reception can be told from a different last hop
    bool hasSnr = false;
    bool hasRssi = false;
    float snr = 0;
    int rssi = 0;
    bool hasNoise = false;
    int noiseFloor = 0;  // this radio's noise floor at the moment the packet was heard
    std::string key;     // sender public key when the packet named one
    std::vector<LatLon> path;  // located hops, sender first. Used by the Packets In Radius filter.
  };
  bool pktLogOn = false;
  std::vector<PktLog> pktLog;
  // Recent RSSI this radio measured, newest last. Capped. Used for the sparkline.
  struct SigSample {
    int64_t ts = 0;
    int rssi = 0;
    bool hasSnr = false;
    float snr = 0;
    bool hasNoise = false;
    int noise = 0;
    std::string key;
  };
  std::vector<SigSample> sig;
  int64_t pktSeq = 0;  // only increases; a clear or a reconnect does not start it over
  uint32_t pktFromCore = 0, pktFromRadio = 0, pktFromOther = 0;
  void clearPktLog() { pktLog.clear(); }

  // callbacks to the UI / platform
  std::function<void(const Route &)> onRoute;
  std::function<void(const PacketIn &)> onPacket;
  std::function<void()> onNodes;  // a node's hear-time or identity changed
  std::function<void(const Alert &)> onAlert;
  std::function<void(const std::string &channel, const ChatMsg &)> onChatMsg;
  std::function<void()> onSaveLists;  // persist savedMyNodes / savedMentions
  std::function<int64_t()> nowMs;
  // Pi "Clear nodes": hear-times at or before this stay hidden. 0 shows everything.
  // A contact timestamp from a radio clock ahead of us is not a hear after this.
  int64_t nodeHideAt = 0;

  // directory
  Node *findKey(const std::string &key);
  Node *upsertNode(const std::string &key, const std::string &name, const std::string &role, bool hasLoc, double lat,
                   double lon, int64_t last, int heard = 0);  // heard: 1 radio, 2 CoreScope
  // Put a node loaded from disk back. Does not invent a radio hear.
  bool restoreNode(Node n);
  // Contact-list / directory time onto this machine's clock. The same raw value always
  // returns the same stamp, so a fast radio clock cannot look newly heard on every sync.
  // 0 means "no timestamp" (do not advance last). Unix seconds are scaled to milliseconds.
  int64_t heardStamp(const std::string &key, int64_t raw);
  void forgetHeardStamps();
  // CoreScope packet or advert activity. Does not set last or heardRadio.
  void noteScope(const std::string &key, int64_t now);
  // Directory last_seen. Does not set last, heardRadio, or scopeLast, and does not wait on the network.
  void noteDirSeen(const std::string &key, int64_t when);
  void noteFloodScopes(const std::string &key, const std::string &scopes);
  void setObservers(std::vector<Observer> obs);
  Observer *findObserver(const std::string &id);
  Node *findByName(const std::string &q);
  std::vector<Node *> search(const std::string &q, size_t max = 40);
  void markDirectoryReady();

  // live packets
  void handlePacket(const PacketIn &p);

  // my nodes + mentions
  void resolveMyNodes();
  bool isMine(const std::string &key) const;
  void setMyNode(const std::string &key, const std::string &name, bool on);
  std::vector<Watch> watches();
  const Watch *watchFor(const std::string &key, const std::string &name);
  void setMention(const std::string &key, const std::string &name, bool on);
  void setMyCards(std::vector<MyNodeCard> cards);  // from health API (or demo)
  void checkSilent();
  void resetLive() {  // forget heard-times, packet rates and de-duplication (switching data source)
    recentPaths_.clear();
    hashCount_.clear();
    myLastHeard_.clear();
    silentAlerted_.clear();
    pktTimes.clear();
    linesSeen = linesDrawn = linesUnresolved = linesOutside = 0;
    // The raw packet ring is the Packets tab. Switching source or the radio reconnecting
    // must not throw those rows away; only the user's Clear does that.
  }
  std::string nameForPrefix(const std::string &prefix, const LatLon *near);
  int64_t lastHeardMine(const std::string &key) const {  // when one of My Nodes was last heard on any path (0 = not yet)
    auto it = myLastHeard_.find(key);
    return it == myLastHeard_.end() ? 0 : it->second;
  }

  // channels
  void setChannels(std::vector<ChannelInfo> ch);
  void setHistory(const std::string &channel, std::vector<ChatMsg> msgs);
  static std::string chKey(const std::string &name);

  void raiseAlert(Alert a, const std::string &dedupe);
  // a muted channel raises no alerts or sounds (keywords and @mentions included); one list for the
  // CoreScope chatter and your radio's channels, matched by name ("Public", "#test")
  bool isMuted(const std::string &channel) const;
  void setMuted(const std::string &channel, bool muted);
  void setBlocked(const std::string &name, bool blocked);
  void testAlert();
  // Pi-clock time this process heard the node. Does not accept a sender or radio clock.
  void stampHeard(const std::string &key, int64_t piMs);

  // filters
  static Group groupOfType(const std::string &typeName, std::string &label);

 private:
  std::unordered_map<std::string, int64_t> recentPaths_;
  std::unordered_map<std::string, int> hashCount_;
  std::unordered_map<std::string, int64_t> alertCooldown_;
  std::unordered_map<std::string, int64_t> myLastHeard_;
  std::unordered_map<std::string, bool> silentAlerted_;
  struct HeardMark {
    int64_t raw = 0;
    int64_t used = 0;
  };
  std::unordered_map<std::string, HeardMark> heardRaw_;
  int routeBudget_ = 12;
  int64_t budgetAt_ = 0;

  Node *nodeByPrefix(const std::string &prefix, const LatLon *near);
  Node *nodeOnPath(const std::string &prefix, const LatLon *prev, const LatLon *next);
  void rememberPacket(const PacketIn &p, int64_t now);
  void noteHeard(const std::string &key);
  void checkKeywords(const PacketIn &p);
  void checkMentions(const PacketIn &p);
  void addChatMsg(const PacketIn &p);
};

}  // namespace st
