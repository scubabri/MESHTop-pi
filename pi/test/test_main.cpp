#include "app.hpp"
#include "corescope.hpp"
#include "fake_radio.hpp"
#include "json.hpp"
#include "privacy_gate.hpp"
#include "serial_framing.hpp"
#include "serial_link.hpp"
#include "weather.hpp"

#include "app/radio_bridge.h"
#include "core/companion.h"
#include "core/model.h"
#include "core/sha256.h"
#include "ws_queue.hpp"

#include <pty.h>

#ifdef MESHTOP_HAVE_SQLITE
#include <sqlite3.h>
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " " << #cond << "\n"; fails++; } } while (0)

static void testPathLines() {
  st::Model m;
  m.nowMs = [] { return 1700000000000LL; };
  m.pktLogOn = true;
  m.cfg.radiusMi = 60;
  m.center = {40.60, -112.46};
  std::string local(64, '0');
  local[0] = 'a';
  local[1] = 'b';
  local[2] = '1';
  std::string far(64, '0');
  far[0] = 'a';
  far[1] = 'b';
  far[2] = '9';
  std::string me(64, 'd');
  m.upsertNode(local, "Local-RPT", "repeater", true, 40.70, -112.40, 1);
  m.upsertNode(far, "Seattle-RPT", "repeater", true, 47.60, -122.33, 1);
  m.upsertNode(me, "My radio", "companion", true, 40.60, -112.46, 1);
  st::PacketIn p;
  p.typeName = "GRP_TXT";
  p.hash = "hop1";
  p.hops = {"ab"};
  p.observerId = me;
  p.sender = "Someone";
  m.handlePacket(p);
  CHECK(!m.feed.empty());
  CHECK(m.feed[0].pts.size() >= 2);
  CHECK(m.linesDrawn >= 1);
  CHECK(m.linesUnresolved == 0);
  st::PacketIn lone;
  lone.typeName = "GRP_TXT";
  lone.hash = "hop2";
  lone.hops = {"ff"};
  lone.observerId = me;
  m.handlePacket(lone);
  CHECK(m.linesUnresolved >= 1);
  st::PacketIn ad;
  ad.typeName = "ADVERT";
  ad.hash = "adv1";
  ad.pubKey = std::string(64, 'e');
  ad.name = "Hill";
  ad.hasLoc = true;
  ad.lat = 40.65;
  ad.lon = -112.50;
  ad.observerId = me;
  m.handlePacket(ad);
  CHECK(m.feed[0].pts.size() >= 2);
  CHECK(m.linesDrawn >= 2);
  CHECK(m.linesSeen == 3);
  CHECK(m.pktLog.size() == 3);
  CHECK(m.pktSeq == 3);
  CHECK(m.pktLog[0].type == "GRP_TXT");
  CHECK(m.pktLog[2].type == "ADVERT");
  st::PacketIn rad;
  rad.origin = "radio";
  rad.typeName = "GRP_TXT";
  rad.hash = "rad1";
  rad.pubKey = local;
  rad.name = "Local-RPT";
  rad.hops = {"ff", "ab"};
  rad.observerId = me;
  rad.observerName = "Your radio";
  m.handlePacket(rad);
  CHECK(!m.feed.empty());
  CHECK(m.feed[0].src == "radio");
  CHECK(m.feed[0].legs.size() >= 2);
  bool dashed = false;
  for (auto &lg : m.feed[0].legs)
    if (lg.dash && lg.name.find("ff") != std::string::npos) dashed = true;
  CHECK(dashed);
  CHECK(std::fabs(m.feed[0].legs.back().lat - 40.60) < 0.05);
  m.resetLive();
  CHECK(m.linesSeen == 0);
  CHECK(m.pktLog.size() == 4);
  CHECK(m.pktSeq == 4);
}

static void testJson() {
  Json j;
  std::string err;
  CHECK(Json::parse("{\"a\":1,\"b\":\"x\\n\",\"c\":[true,null],\"d\":-2.5}", j, &err));
  CHECK(j.intv("a", 0) == 1);
  CHECK(j.strv("b") == "x\n");
  CHECK(j.find("c") && j.find("c")->a.size() == 2);
  CHECK(j.find("c")->a[0].b);
  CHECK(j.numv("d", 0) == -2.5);
  Json back;
  CHECK(Json::parse(j.dump(), back));
  CHECK(back.strv("b") == "x\n");
}

static void testWeather() {
  const char *js =
      "{\"dateTime\":1700000000,\"usUnits\":1,\"outTemp\":42.2,\"outHumidity\":31,"
      "\"barometer\":29.984,\"windDir\":270,\"windSpeed\":5.2,\"windGust\":9.4,\"dayRain\":0}";
  CHECK(weather::parseObservation(js, 1700000000000LL));
  weather::Cfg c;
  c.on = true;
  c.callsign = "KA7KDX";
  c.units = "us";
  c.templ = "{call} WX {temp} {rh} {baro} {wind} R{rain}";
  weather::setCfg(c);
  std::string line = weather::formatLine();
  CHECK(line == "KA7KDX WX 42F 31% 29.98in W 5g9mph R0.00in");
  CHECK(weather::observationFresh(1700000000000LL + 5 * 60 * 1000));
  CHECK(!weather::observationFresh(1700000000000LL + 11 * 60 * 1000));
  std::string ch, out;
  CHECK(!weather::takeSend(1700000000000LL + 11 * 60 * 1000, ch, out));
#ifdef MESHTOP_HAVE_SQLITE
  const char *dbp = "/tmp/meshtop-wx-test.sdb";
  std::remove(dbp);
  sqlite3 *db = nullptr;
  CHECK(sqlite3_open(dbp, &db) == SQLITE_OK);
  const char *ddl =
      "CREATE TABLE archive (dateTime INTEGER, usUnits INTEGER, outTemp REAL, outHumidity REAL, "
      "barometer REAL, windDir REAL, windSpeed REAL, windGust REAL, rain REAL);"
      "INSERT INTO archive VALUES (1700000000, 1, 42.2, 31, 29.984, 270, 5.2, 9.4, 0);";
  char *sqlErr = nullptr;
  CHECK(sqlite3_exec(db, ddl, nullptr, nullptr, &sqlErr) == SQLITE_OK);
  if (sqlErr) sqlite3_free(sqlErr);
  sqlite3_close(db);
  weather::Cfg dbc;
  dbc.on = true;
  dbc.source = "sqlite";
  dbc.db = dbp;
  dbc.callsign = "KA7KDX";
  dbc.units = "us";
  dbc.templ = "{call} WX {temp} {rh} {baro} {wind} R{rain}";
  weather::setCfg(dbc);
  weather::tick(1700000000000LL + 5 * 60 * 1000);
  CHECK(weather::formatLine() == "KA7KDX WX 42F 31% 29.98in W 5g9mph R0.00in");
  std::remove(dbp);
#endif
}

static void testClearNodesClock() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  std::string key(64, 'a');
  int64_t future = T + 10 * 60 * 1000;  // radio clock 10 minutes fast
  int64_t stamp = m.heardStamp(key, future);
  CHECK(stamp == T);
  CHECK(m.heardStamp(key, future) == stamp);
  T += 60000;  // a later contact sync must not call the same advert "heard now"
  CHECK(m.heardStamp(key, future) == stamp);
  m.upsertNode(key, "Ridge", "repeater", true, 40.6, -112.46, stamp, 1);
  CHECK(m.findKey(key) && m.findKey(key)->last == stamp);
  m.nodeHideAt = T;
  int64_t pinned = m.heardStamp(key, future + 60000);  // a newer advert, clock still fast
  CHECK(pinned == m.nodeHideAt);
  m.upsertNode(key, "Ridge", "repeater", true, 40.6, -112.46, pinned, 1);
  CHECK(m.findKey(key)->last <= m.nodeHideAt);
  // Unix seconds from a contact frame, and a missing timestamp.
  std::string key2(64, 'b');
  int64_t sec = m.heardStamp(key2, 1700000000LL);
  CHECK(sec == 1700000000LL * 1000);
  CHECK(m.heardStamp(key2, 0) == 0);
  m.upsertNode(key2, "Mill", "room", true, 40.5, -112.4, sec, 1);
  m.upsertNode(key2, "Mill", "room", true, 40.5, -112.4, 0, 1);  // no timestamp must not wipe a real one
  CHECK(m.findKey(key2)->last == sec);
  CHECK(sec < m.nodeHideAt);
  // A real hear after the clear (server clock) brings the node back.
  T += 5000;
  m.upsertNode(key, "Ridge", "repeater", true, 40.6, -112.46, T, 1);
  CHECK(m.findKey(key)->last == T);
  CHECK(m.findKey(key)->last > m.nodeHideAt);
  // A contact-list time after the clear is not an advert we received.
  std::string key3(64, 'c');
  int64_t contact = T - 1000;
  CHECK(contact > m.nodeHideAt);
  CHECK(m.heardStamp(key3, contact) == m.nodeHideAt);
}

static void testPathEndpointsAfterClear() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.cfg.radiusMi = 80;
  m.center = {40.60, -112.46};
  std::string sender(64, 'a');
  std::string hop(64, 'b');
  std::string me(64, 'c');
  std::string bystander(64, 'e');
  int64_t old = T - 3600000;
  m.upsertNode(sender, "Sender", "companion", true, 40.61, -112.45, old, 1);
  m.upsertNode(hop, "Hop", "repeater", true, 40.62, -112.44, old, 1);
  m.upsertNode(me, "Your radio", "companion", true, 40.60, -112.46, old, 1);
  m.upsertNode(bystander, "Other", "room", true, 40.63, -112.43, old, 1);
  m.nodeHideAt = T;
  for (auto *n : {m.findKey(sender), m.findKey(hop), m.findKey(me), m.findKey(bystander)}) n->last = T;
  T += 4000;
  st::PacketIn p;
  p.origin = "radio";
  p.typeName = "GRP_TXT";
  p.hash = "after-clear";
  p.pubKey = sender;
  p.name = "Sender";
  p.hops = {hop.substr(0, 2)};
  p.observerId = me;
  p.observerName = "Your radio";
  m.handlePacket(p);
  CHECK(m.findKey(sender)->last == T);
  CHECK(m.findKey(hop)->last == T);
  CHECK(m.findKey(me)->last == T);
  CHECK(m.findKey(bystander)->last == m.nodeHideAt);
  CHECK(!m.feed.empty());
}

static void testRadioHopRange() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.cfg.radiusMi = 200;
  m.center = {40.60, -112.46};
  std::string me(64, 'c');
  std::string near(64, '0');
  near[0] = 'a';
  near[1] = 'b';
  near[2] = '1';
  std::string far(64, '0');
  far[0] = 'a';
  far[1] = 'b';
  far[2] = '9';
  std::string a(64, '0');
  a[0] = 'd';
  a[1] = 'e';
  a[2] = '1';
  std::string b(64, '0');
  b[0] = 'd';
  b[1] = 'e';
  b[2] = '2';
  m.upsertNode(me, "Your radio", "companion", true, 40.60, -112.46, T - 1000, 1);
  m.upsertNode(near, "Tooele", "repeater", true, 40.68, -112.42, T - 1000, 0);
  m.upsertNode(far, "Ogden", "repeater", true, 41.22, -111.97, T - 1000, 0);
  m.upsertNode(a, "West-A", "repeater", true, 40.65, -112.40, T - 1000, 0);
  m.upsertNode(b, "West-B", "repeater", true, 40.66, -112.41, T - 1000, 0);
  st::PacketIn p;
  p.origin = "radio";
  p.typeName = "GRP_TXT";
  p.hash = "near";
  p.hops = {"ab"};
  p.observerId = me;
  p.observerName = "Your radio";
  m.handlePacket(p);
  CHECK(m.findKey(near)->heardRadio);
  CHECK(!m.findKey(far)->heardRadio);
  CHECK(!m.feed.empty());
  bool usedFar = false, usedNear = false;
  for (auto &lg : m.feed[0].legs) {
    if (lg.name.find("Ogden") != std::string::npos) usedFar = true;
    if (lg.name.find("Tooele") != std::string::npos) usedNear = true;
  }
  CHECK(usedNear);
  CHECK(!usedFar);
  st::PacketIn q;
  q.origin = "radio";
  q.typeName = "GRP_TXT";
  q.hash = "amb";
  q.pubKey = near;
  q.name = "Tooele";
  q.hops = {"de"};
  q.observerId = me;
  q.observerName = "Your radio";
  m.handlePacket(q);
  // Two nodes share the prefix inside RF range. That is a dashed gap.
  // Neither is marked heard.
  CHECK(!m.findKey(a)->heardRadio);
  CHECK(m.findKey(a)->last == T - 1000);
  CHECK(!m.findKey(b)->heardRadio);
  CHECK(m.findKey(b)->last == T - 1000);
  CHECK(!m.feed.empty());
  for (auto &lg : m.feed[0].legs) {
    CHECK(lg.name.find("West-A") == std::string::npos);
    CHECK(lg.name.find("West-B") == std::string::npos);
  }
  st::Companion radio;
  st::RContact c;
  c.key = std::string(64, 'f');
  c.name = "From the contact list";
  c.type = 2;
  c.hasLoc = true;
  c.lat = 41.22;
  c.lon = -111.97;
  c.lastAdvert = T;
  radio.contacts.push_back(c);
  st::bridgeContacts(m, radio, true);
  CHECK(m.findKey(std::string(64, 'f')));
  CHECK(!m.findKey(std::string(64, 'f'))->heardRadio);
  CHECK(m.findKey(std::string(64, 'f'))->fromContact);
}

static void testCoreScopeOriginatorOnly() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.cfg.radiusMi = 80;
  m.center = {40.60, -112.46};
  std::string sender(64, 'a');
  std::string hop(64, 'b');
  std::string other(64, 'd');
  m.upsertNode(sender, "Src", "companion", true, 40.61, -112.45, T - 60000, 2);
  m.upsertNode(hop, "Hop", "repeater", true, 40.62, -112.44, T - 60000, 2);
  m.upsertNode(other, "Far", "repeater", true, 41.22, -111.97, T - 60000, 2);
  m.nodeHideAt = T;
  m.findKey(sender)->last = T;
  m.findKey(hop)->last = T;
  m.findKey(other)->last = T;
  T += 5000;
  st::PacketIn p;
  p.origin = "corescope";
  p.typeName = "GRP_TXT";
  p.hash = "cs1";
  p.pubKey = sender;
  p.hops = {hop.substr(0, 2)};
  m.handlePacket(p);
  CHECK(m.findKey(sender)->last == m.nodeHideAt);
  CHECK(m.findKey(hop)->last == m.nodeHideAt);
  CHECK(!m.findKey(hop)->heardRadio);
  CHECK(m.heardStamp(other, T + 1000) == m.nodeHideAt);
  m.upsertNode(other, "Far", "repeater", true, 41.22, -111.97, m.heardStamp(other, T + 1000), 2);
  CHECK(m.findKey(other)->last == m.nodeHideAt);
}

static void testResolvedPathsDraw() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.cfg.radiusMi = 5;
  m.center = {40.60, -112.46};
  m.groupOn[st::G_CONTROL] = false;
  std::string me(64, 'c');
  std::string lastHop(64, '1');
  std::string mid(64, '2');
  std::string sender(64, '3');
  std::string ogden(64, '9');
  std::string bystander(64, '8');
  m.upsertNode(me, "Your radio", "companion", true, 40.60, -112.46, T - 7200000, 1);
  m.upsertNode(lastHop, "ERC-FMND-RPTR", "repeater", true, 40.64, -112.44, T - 7200000, 0);
  m.upsertNode(mid, "TOOELE WEST HRPT", "repeater", true, 40.72, -112.50, T - 7200000, 0);
  m.upsertNode(sender, "Barn-Base", "repeater", true, 40.80, -112.55, T - 7200000, 0);
  m.upsertNode(ogden, "Ogden", "repeater", true, 41.22, -111.97, T - 7200000, 0);
  m.upsertNode(bystander, "Not on path", "repeater", true, 40.63, -112.48, T - 7200000, 0);
  m.nodeHideAt = T;
  for (auto *n : {m.findKey(me), m.findKey(lastHop), m.findKey(mid), m.findKey(sender), m.findKey(ogden), m.findKey(bystander)})
    n->last = T;
  T += 5000;
  st::PacketIn radio;
  radio.origin = "radio";
  radio.typeName = "REQ";
  radio.hash = "radio-req";
  radio.hops = {mid.substr(0, 4), lastHop.substr(0, 4)};
  radio.observerId = me;
  radio.observerName = "Your radio";
  m.handlePacket(radio);
  CHECK(!m.feed.empty());
  CHECK(m.feed[0].src == "radio");
  CHECK(m.feed[0].pts.size() >= 2);
  CHECK(m.feed[0].legs.size() >= 2);
  CHECK(m.findKey(lastHop)->heardRadio);
  CHECK(m.findKey(lastHop)->last == T);
  CHECK(m.findKey(mid)->heardRadio);
  CHECK(m.findKey(mid)->last == T);
  CHECK(m.findKey(lastHop)->last > m.nodeHideAt);
  CHECK(!m.findKey(ogden)->heardRadio);
  CHECK(m.findKey(bystander)->last == m.nodeHideAt);
  st::PacketIn scope;
  scope.origin = "corescope";
  scope.typeName = "REQ";
  scope.hash = "scope-req";
  scope.pubKey = sender;
  scope.name = "Uhuru_Observer";
  scope.hops = {mid.substr(0, 4), lastHop.substr(0, 4)};
  scope.resolved = {mid, lastHop};
  scope.observerId = "scope-obs";
  scope.observerName = "Logan West";
  m.handlePacket(scope);
  bool sawScope = false;
  for (auto &r : m.feed)
    if (r.src == "corescope" && r.pts.size() >= 2) sawScope = true;
  CHECK(sawScope);
  CHECK(m.findKey(sender)->last == m.nodeHideAt);
}

static void testFarPrefixNotHeard() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.cfg.radiusMi = 80;
  m.center = {40.60, -112.46};
  std::string me(64, 'c');
  std::string local(64, '0');
  local[0] = 'a';
  local[1] = 'b';
  local[2] = '1';
  std::string pnw(64, '0');
  pnw[0] = 'a';
  pnw[1] = 'b';
  pnw[2] = '9';
  m.upsertNode(me, "Your radio", "companion", true, 40.60, -112.46, T - 1000, 1);
  m.upsertNode(local, "ERC-FMND-RPTR", "repeater", true, 40.66, -112.42, T - 1000, 0);
  m.upsertNode(pnw, "Seattle", "repeater", true, 47.60, -122.33, T - 1000, 0);
  st::PacketIn radio;
  radio.origin = "radio";
  radio.typeName = "REQ";
  radio.hash = "pnw";
  radio.hops = {"ab"};
  radio.observerId = me;
  radio.observerName = "Your radio";
  m.handlePacket(radio);
  CHECK(m.findKey(local)->heardRadio);
  CHECK(m.findKey(local)->last == T);
  CHECK(!m.findKey(pnw)->heardRadio);
  CHECK(m.findKey(pnw)->last == T - 1000);
  CHECK(!m.feed.empty());
  for (auto &lg : m.feed[0].legs) CHECK(lg.lat < 45.0);
  // The packet's sender is the Seattle node itself. That full key must not
  // become a hear, and it must not start a line that drops the Utah hop.
  st::PacketIn farFrom;
  farFrom.origin = "radio";
  farFrom.typeName = "REQ";
  farFrom.hash = "far-sender";
  farFrom.pubKey = pnw;
  farFrom.hops = {"ab"};
  farFrom.observerId = me;
  farFrom.observerName = "Your radio";
  m.handlePacket(farFrom);
  CHECK(m.findKey(local)->heardRadio);
  CHECK(m.findKey(local)->last == T);
  CHECK(!m.findKey(pnw)->heardRadio);
  CHECK(m.findKey(pnw)->last == T - 1000);
  CHECK(!m.feed.empty());
  // The sender is outside the 50 km walk, so it is not heard, but the path
  // still starts there and still includes the Utah hop.
  bool sawLocal = false, sawSender = false;
  for (auto &lg : m.feed[0].legs) {
    if (lg.name.find("ERC-FMND") != std::string::npos) sawLocal = true;
    if (lg.key == pnw || lg.lat > 45.0) sawSender = true;
  }
  CHECK(sawLocal);
  CHECK(sawSender);
  // The prefix matches only the distant node. Draw it. Do not mark it heard.
  st::PacketIn onlyFar;
  onlyFar.origin = "radio";
  onlyFar.typeName = "REQ";
  onlyFar.hash = "only-far";
  onlyFar.pubKey = pnw;
  onlyFar.hops = {"ab9"};
  onlyFar.observerId = me;
  onlyFar.observerName = "Your radio";
  m.handlePacket(onlyFar);
  CHECK(!m.findKey(pnw)->heardRadio);
  CHECK(m.findKey(pnw)->last == T - 1000);
  bool farLeg = false, nearLeg = false;
  for (auto &lg : m.feed[0].legs) {
    if (lg.lat > 45.0) farLeg = true;
    if (lg.lat < 45.0) nearLeg = true;
  }
  CHECK(farLeg);
  CHECK(nearLeg);
  int64_t pnwBefore = m.findKey(pnw)->last;
  st::PacketIn scope;
  scope.origin = "corescope";
  scope.typeName = "REQ";
  scope.hash = "scope-pnw";
  scope.pubKey = pnw;
  scope.hops = {"ab"};
  scope.resolved = {pnw};
  scope.observerId = me;
  scope.observerName = "Your radio";
  m.handlePacket(scope);
  CHECK(m.findKey(pnw)->last == pnwBefore);
  CHECK(!m.findKey(pnw)->heardRadio);
  CHECK(m.findKey(pnw)->scopeLast == T);
  bool scopeFar = false, scopeNear = false;
  for (auto &r : m.feed)
    if (r.src == "corescope")
      for (auto &pt : r.pts) {
        if (pt.lat > 45.0) scopeFar = true;
        if (pt.lat < 45.0) scopeNear = true;
      }
  CHECK(scopeFar);
  CHECK(scopeNear);
}

static void testRadioPathKeepsDistantOrigin() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.cfg.radiusMi = 30;
  m.center = {40.60, -112.46};
  std::string me(64, 'c');
  std::string local(64, '1');
  std::string cedar(64, '2');
  std::string sender(64, '3');
  std::string ambA(64, '0');
  std::string ambB(64, '0');
  ambA[0] = 'a'; ambA[1] = 'b'; ambA[2] = 'c'; ambA[3] = '1';
  ambB[0] = 'a'; ambB[1] = 'b'; ambB[2] = 'c'; ambB[3] = '2';
  m.upsertNode(me, "BK", "companion", true, 40.60, -112.46, T - 1000, 1);
  m.upsertNode(local, "Tooele", "repeater", true, 40.68, -112.50, T - 1000, 0);
  m.upsertNode(cedar, "Cedar City", "repeater", true, 37.70, -113.06, T - 1000, 0);
  m.upsertNode(sender, "Daniel/JUA1", "repeater", true, 38.40, -112.70, T - 1000, 0);
  m.upsertNode(ambA, "West-A", "repeater", true, 39.10, -113.40, T - 1000, 0);
  m.upsertNode(ambB, "West-B", "repeater", true, 41.90, -113.90, T - 1000, 0);
  st::PacketIn p;
  p.origin = "radio";
  p.typeName = "GRP_TXT";
  p.hash = "full";
  p.sender = "Daniel/JUA1";
  p.channel = "Public";
  p.hops = {cedar.substr(0, 4), "abc", local.substr(0, 4)};
  p.observerId = me;
  p.observerName = "Your radio";
  m.handlePacket(p);
  CHECK(m.findKey(local)->heardRadio);
  CHECK(!m.findKey(cedar)->heardRadio);
  CHECK(!m.findKey(sender)->heardRadio);
  CHECK(!m.findKey(ambA)->heardRadio);
  CHECK(!m.findKey(ambB)->heardRadio);
  CHECK(m.findKey(cedar)->last == T - 1000);
  CHECK(m.findKey(sender)->last == T - 1000);
  bool sawSender = false, sawCedar = false, sawLocal = false, sawRadio = false, dashed = false;
  CHECK(!m.feed.empty());
  for (auto &lg : m.feed[0].legs) {
    if (lg.key == sender) sawSender = true;
    if (lg.key == cedar) sawCedar = true;
    if (lg.key == local) sawLocal = true;
    if (lg.key == me) sawRadio = true;
    if (lg.dash) dashed = true;
    CHECK(lg.name.find("West-A") == std::string::npos);
    CHECK(lg.name.find("West-B") == std::string::npos);
  }
  CHECK(sawSender);
  CHECK(sawCedar);
  CHECK(sawLocal);
  CHECK(sawRadio);
  CHECK(dashed);
  st::PacketIn scope;
  scope.origin = "corescope";
  scope.typeName = "GRP_TXT";
  scope.hash = "scope-full";
  scope.pubKey = sender;
  scope.sender = "Daniel/JUA1";
  scope.hops = {cedar.substr(0, 4)};
  scope.resolved = {cedar};
  scope.observerId = "obs";
  scope.observerName = "Shad";
  m.handlePacket(scope);
  CHECK(!m.findKey(cedar)->heardRadio);
  CHECK(!m.findKey(sender)->heardRadio);
  CHECK(m.findKey(sender)->scopeLast == T);
}

static void testCoreScopePathNotRadio() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.center = {40.60, -112.46};
  std::string me(64, 'c');
  std::string sierra(64, '1');
  std::string spike(64, '2');
  std::string shelf(64, '3');
  m.upsertNode(me, "Your radio", "companion", true, 40.60, -112.46, T - 5000, 1);
  m.upsertNode(sierra, "High Sierra", "repeater", true, 38.90, -119.80, 0, 2);
  m.upsertNode(spike, "Golden Spike", "repeater", true, 41.62, -112.55, 0, 2);
  m.upsertNode(shelf, "Directory only", "repeater", true, 40.70, -112.40, 0, 2);
  int64_t sierraLast = m.findKey(sierra)->last;
  st::PacketIn p;
  p.origin = "corescope";
  p.typeName = "PATH";
  p.hash = "long";
  p.pubKey = sierra;
  p.hops = {spike.substr(0, 2)};
  p.resolved = {spike};
  p.observerId = me;
  p.observerName = "Logan";
  m.handlePacket(p);
  CHECK(!m.findKey(sierra)->heardRadio);
  CHECK(!m.findKey(spike)->heardRadio);
  CHECK(m.findKey(sierra)->last == sierraLast);
  CHECK(m.findKey(sierra)->scopeLast == T);
  CHECK(m.findKey(spike)->scopeLast == T);
  CHECK(m.findKey(shelf)->scopeLast == 0);
  CHECK(!m.findKey(shelf)->heardRadio);
  bool sawSierra = false, sawSpike = false;
  for (auto &r : m.feed)
    if (r.src == "corescope")
      for (auto &pt : r.pts) {
        if (pt.lat < 39.5) sawSierra = true;
        if (pt.lat > 41.2 && pt.lat < 42.0) sawSpike = true;
      }
  CHECK(sawSierra);
  CHECK(sawSpike);
}

static void testPacketPathRecordsHops() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.pktLogOn = true;
  m.center = {40.60, -112.46};
  m.cfg.radiusMi = 60;
  std::string me(64, 'c');
  std::string near(64, '1');
  std::string far(64, '2');
  m.upsertNode(me, "Your radio", "companion", true, 40.60, -112.46, T - 1000, 1);
  m.upsertNode(near, "Tooele", "repeater", true, 40.66, -112.42, T - 1000, 0);
  m.upsertNode(far, "Seattle", "repeater", true, 47.60, -122.33, T - 1000, 0);
  st::PacketIn p;
  p.origin = "corescope";
  p.typeName = "PATH";
  p.hash = "enter";
  p.pubKey = far;
  p.hops = {near.substr(0, 4)};
  p.resolved = {near};
  p.observerId = "obs-far";
  m.handlePacket(p);
  CHECK(!m.pktLog.empty());
  bool sawNear = false, sawFar = false;
  for (auto &ll : m.pktLog.back().path) {
    if (ll.lat > 40.5 && ll.lat < 41.0) sawNear = true;
    if (ll.lat > 47.0) sawFar = true;
  }
  CHECK(sawNear);
  CHECK(sawFar);
  CHECK(!m.findKey(near)->heardRadio);
  CHECK(!m.findKey(far)->heardRadio);
}

static void testTwoBytePathKeepsLastHop() {
  st::Companion radio;
  std::vector<st::HeardPkt> got;
  radio.onHeard = [&](const st::HeardPkt &h) { got.push_back(h); };
  // Flood group text, 2-byte hashes, three hops, last hop 7d88.
  // path_len 0x43 packs hash size 2 (bits 6-7 = 1) and hop count 3.
  uint8_t strong[] = {
    0x88, 47, (uint8_t)-49,
    0x15, 0x43,
    0x25, 0x00, 0x3d, 0x92, 0x7d, 0x88,
    0xca, 0x11, 0x00, 0x01
  };
  radio.frame(strong, sizeof strong);
  CHECK(got.size() == 1);
  CHECK(got[0].type == 5);
  CHECK(got[0].hops.size() == 3);
  CHECK(got[0].hops[0] == "2500");
  CHECK(got[0].hops[1] == "3d92");
  CHECK(got[0].hops[2] == "7d88");
  CHECK(got[0].rssi == -49);
  CHECK(got[0].snr > 11.7f && got[0].snr < 11.8f);
  // Same payload, heard direct from 3d92. The path really ends there; 7d88 was not dropped.
  uint8_t weak[] = {
    0x88, (uint8_t)-25, (uint8_t)-86,
    0x15, 0x42,
    0x25, 0x00, 0x3d, 0x92,
    0xca, 0x11, 0x00, 0x01
  };
  radio.frame(weak, sizeof weak);
  CHECK(got.size() == 2);
  CHECK(got[1].hops.size() == 2);
  CHECK(got[1].hops.back() == "3d92");
  CHECK(got[0].id == got[1].id);
  CHECK(got[1].rssi == -86);
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.pktLogOn = true;
  st::bridgeHeard(m, radio, got[0]);
  st::bridgeHeard(m, radio, got[1]);
  CHECK(m.pktLog.size() == 2);
  CHECK(m.pktLog[0].route == "2500>3d92>7d88");
  CHECK(m.pktLog[1].route == "2500>3d92");
  CHECK(m.pktLog[0].id == m.pktLog[1].id);
  int before = (int)m.pktLog.size();
  st::bridgeHeard(m, radio, got[0]);
  CHECK((int)m.pktLog.size() == before);
  CHECK(m.linesSeen == 2);
}

static void testCompanionRxListed() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.pktLogOn = true;
  m.cfg.radiusMi = 80;
  m.center = {40.60, -112.46};
  std::string me(64, 'c');
  std::string hop(64, '1');
  std::string pnw(64, '9');
  pnw[0] = '1';
  pnw[1] = '1';
  pnw[2] = '1';
  pnw[3] = '1';
  m.upsertNode(me, "KA7KDX", "companion", true, 40.60, -112.46, T - 5000, 1);
  m.upsertNode(hop, "ERC-FMND-RPTR", "repeater", true, 40.64, -112.44, T - 5000, 0);
  m.upsertNode(pnw, "Seattle", "repeater", true, 47.60, -122.33, T - 5000, 0);
  st::Companion radio;
  radio.selfKey = me;
  radio.selfName = "KA7KDX";
  st::HeardPkt h;
  h.type = 0;
  h.snr = 7.5f;
  h.rssi = -90;
  h.id = 0xabc;
  h.hops = {hop.substr(0, 4)};
  h.raw = "0102";
  st::bridgeHeard(m, radio, h);
  CHECK(!m.pktLog.empty());
  CHECK(m.pktLog.back().src == "radio");
  CHECK(m.pktLog.back().type == "REQ");
  CHECK(m.pktLog.back().to == "Your radio");
  CHECK(m.pktLog.back().hasSnr);
  CHECK(m.pktLog.back().hasRssi);
  CHECK(m.findKey(hop)->heardRadio);
  CHECK(m.findKey(hop)->last == T);
  CHECK(m.findKey(me)->last == T);
  CHECK(!m.feed.empty());
  CHECK(m.feed[0].src == "radio");
  CHECK(m.feed[0].pts.size() >= 2);
  bool sawHop = false, sawFar = false;
  for (auto &lg : m.feed[0].legs) {
    if (lg.key == hop) sawHop = true;
    if (lg.lat > 45) sawFar = true;
  }
  CHECK(sawHop);
  CHECK(!sawFar);
  CHECK(!m.findKey(pnw)->heardRadio);
  CHECK(m.findKey(pnw)->last == T - 5000);
  int markers = 0;
  for (auto *n : {m.findKey(me), m.findKey(hop)})
    if (n && n->heardRadio && n->last == T && n->hasLoc) markers++;
  CHECK(markers == 2);
}

static void testRadioLogSurvivesFlood() {
  st::Model m;
  int64_t T = 1700000000000LL;
  m.nowMs = [&] { return T; };
  m.pktLogOn = true;
  for (int i = 0; i < 8; i++) {
    st::PacketIn p;
    p.origin = "radio";
    p.typeName = "REQ";
    p.hash = "radio-" + std::to_string(i);
    p.observerName = "Your radio";
    p.hasSnr = true;
    p.snr = 4;
    m.handlePacket(p);
  }
  for (int i = 0; i < 600; i++) {
    st::PacketIn p;
    p.origin = "corescope";
    p.typeName = "GRP_TXT";
    p.hash = "scope-" + std::to_string(i);
    p.sender = "Far";
    m.handlePacket(p);
  }
  int radio = 0;
  for (auto &row : m.pktLog)
    if (row.src == "radio") radio++;
  CHECK(radio == 8);
  CHECK(m.pktFromRadio == 8);
  CHECK(m.pktFromCore == 600);
  CHECK(m.pktLog.size() <= 500 + 120);
}

static void testSnapshotQueueKeepsLatest() {
  http::WsQueue q;
  std::string latest;
  for (int i = 0; i < 30; i++) {
    std::string state = std::string("{\"t\":\"state\",\"n\":") + std::to_string(i) + ",\"pad\":\"" + std::string(100000, 'x') + "\"}";
    q.push(0x1, state);
    latest = state;
    q.push(0x1, std::string("{\"t\":\"nodes\",\"n\":") + std::to_string(i) + ",\"pad\":\"" + std::string(100000, 'y') + "\"}");
    q.push(0x1, std::string("{\"t\":\"raw\",\"full\":false,\"i\":") + std::to_string(i) + "}");
  }
  CHECK(q.droppedSmall == 0);
  CHECK(q.replaced > 0);
  int small = 0, states = 0, nodes = 0;
  std::string lastState, lastNodes, first;
  http::WsQueue::Item it;
  while (q.pop(it)) {
    if (first.empty()) first = it.payload;
    if (it.payload.find("\"t\":\"state\"") != std::string::npos) {
      states++;
      lastState = it.payload;
    } else if (it.payload.find("\"t\":\"nodes\"") != std::string::npos) {
      nodes++;
      lastNodes = it.payload;
    } else small++;
  }
  CHECK(small == 30);
  CHECK(states == 1);
  CHECK(nodes == 1);
  CHECK(lastState == latest);
  CHECK(lastNodes.find("\"n\":29") != std::string::npos);
  CHECK(first.find("\"t\":\"raw\"") != std::string::npos);
}

static bool utf8Ok(const std::string &s) {
  const unsigned char *p = (const unsigned char *)s.data();
  size_t i = 0, n = s.size();
  while (i < n) {
    unsigned char c = p[i];
    size_t need = 1;
    if (c < 0x80) need = 1;
    else if ((c & 0xE0) == 0xC0) {
      if (c < 0xC2) return false;
      need = 2;
    } else if ((c & 0xF0) == 0xE0) need = 3;
    else if ((c & 0xF8) == 0xF0) {
      if (c > 0xF4) return false;
      need = 4;
    } else return false;
    if (i + need > n) return false;
    for (size_t k = 1; k < need; k++)
      if ((p[i + k] & 0xC0) != 0x80) return false;
    i += need;
  }
  return true;
}

static bool parseServerFrames(const std::string &bytes, std::vector<std::string> &payloads) {
  size_t i = 0;
  while (i < bytes.size()) {
    if (bytes.size() - i < 2) return false;
    unsigned char b0 = (unsigned char)bytes[i];
    unsigned char b1 = (unsigned char)bytes[i + 1];
    if ((b0 & 0x80) == 0) return false;
    if (b1 & 0x80) return false;
    uint64_t len = b1 & 0x7F;
    size_t hdr = 2;
    if (len == 126) {
      if (bytes.size() - i < 4) return false;
      len = ((unsigned char)bytes[i + 2] << 8) | (unsigned char)bytes[i + 3];
      hdr = 4;
    } else if (len == 127) {
      if (bytes.size() - i < 10) return false;
      len = 0;
      for (int k = 0; k < 8; k++) len = (len << 8) | (unsigned char)bytes[i + 2 + k];
      hdr = 10;
    }
    if (i + hdr + (size_t)len > bytes.size()) return false;
    std::string pl = bytes.substr(i + hdr, (size_t)len);
    if ((b0 & 0x0F) == 0x1 && !utf8Ok(pl)) return false;
    payloads.push_back(pl);
    i += hdr + (size_t)len;
  }
  return true;
}

static void testWsFrameSurvivesResync() {
  std::string text = "héllo ";
  while (text.size() < 400) text += "héllo ";
  http::WsOut out;
  out.enqueue(0x1, text);
  std::string wire;
  int budget = 5;  // cuts the 4-byte header and the first payload byte, mid-sequence if we dropped the tail
  out.pump([&](const char *p, size_t n) -> int {
    if (budget <= 0) return -1;
    size_t take = std::min(n, (size_t)budget);
    wire.append(p, take);
    budget -= (int)take;
    return (int)take;
  });
  CHECK(out.off > 0);
  CHECK(out.off < out.cur.size());
  size_t dropped = out.dropUnsentAndResync();
  CHECK(dropped == 0);  // the in-flight frame is kept; nothing else was queued
  CHECK(out.cur.size() > out.off);
  budget = 3;
  for (int spin = 0; spin < 10000 && (out.writing() || out.q.bytes() > 0); spin++) {
    budget = 3;
    out.pump([&](const char *p, size_t n) -> int {
      if (budget <= 0) return -1;
      size_t take = std::min(n, (size_t)budget);
      wire.append(p, take);
      budget -= (int)take;
      return (int)take;
    });
  }
  std::vector<std::string> frames;
  CHECK(parseServerFrames(wire, frames));
  CHECK(frames.size() == 2);
  CHECK(frames[0] == text);
  CHECK(frames[1] == "{\"t\":\"resync\"}");
  CHECK(utf8Ok(frames[0]));
  CHECK(utf8Ok(frames[1]));

  http::WsOut fresh;
  fresh.enqueue(0x1, text);
  fresh.dropUnsentAndResync();
  std::string only;
  fresh.pump([&](const char *p, size_t n) -> int {
    only.append(p, n);
    return (int)n;
  });
  frames.clear();
  CHECK(parseServerFrames(only, frames));
  CHECK(frames.size() == 1);
  CHECK(frames[0] == "{\"t\":\"resync\"}");
}

static void testPortRank() {
  CHECK(seriallink::portRank("/dev/meshtop") < seriallink::portRank("/dev/serial/by-id/usb-Other_device"));
  CHECK(seriallink::portRank("/dev/serial/by-id/usb-Silicon_Labs_CP2102_0001-if00-port0") <
        seriallink::portRank("/dev/ttyACM0"));
  CHECK(seriallink::portRank("/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0") <
        seriallink::portRank("/dev/ttyUSB0"));
  CHECK(seriallink::portRank("/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit-if00") <
        seriallink::portRank("/dev/serial/by-id/usb-Other_device"));
}

static void testFraming() {
  std::vector<uint8_t> payload = {0x16, 0x03};
  auto frame = encodeHostFrame(payload.data(), payload.size());
  CHECK(frame.size() == 5);
  CHECK(frame[0] == '<');
  CHECK(frame[1] == 2 && frame[2] == 0);
  std::vector<uint8_t> fromRadio = {'>', 2, 0, 0x0d, 0x09};
  fromRadio.insert(fromRadio.begin(), {'d', 'e', 'b', 'u', 'g', '\n'});
  SerialDecoder dec;
  std::vector<std::vector<uint8_t>> out;
  dec.feed(fromRadio.data(), fromRadio.size(), out);
  CHECK(out.size() == 1);
  CHECK(out[0].size() == 2 && out[0][0] == 0x0d);
  // a bogus length must not stall the next real frame
  std::vector<uint8_t> junk = {'>', 0xff, 0x7f};
  junk.push_back('>');
  junk.push_back(1);
  junk.push_back(0);
  junk.push_back(0x00);
  dec.reset();
  out.clear();
  dec.feed(junk.data(), junk.size(), out);
  CHECK(out.size() == 1 && out[0].size() == 1 && out[0][0] == 0x00);
}

static void testFakeRadio() {
  st::Companion radio;
  FakeRadio fake;
  radio.nowMs = [] { return (int64_t)1700000000000LL; };
  radio.clockValid = [] { return true; };
  radio.write = [&](const std::vector<uint8_t> &f) { fake.write(f); };
  auto drain = [&] {
    std::vector<uint8_t> fr;
    for (int pass = 0; pass < 6; pass++) {
      int g = 0;
      while (fake.take(fr) && g++ < 400) radio.frame(fr.data(), fr.size());
    }
  };
  fake.arm([] { return (int64_t)1700000000000LL; });
  radio.connected();
  drain();
  CHECK(radio.state == st::R_READY);
  CHECK(radio.contacts.size() >= 6);
  CHECK(radio.autoaddUnsupported);
  CHECK(!radio.autoaddKnown);
  CHECK(radio.maxContacts == 350);
  CHECK(radio.selfName == "Heltec-V4");
  CHECK(radio.channels.size() >= 3);
  CHECK(radio.sendText("c:0", "ping from the desk"));
  drain();
  st::Conv *c = radio.conv("c:0");
  CHECK(c && !c->msgs.empty());
}

static void testSerialHandshakeLeavesConnecting() {
  st::Companion radio;
  FakeRadio fake;
  fake.fwCode = 10;
  fake.fwVersion = "v1.19.0";
  fake.pathHashMode = 1;
  radio.nowMs = [] { return (int64_t)1700000000000LL; };
  radio.clockValid = [] { return true; };
  radio.write = [&](const std::vector<uint8_t> &f) { fake.write(f); };
  auto drain = [&] {
    std::vector<uint8_t> fr;
    for (int pass = 0; pass < 16; pass++) {
      int g = 0;
      while (fake.take(fr) && g++ < 400) radio.frame(fr.data(), fr.size());
    }
  };
  fake.arm([] { return (int64_t)1700000000000LL; });
  // The port is announced up and the handshake is queued, then a later
  // settings apply marks the radio Connecting again before the replies land.
  radio.connected();
  radio.setState(st::R_CONNECTING, "Opening /dev/serial/by-id/usb-Espressif_test-if00...");
  drain();
  CHECK(radio.state == st::R_READY);
  CHECK(radio.fwVersion == "v1.19.0");
  CHECK(radio.fwCode == 10);
  CHECK(radio.pathHashKnown);
  CHECK(radio.pathHashMode == 1);
  CHECK(radio.selfName == "Heltec-V4");
  CHECK(!radio.contacts.empty());
  CHECK(!radio.channels.empty());
  CHECK(radio.maxContacts == 350);
  CHECK(radio.autoaddKnown);
  CHECK(radio.autoaddHopsKnown);
  CHECK(radio.autoaddConfig == 0x1F);
  CHECK(radio.autoaddMaxHops == 2);
  radio.setContactPolicy(true, 0x02 | 0x04, true, 1);
  drain();
  CHECK(radio.manualAdd == 1);
  CHECK(radio.autoaddConfig == (0x01 | 0x02 | 0x04));
  CHECK(radio.autoaddMaxHops == 1);
  CHECK(fake.autoaddConfig == radio.autoaddConfig);
  CHECK(fake.autoaddMaxHops == 1);
  CHECK(radio.discovered.size() == 1);
  CHECK(radio.discovered[0].name == "Lakeshore Sensor");
  CHECK(radio.discovered[0].type == 4);
  std::string ridge;
  for (auto &c : radio.contacts)
    if (c.name.str() == "Ridge-RPT") ridge = c.key.str();
  CHECK(!ridge.empty());
  radio.noteAdvert(ridge, "Ridge-RPT", 2, true, 41.9, -87.7, nullptr, 0);
  CHECK(radio.discovered.size() == 1);
  std::string heard = radio.discovered[0].key;
  std::vector<uint8_t> added;
  radio.write = [&](const std::vector<uint8_t> &f) { added = f; };
  radio.addDiscovered(heard);
  CHECK(!added.empty() && added[0] == 9);
  uint8_t ok[] = {0};
  radio.frame(ok, 1);
  CHECK(radio.discovered.empty());
  std::string full;
  radio.onResult = [&](bool, const std::string &t) { full = t; };
  uint8_t pushFull[] = {0x90};
  radio.frame(pushFull, 1);
  CHECK(full.find("full") != std::string::npos);
  CHECK(full.find("350") != std::string::npos);
  CHECK(full.find("Overwrite oldest") != std::string::npos);
}

static void testPathHashMode() {
  st::Companion radio;
  FakeRadio fake;
  std::vector<std::vector<uint8_t>> sent;
  radio.nowMs = [] { return (int64_t)1700000000000LL; };
  radio.clockValid = [] { return true; };
  radio.write = [&](const std::vector<uint8_t> &f) {
    sent.push_back(f);
    fake.write(f);
  };
  auto drain = [&] {
    std::vector<uint8_t> fr;
    for (int pass = 0; pass < 8; pass++) {
      int g = 0;
      while (fake.take(fr) && g++ < 400) radio.frame(fr.data(), fr.size());
    }
  };
  auto saw = [&](size_t from, uint8_t cmd) {
    for (size_t i = from; i < sent.size(); i++)
      if (!sent[i].empty() && sent[i][0] == cmd) return true;
    return false;
  };
  fake.arm([] { return (int64_t)1700000000000LL; });
  radio.connected();
  drain();
  CHECK(radio.state == st::R_READY);
  CHECK(radio.fwCode == 9);
  CHECK(!radio.pathHashKnown);
  CHECK(radio.pathHashMode == -1);
  size_t at = sent.size();
  radio.setPathHashBytes(2);
  drain();
  CHECK(!saw(at, 61));
  CHECK(!radio.pathHashKnown);

  fake.fwCode = 10;
  fake.fwVersion = "v1.14.0";
  fake.pathHashMode = 0;
  radio.requestDeviceInfo();
  drain();
  CHECK(radio.pathHashKnown);
  CHECK(radio.fwCode == 10);
  CHECK(radio.fwVersion == "v1.14.0");
  CHECK(radio.pathHashMode == 0);

  at = sent.size();
  radio.setPathHashBytes(2);
  drain();
  bool framed = false;
  for (size_t i = at; i < sent.size(); i++) {
    const auto &f = sent[i];
    if (f.size() == 3 && f[0] == 61 && f[1] == 0 && f[2] == 1) framed = true;
  }
  CHECK(framed);
  CHECK(fake.pathHashMode == 1);
  CHECK(radio.pathHashMode == 1);

  fake.rejectPathHash = true;
  radio.setPathHashBytes(3);
  drain();
  CHECK(fake.pathHashMode == 1);
  CHECK(radio.pathHashMode == 1);

  fake.rejectPathHash = false;
  radio.setPathHashBytes(3);
  drain();
  CHECK(fake.pathHashMode == 2);
  CHECK(radio.pathHashMode == 2);
  radio.setPathHashBytes(4);
  CHECK(radio.pathHashMode == 2);
}

static void testPrivacyGate() {
  CHECK(coreScopeBlocked(false, false));
  CHECK(coreScopeBlocked(true, true));
  CHECK(!coreScopeBlocked(true, false));
  corescope::Config c;
  c.use = false;
  c.demo = false;
  c.server = "https://corescope.example.invalid";
  c.area = "41.88, -87.63";
  corescope::configure(c);
  corescope::start();
  corescope::requestChannels();
  corescope::requestHistory("Public", "Public");
  corescope::requestSearch("ridge");
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  auto n = corescope::counters();
  CHECK(n.connects == 0);
  CHECK(n.refused >= 1);
  corescope::stop();
}

static std::string httpGet(const std::string &host, int port, const std::string &path, const std::string &extra = "") {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
  if (connect(fd, (sockaddr *)&addr, sizeof addr) != 0) {
    ::close(fd);
    return "";
  }
  std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n" + extra + "\r\n";
  send(fd, req.data(), req.size(), MSG_NOSIGNAL);
  std::string raw;
  char buf[4096];
  for (;;) {
    ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n <= 0) break;
    raw.append(buf, buf + n);
  }
  ::close(fd);
  auto p = raw.find("\r\n\r\n");
  return p == std::string::npos ? raw : raw.substr(p + 4);
}

static void testSerialPty() {
  int master = -1, slave = -1;
  CHECK(openpty(&master, &slave, nullptr, nullptr, nullptr) == 0);
  char name[128] = {};
  CHECK(ttyname_r(slave, name, sizeof name) == 0);
  seriallink::configure(true, name);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::vector<uint8_t> radio = {'>', 2, 0, 0x0d, 0x09};
  CHECK(::write(master, radio.data(), radio.size()) == (ssize_t)radio.size());
  bool got = false;
  for (int i = 0; i < 20 && !got; i++) {
    seriallink::Event e;
    while (seriallink::poll(e))
      if (e.type == seriallink::Event::FRAME && e.data.size() == 2 && e.data[0] == 0x0d) got = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  CHECK(got);
  seriallink::write({0x16, 0x03});
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  uint8_t buf[32];
  ssize_t n = ::read(master, buf, sizeof buf);
  CHECK(n >= 5);
  CHECK(buf[0] == '<' && buf[1] == 2 && buf[3] == 0x16);
  seriallink::configure(false, "");
  ::close(master);
  ::close(slave);
}

static int dialLocal(int port) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (connect(fd, (sockaddr *)&addr, sizeof addr) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

static bool wsHandshake(int fd, int port, std::string &leftover) {
  std::string req = "GET /ws HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                    "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nOrigin: http://127.0.0.1:" + std::to_string(port) +
                    "\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
  if (::send(fd, req.data(), req.size(), MSG_NOSIGNAL) != (ssize_t)req.size()) return false;
  std::string buf;
  char tmp[4096];
  while (buf.find("\r\n\r\n") == std::string::npos) {
    pollfd p{fd, POLLIN, 0};
    if (poll(&p, 1, 2000) <= 0) return false;
    ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
    if (n <= 0) return false;
    buf.append(tmp, tmp + n);
  }
  auto hdr = buf.find("\r\n\r\n");
  leftover = buf.substr(hdr + 4);
  return buf.find(" 101 ") != std::string::npos;
}

static void wsSendText(int fd, const std::string &payload) {
  uint8_t mask[4] = {9, 8, 7, 6};
  std::string fr;
  fr.push_back((char)0x81);
  if (payload.size() < 126) fr.push_back((char)(0x80 | payload.size()));
  else {
    fr.push_back((char)(0x80 | 126));
    fr.push_back((char)((payload.size() >> 8) & 0xFF));
    fr.push_back((char)(payload.size() & 0xFF));
  }
  fr.append((char *)mask, 4);
  for (size_t i = 0; i < payload.size(); i++) fr.push_back((char)(payload[i] ^ mask[i & 3]));
  ::send(fd, fr.data(), fr.size(), MSG_NOSIGNAL);
}

// Reads one text frame, skipping pings. A client that never reads must not be required for this to succeed.
static bool wsNextText(int fd, std::string &acc, std::string &out, int timeoutMs) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (;;) {
    while (acc.size() >= 2) {
      const uint8_t *d = (const uint8_t *)acc.data();
      uint8_t op = d[0] & 0x0F;
      uint64_t len = d[1] & 0x7F;
      size_t hdr = 2;
      if (len == 126) {
        if (acc.size() < 4) break;
        len = ((uint64_t)d[2] << 8) | d[3];
        hdr = 4;
      } else if (len == 127) {
        if (acc.size() < 10) break;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | d[2 + i];
        hdr = 10;
      }
      if (acc.size() < hdr + len) break;
      std::string pl = acc.substr(hdr, (size_t)len);
      acc.erase(0, hdr + (size_t)len);
      if (op == 0x8) return false;
      if (op == 0x1) {
        out = std::move(pl);
        return true;
      }
    }
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) return false;
    pollfd p{fd, POLLIN, 0};
    if (poll(&p, 1, (int)std::min<int64_t>(left, 200)) <= 0) continue;
    char tmp[8192];
    ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
    if (n <= 0) return false;
    acc.append(tmp, tmp + n);
  }
}

// A socket that never reads used to block the app thread inside send(), so nobody got another push until refresh.
static void testLivePush(int port) {
  int stuck = dialLocal(port);
  CHECK(stuck >= 0);
  std::string discarded;
  CHECK(wsHandshake(stuck, port, discarded));
  int live = dialLocal(port);
  CHECK(live >= 0);
  std::string acc, msg;
  CHECK(wsHandshake(live, port, acc));
  std::string dbg = httpGet("127.0.0.1", port, "/api/debug");
  Json dj;
  CHECK(Json::parse(dbg, dj));
  CHECK(dj.intv("wsClients", 0) >= 1);
  CHECK(dj.intv("wsConnects", 0) >= 1);
  long long first = 0, second = 0;
  bool traceMin = false, tracePts = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (std::chrono::steady_clock::now() < deadline && (second == 0 || second == first)) {
    if (!wsNextText(live, acc, msg, 1000)) break;
    Json j;
    if (!Json::parse(msg, j) || j.strv("t") != "state") continue;
    long long now = j.find("now") ? j.find("now")->i : 0;
    if (!first) first = now;
    else if (now != first) second = now;
    if (const Json *s = j.find("settings"))
      if (const Json *tm = s->find("traceMin")) traceMin = tm->i == 10;
    if (j.strv("t") == "feed") {
      if (const Json *items = j.find("items"))
        for (auto &r : items->a)
          if (const Json *pts = r.find("pts"); pts && pts->a.size() >= 2) tracePts = true;
    }
    if (const Json *feed = j.find("feed"))
      for (auto &r : feed->a)
        if (const Json *pts = r.find("pts"); pts && pts->a.size() >= 2) tracePts = true;
  }
  if (!tracePts) {
    Json http;
    if (Json::parse(httpGet("127.0.0.1", port, "/api/state"), http))
      if (const Json *feed = http.find("feed"))
        for (auto &r : feed->a)
          if (const Json *pts = r.find("pts"); pts && pts->a.size() >= 2) tracePts = true;
  }
  CHECK(first > 0);
  CHECK(second > first);
  CHECK(traceMin);
  CHECK(tracePts);
  wsSendText(live, "{\"op\":\"filter\",\"group\":\"ADVERT\",\"on\":false}");
  bool advertOff = false;
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline && !advertOff) {
    if (!wsNextText(live, acc, msg, 500)) break;
    Json j;
    if (!Json::parse(msg, j) || j.strv("t") != "state") continue;
    const Json *g = j.find("groups");
    if (g && !g->a.empty() && g->a[0].isBool() && !g->a[0].b) advertOff = true;
    long long now = j.find("now") ? j.find("now")->i : 0;
    if (now > second) second = now;
  }
  CHECK(advertOff);
  long long third = second;
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (std::chrono::steady_clock::now() < deadline && third <= second) {
    if (!wsNextText(live, acc, msg, 500)) continue;
    Json j;
    if (!Json::parse(msg, j) || j.strv("t") != "state") continue;
    long long now = j.find("now") ? j.find("now")->i : 0;
    if (now > second) third = now;
  }
  CHECK(third > second);
  ::close(live);
  ::close(stuck);
}

static bool stateSoon(int fd, std::string &acc, const std::function<bool(const Json &)> &pred, int ms) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  std::string msg;
  while (std::chrono::steady_clock::now() < deadline) {
    int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left < 50) left = 50;
    if (!wsNextText(fd, acc, msg, std::min(left, 800))) continue;
    Json j;
    if (!Json::parse(msg, j) || j.strv("t") != "state") continue;
    if (pred(j)) return true;
  }
  return false;
}

// The fake companion acks the same frames a Heltec answers. The browser is not required.
static void testRadioDesk(int port) {
  int fd = dialLocal(port);
  CHECK(fd >= 0);
  std::string acc;
  CHECK(wsHandshake(fd, port, acc));
  wsSendText(fd, "{\"op\":\"setname\",\"name\":\"Desk Radio\"}");
  CHECK(stateSoon(fd, acc, [](const Json &j) {
    const Json *r = j.find("radio");
    return r && r->strv("selfName") == "Desk Radio";
  }, 3000));
  wsSendText(fd, "{\"op\":\"setradio\",\"freq\":910.525,\"bw\":62.5,\"sf\":7,\"cr\":5}");
  CHECK(stateSoon(fd, acc, [](const Json &j) {
    const Json *r = j.find("radio");
    return r && std::fabs(r->numv("freq", 0) - 910.525) < 0.01 && r->intv("sf", 0) == 7;
  }, 3000));
  wsSendText(fd, "{\"op\":\"location\",\"share\":true,\"lat\":43.6,\"lon\":-116.2}");
  CHECK(stateSoon(fd, acc, [](const Json &j) {
    const Json *r = j.find("radio");
    return r && r->intv("locPolicy", 0) == 1 && std::fabs(r->numv("lat", 0) - 43.6) < 0.01;
  }, 3000));
  wsSendText(fd, "{\"op\":\"clock\"}");
  wsSendText(fd, "{\"op\":\"advert\",\"flood\":false}");
  wsSendText(fd, "{\"op\":\"channel\",\"action\":\"hashtag\",\"name\":\"#idaho\"}");
  CHECK(stateSoon(fd, acc, [](const Json &j) {
    const Json *r = j.find("radio");
    if (!r) return false;
    const Json *ch = r->find("channels");
    if (!ch) return false;
    for (auto &c : ch->a)
      if (c.strv("name") == "#idaho") return true;
    return false;
  }, 3000));
  wsSendText(fd, "{\"op\":\"send\",\"conv\":\"c:0\",\"text\":\"from the desk\"}");
  bool sent = false;
  auto sentBy = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < sentBy && !sent) {
    Json j;
    if (!Json::parse(httpGet("127.0.0.1", port, "/api/state"), j)) continue;
    const Json *r = j.find("radio");
    const Json *cv = r ? r->find("convs") : nullptr;
    if (!cv) continue;
    for (auto &c : cv->a) {
      if (c.strv("id") != "c:0") continue;
      const Json *msgs = c.find("msgs");
      if (!msgs) continue;
      for (auto &m : msgs->a)
        if (m.strv("text") == "from the desk" && m.boolv("mine", false)) sent = true;
    }
    if (!sent) ::usleep(100000);
  }
  CHECK(sent);
  ::close(fd);
}

static void testClearTraces(int port) {
  int fd = dialLocal(port);
  CHECK(fd >= 0);
  std::string acc, msg;
  CHECK(wsHandshake(fd, port, acc));
  bool hadPts = false;
  auto warmup = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < warmup && !hadPts) {
    Json j;
    if (Json::parse(httpGet("127.0.0.1", port, "/api/state"), j))
      if (const Json *feed = j.find("feed"))
        for (auto &r : feed->a)
          if (const Json *pts = r.find("pts"); pts && pts->a.size() >= 2) hadPts = true;
    if (!hadPts) ::usleep(100000);
  }
  CHECK(hadPts);
  wsSendText(fd, "{\"op\":\"clearTraces\"}");
  long long cut = 0;
  bool cleared = false;
  auto clearBy = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::chrono::steady_clock::now() < clearBy && !cleared) {
    Json j;
    if (!Json::parse(httpGet("127.0.0.1", port, "/api/state"), j)) continue;
    cut = j.find("traceClearAt") ? j.find("traceClearAt")->i : 0;
    if (cut <= 0) { ::usleep(100000); continue; }
    bool old = false;
    if (const Json *feed = j.find("feed"))
      for (auto &r : feed->a) {
        const Json *pts = r.find("pts");
        if (r.find("ts") && r.find("ts")->i <= cut && pts && pts->a.size() >= 2) old = true;
      }
    if (!old) cleared = true;
    else ::usleep(100000);
  }
  CHECK(cleared);
  bool newer = false;
  auto newerBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < newerBy && !newer) {
    Json j;
    if (Json::parse(httpGet("127.0.0.1", port, "/api/state"), j))
      if (const Json *feed = j.find("feed"))
        for (auto &r : feed->a) {
          const Json *pts = r.find("pts");
          if (r.find("ts") && r.find("ts")->i > cut && pts && pts->a.size() >= 2) newer = true;
        }
    if (!newer) {
      if (!wsNextText(fd, acc, msg, 200)) continue;
      Json w;
      if (!Json::parse(msg, w) || w.strv("t") != "feed") continue;
      if (const Json *items = w.find("items"))
        for (auto &r : items->a) {
          const Json *pts = r.find("pts");
          if (r.find("ts") && r.find("ts")->i > cut && pts && pts->a.size() >= 2) newer = true;
        }
    }
  }
  CHECK(newer);
  ::close(fd);
}

static void testDemoHttp() {
  app::Options opt;
  opt.dataDir = "/tmp/meshtop-pi-test-" + std::to_string(getpid());
  opt.listen = "127.0.0.1";
  opt.port = 0;
  opt.demo = true;
  // make -C pi runs with cwd = pi/. A GitHub checkout is not /workspace.
  if (access("web/index.html", R_OK) == 0) opt.webRoot = "web";
  else if (access("pi/web/index.html", R_OK) == 0) opt.webRoot = "pi/web";
  std::thread t([&] { app::run(opt); });
  for (int i = 0; i < 50 && app::boundPort() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
  int port = app::boundPort();
  CHECK(port > 0);
  std::string body;
  for (int i = 0; i < 30; i++) {
    body = httpGet("127.0.0.1", port, "/api/state");
    if (body.find("\"conn\":\"demo\"") != std::string::npos && body.find("Heltec-V4") != std::string::npos && body.find("Ridge-RPT") != std::string::npos)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  CHECK(body.find("\"conn\":\"demo\"") != std::string::npos);
  CHECK(body.find("Heltec-V4") != std::string::npos);
  CHECK(body.find("Ridge-RPT") != std::string::npos);
  CHECK(body.find("Public") != std::string::npos);
  CHECK(body.find("\"source\":\"both\"") != std::string::npos);
  std::string page = httpGet("127.0.0.1", port, "/");
  if (page.find("MESHtop") == std::string::npos) std::cerr << "index page was: " << page.substr(0, 180) << "\n";
  CHECK(page.find("MESHtop") != std::string::npos);
  CHECK(page.find("Chats") != std::string::npos);
  CHECK(page.find("cspull") != std::string::npos);
  CHECK(body.find("\"traceMin\":10") != std::string::npos);
  bool drew = false;
  for (int i = 0; i < 25 && !drew; i++) {
    std::string b = httpGet("127.0.0.1", port, "/api/state");
    Json j;
    if (Json::parse(b, j) && j.intv("linesDrawn", 0) >= 1 && j.intv("linesSeen", 0) >= 1) drew = true;
    else std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  CHECK(drew);
  {
    std::string b = httpGet("127.0.0.1", port, "/api/state");
    Json j;
    CHECK(Json::parse(b, j));
    const Json *pk = j.find("packets");
    const Json *raw = j.find("raw");
    CHECK(pk && pk->isArr() && !pk->a.empty());
    CHECK(raw && raw->isArr() && raw->a.size() == pk->a.size());
    CHECK(j.intv("pktLogged", 0) >= 1);
    CHECK(j.intv("linesSeen", 0) >= 1);
    CHECK(pk->a.back().strv("src") == "demo");
    CHECK(!pk->a.back().strv("type").empty());
    CHECK(pk->a.back().intv("seq", 0) >= 1);
    CHECK(j.boolv("packetsFull", false));
    long long firstSeq = pk->a.front().find("seq") ? pk->a.front().find("seq")->i : 0;
    long long maxSeq = 0;
    for (auto &e : pk->a)
      if (e.find("seq") && e.find("seq")->i > maxSeq) maxSeq = e.find("seq")->i;
    CHECK(firstSeq >= 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::string again = httpGet("127.0.0.1", port, "/api/state");
    Json j2;
    CHECK(Json::parse(again, j2));
    const Json *pk2 = j2.find("packets");
    CHECK(pk2 && pk2->isArr() && pk2->a.size() >= pk->a.size());
    bool kept = false;
    for (auto &e : pk2->a)
      if (e.find("seq") && e.find("seq")->i == firstSeq) kept = true;
    CHECK(kept);
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    CHECK(connect(fd, (sockaddr *)&addr, sizeof addr) == 0);
    std::string cmd = "{\"op\":\"clearRaw\"}";
    std::string req = "POST /api/cmd HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nX-MESHtop: 1\r\nConnection: close\r\nContent-Length: " +
                      std::to_string(cmd.size()) + "\r\n\r\n" + cmd;
    send(fd, req.data(), req.size(), MSG_NOSIGNAL);
    char buf[512];
    recv(fd, buf, sizeof buf, 0);
    ::close(fd);
    bool cleared = false;
    long long cut = 0;
    for (int i = 0; i < 20 && !cleared; i++) {
      std::string b2 = httpGet("127.0.0.1", port, "/api/state");
      Json c;
      if (!Json::parse(b2, c)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        continue;
      }
      cut = c.find("pktClearAt") ? c.find("pktClearAt")->i : 0;
      if (cut <= 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        continue;
      }
      cleared = true;
      if (const Json *rows = c.find("packets"))
        for (auto &e : rows->a) {
          long long ts = e.find("ts") ? e.find("ts")->i : 0;
          if (ts && ts <= cut) cleared = false;
        }
      if (!cleared) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(cleared);
    CHECK(cut > 0);
  }
  testRadioDesk(port);
  testLivePush(port);
  testClearTraces(port);
  {
    int cfd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in caddr{};
    caddr.sin_family = AF_INET;
    caddr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &caddr.sin_addr);
    CHECK(connect(cfd, (sockaddr *)&caddr, sizeof caddr) == 0);
    std::string cmd = "{\"op\":\"clearNodes\"}";
    std::string req = "POST /api/cmd HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nX-MESHtop: 1\r\nConnection: close\r\nContent-Length: " +
                      std::to_string(cmd.size()) + "\r\n\r\n" + cmd;
    send(cfd, req.data(), req.size(), MSG_NOSIGNAL);
    std::string raw;
    char buf[1024];
    for (;;) {
      ssize_t n = recv(cfd, buf, sizeof buf, 0);
      if (n <= 0) break;
      raw.append(buf, buf + n);
    }
    ::close(cfd);
    CHECK(raw.find("\"ok\":true") != std::string::npos);
    std::string stBody = httpGet("127.0.0.1", port, "/api/state");
    std::string ndBody = httpGet("127.0.0.1", port, "/api/nodes");
    Json stj, ndj;
    CHECK(Json::parse(stBody, stj));
    CHECK(Json::parse(ndBody, ndj));
    long long cut = stj.find("nodeClearAt") ? stj.find("nodeClearAt")->i : 0;
    CHECK(cut > 0);
    CHECK(ndj.find("nodeClearAt") && ndj.find("nodeClearAt")->i == cut);
    if (const Json *arr = ndj.find("nodes"))
      for (auto &e : arr->a) {
        long long last = e.isArr() && e.a.size() > 5 && e.a[5].isNum() ? (e.a[5].isInt ? e.a[5].i : (long long)e.a[5].n) : 0;
        CHECK(last > cut);
      }
    std::ifstream saved(opt.dataDir + "/settings.json");
    std::string file((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
    CHECK(file.find("\"nodeClearAt\":" + std::to_string(cut)) != std::string::npos);
  }
  // switch to radio only and confirm the published source
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  CHECK(connect(fd, (sockaddr *)&addr, sizeof addr) == 0);
  std::string cmd = "{\"op\":\"source\",\"mode\":\"radio\"}";
  std::string req = "POST /api/cmd HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nX-MESHtop: 1\r\nConnection: close\r\nContent-Length: " +
                    std::to_string(cmd.size()) + "\r\n\r\n" + cmd;
  send(fd, req.data(), req.size(), MSG_NOSIGNAL);
  char buf[1024];
  recv(fd, buf, sizeof buf, 0);
  ::close(fd);
  std::string after;
  for (int i = 0; i < 20; i++) {
    after = httpGet("127.0.0.1", port, "/api/state");
    if (after.find("\"source\":\"radio\"") != std::string::npos) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  CHECK(after.find("\"source\":\"radio\"") != std::string::npos);
  Json st;
  CHECK(Json::parse(after, st));
  bool sawPublic = false, sawDesk = false, sawMsg = false;
  if (const Json *chs = st.find("channels"))
    for (auto &c : chs->a) {
      if (c.strv("name") == "Public" && c.intv("idx", -1) == 0) sawPublic = true;
      if (c.strv("name") == "Desk Crew") sawDesk = true;
    }
  if (const Json *hist = st.find("histories"))
    if (const Json *pub = hist->find("public"))
      for (auto &m : pub->a)
        if (m.strv("text").find("Good signal") != std::string::npos) sawMsg = true;
  CHECK(sawPublic);
  CHECK(sawDesk);
  CHECK(sawMsg);
  auto n = corescope::counters();
  CHECK(n.connects == 0);
  {
    int fd = dialLocal(port);
    CHECK(fd >= 0);
    std::string cmd = "{\"op\":\"bench\",\"nodes\":4000,\"packets\":500}";
    std::string req = "POST /api/cmd HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nX-MESHtop: 1\r\nConnection: close\r\nContent-Length: " +
                      std::to_string(cmd.size()) + "\r\n\r\n" + cmd;
    send(fd, req.data(), req.size(), MSG_NOSIGNAL);
    char buf[256];
    while (recv(fd, buf, sizeof buf, 0) > 0) {}
    ::close(fd);
    bool big = false;
    for (int i = 0; i < 50 && !big; i++) {
      std::string b = httpGet("127.0.0.1", port, "/api/state");
      Json j;
      if (Json::parse(b, j) && j.intv("nodesKnown", 0) >= 4000) big = true;
      else std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(big);
    std::atomic<int> frames{0};
    std::atomic<int> dead{0};
    auto reader = [&] {
      int cfd = dialLocal(port);
      if (cfd < 0) { dead++; return; }
      std::string acc;
      if (!wsHandshake(cfd, port, acc)) { dead++; ::close(cfd); return; }
      auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while (std::chrono::steady_clock::now() < end) {
        pollfd p{cfd, POLLIN, 0};
        int pr = poll(&p, 1, 500);
        if (pr < 0) { dead++; break; }
        if (pr == 0) continue;
        char tmp[8192];
        ssize_t nread = ::recv(cfd, tmp, sizeof tmp, 0);
        if (nread <= 0) { dead++; break; }
        frames++;
      }
      ::close(cfd);
    };
    auto quiet = [&] {
      int cfd = dialLocal(port);
      if (cfd < 0) { dead++; return; }
      std::string acc;
      if (!wsHandshake(cfd, port, acc)) { dead++; ::close(cfd); return; }
      std::this_thread::sleep_for(std::chrono::seconds(30));
      pollfd p{cfd, POLLIN, 0};
      poll(&p, 1, 0);
      if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) dead++;
      ::close(cfd);
    };
    std::thread a(reader), b(reader), c(quiet);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::string dbg = httpGet("127.0.0.1", port, "/api/debug");
    Json dj;
    CHECK(Json::parse(dbg, dj));
    CHECK(dj.intv("wsClients", 0) >= 3);
    a.join();
    b.join();
    c.join();
    CHECK(dead.load() == 0);
    CHECK(frames.load() > 0);
  }
  app::requestStop();
  t.join();
}

static void testFloodScope() {
  st::Companion radio;
  FakeRadio fake;
  fake.fwCode = 12;
  fake.fwVersion = "v1.15.0";
  std::vector<std::vector<uint8_t>> sent;
  radio.nowMs = [] { return (int64_t)1700000000000LL; };
  radio.clockValid = [] { return true; };
  radio.write = [&](const std::vector<uint8_t> &f) {
    sent.push_back(f);
    fake.write(f);
  };
  auto drain = [&] {
    std::vector<uint8_t> fr;
    for (int pass = 0; pass < 8; pass++) {
      int g = 0;
      while (fake.take(fr) && g++ < 400) radio.frame(fr.data(), fr.size());
    }
  };
  fake.arm([] { return (int64_t)1700000000000LL; });
  radio.connected();
  drain();
  CHECK(radio.fwCode == 12);
  uint8_t key[16];
  st::hashtagKey("#ut", key);
  radio.setFloodDefault(1, nullptr, false);
  radio.setChannelScope("Public", 2, key, true);
  size_t at = sent.size();
  CHECK(radio.sendText("c:0", std::string(160, 'a')));
  drain();
  bool sawKey = false, sawSend = false, keyBeforeSend = false;
  for (size_t i = at; i < sent.size(); i++) {
    const auto &f = sent[i];
    if (f.size() == 18 && f[0] == 54 && f[1] == 0 && memcmp(f.data() + 2, key, 16) == 0) {
      sawKey = true;
      for (size_t j = i + 1; j < sent.size(); j++)
        if (!sent[j].empty() && sent[j][0] == 3) keyBeforeSend = true;
    }
    if (!f.empty() && f[0] == 3) sawSend = true;
  }
  CHECK(sawKey);
  CHECK(sawSend);
  CHECK(keyBeforeSend);
  st::Conv *pub = radio.conv("c:0");
  CHECK(pub && !pub->msgs.empty() && pub->msgs.back().text.size() == 140);
  CHECK(radio.setDeviceFloodScope("ut", key, true));
  drain();
  CHECK(fake.defaultScopeSet);
  CHECK(fake.defaultScopeName == "ut");
  CHECK(memcmp(fake.defaultScopeKey, key, 16) == 0);
  at = sent.size();
  radio.setChannelScope("Public", 3, nullptr, false);
  CHECK(radio.sendText("c:0", "unscoped"));
  drain();
  bool forced = false;
  for (size_t i = at; i < sent.size(); i++) {
    const auto &f = sent[i];
    if (f.size() == 2 && f[0] == 54 && f[1] == 1) forced = true;
  }
  CHECK(forced);
  radio.fwCode = 7;
  at = sent.size();
  radio.setChannelScope("Public", 2, key, true);
  CHECK(radio.sendText("c:0", "old firmware"));
  drain();
  bool leaked = false;
  for (size_t i = at; i < sent.size(); i++)
    if (!sent[i].empty() && sent[i][0] == 54) leaked = true;
  CHECK(!leaked);
}

int main() {
  testPathLines();
  testJson();
  testWeather();
  testClearNodesClock();
  testPathEndpointsAfterClear();
  testRadioHopRange();
  testCoreScopeOriginatorOnly();
  testResolvedPathsDraw();
  testFarPrefixNotHeard();
  testRadioPathKeepsDistantOrigin();
  testCoreScopePathNotRadio();
  testPacketPathRecordsHops();
  testTwoBytePathKeepsLastHop();
  testCompanionRxListed();
  testRadioLogSurvivesFlood();
  testSnapshotQueueKeepsLatest();
  testWsFrameSurvivesResync();
  testPortRank();
  testFraming();
  testFakeRadio();
  testSerialHandshakeLeavesConnecting();
  testPathHashMode();
  testFloodScope();
  testPrivacyGate();
  testSerialPty();
  testDemoHttp();
  if (fails) {
    std::cerr << fails << " checks failed\n";
    return 1;
  }
  std::cout << "meshtop-pi tests OK\n";
  return 0;
}
