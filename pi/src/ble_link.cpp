#include "ble_link.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <poll.h>
#include <thread>

namespace blelink {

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

static std::mutex cfgMu;
static bool enabled = false;
static uint32_t pin = 123456;
static std::string nameFilter, savedAddr;
static std::atomic<bool> forgetReq{false};
static std::atomic<bool> run{false};
static std::thread worker;

static std::mutex wqMu;
static std::deque<std::vector<uint8_t>> wq;
void write(const std::vector<uint8_t> &frame) {
  std::lock_guard<std::mutex> g(wqMu);
  if (wq.size() < 64) wq.push_back(frame);
}
void forget() { forgetReq = true; }

static std::string lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

#if MESHTOP_HAVE_DBUS

#include <dbus/dbus.h>

#include <poll.h>
#include <unistd.h>

static const char *NUS = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
static const char *NUS_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
static const char *NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
static const char *AGENT = "/org/meshtop/agent";

static std::atomic<uint32_t> pinAtom{123456};
static std::string txPath, rxPath;

static const char *AGENT_XML =
    "<node>"
    "<interface name=\"org.bluez.Agent1\">"
    "<method name=\"Release\"/>"
    "<method name=\"RequestPinCode\"><arg name=\"device\" type=\"o\" direction=\"in\"/>"
    "<arg name=\"pincode\" type=\"s\" direction=\"out\"/></method>"
    "<method name=\"DisplayPinCode\"><arg name=\"device\" type=\"o\" direction=\"in\"/>"
    "<arg name=\"pincode\" type=\"s\" direction=\"in\"/></method>"
    "<method name=\"RequestPasskey\"><arg name=\"device\" type=\"o\" direction=\"in\"/>"
    "<arg name=\"passkey\" type=\"u\" direction=\"out\"/></method>"
    "<method name=\"DisplayPasskey\"><arg name=\"device\" type=\"o\" direction=\"in\"/>"
    "<arg name=\"passkey\" type=\"u\" direction=\"in\"/><arg name=\"entered\" type=\"q\" direction=\"in\"/></method>"
    "<method name=\"RequestConfirmation\"><arg name=\"device\" type=\"o\" direction=\"in\"/>"
    "<arg name=\"passkey\" type=\"u\" direction=\"in\"/></method>"
    "<method name=\"RequestAuthorization\"><arg name=\"device\" type=\"o\" direction=\"in\"/></method>"
    "<method name=\"AuthorizeService\"><arg name=\"device\" type=\"o\" direction=\"in\"/>"
    "<arg name=\"uuid\" type=\"s\" direction=\"in\"/></method>"
    "<method name=\"Cancel\"/>"
    "</interface>"
    "<interface name=\"org.freedesktop.DBus.Introspectable\">"
    "<method name=\"Introspect\"><arg name=\"xml\" type=\"s\" direction=\"out\"/></method>"
    "</interface></node>";

static std::string agentDevice(DBusMessage *msg) {
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return "";
  if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_OBJECT_PATH) return "";
  const char *p = "";
  dbus_message_iter_get_basic(&it, &p);
  return p ? p : "";
}
static bool replySend(DBusConnection *c, DBusMessage *r) {
  dbus_bool_t ok = r && dbus_connection_send(c, r, nullptr);
  if (r) dbus_message_unref(r);
  if (ok) dbus_connection_flush(c);
  return ok;
}

static DBusHandlerResult agentMsg(DBusConnection *c, DBusMessage *msg, void *) {
  const char *iface = dbus_message_get_interface(msg);
  const char *member = dbus_message_get_member(msg);
  if (!member) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  if (std::strcmp(member, "Introspect") == 0) {
    DBusMessage *r = dbus_message_new_method_return(msg);
    const char *xml = AGENT_XML;
    dbus_message_append_args(r, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
    replySend(c, r);
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  if (!iface || std::strcmp(iface, "org.bluez.Agent1") != 0) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  std::fprintf(stderr, "[ble] agent %s %s\n", member, agentDevice(msg).c_str());
  if (std::strcmp(member, "RequestPasskey") == 0) {
    // MeshCore's companion uses a static passkey and MITM. BlueZ asks the KeyboardOnly agent for a uint32.
    uint32_t p = pinAtom.load();
    DBusMessage *r = dbus_message_new_method_return(msg);
    dbus_message_append_args(r, DBUS_TYPE_UINT32, &p, DBUS_TYPE_INVALID);
    bool ok = replySend(c, r);
    std::fprintf(stderr, "[ble] agent RequestPasskey reply uint32 %s\n", ok ? "sent" : "FAILED");
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  if (std::strcmp(member, "RequestPinCode") == 0) {
    std::string ps = std::to_string(pinAtom.load());
    const char *s = ps.c_str();
    DBusMessage *r = dbus_message_new_method_return(msg);
    dbus_message_append_args(r, DBUS_TYPE_STRING, &s, DBUS_TYPE_INVALID);
    bool ok = replySend(c, r);
    std::fprintf(stderr, "[ble] agent RequestPinCode reply string %s\n", ok ? "sent" : "FAILED");
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  if (std::strcmp(member, "RequestConfirmation") == 0 || std::strcmp(member, "RequestAuthorization") == 0 ||
      std::strcmp(member, "AuthorizeService") == 0 || std::strcmp(member, "Cancel") == 0 || std::strcmp(member, "Release") == 0 ||
      std::strcmp(member, "DisplayPinCode") == 0 || std::strcmp(member, "DisplayPasskey") == 0) {
    DBusMessage *r = dbus_message_new_method_return(msg);
    bool ok = replySend(c, r);
    std::fprintf(stderr, "[ble] agent %s reply %s\n", member, ok ? "sent" : "FAILED");
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  std::fprintf(stderr, "[ble] agent %s not handled\n", member);
  return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static int64_t monoMs() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
// Pair and Connect block in BlueZ until the agent answers. send_with_reply_and_block can return
// "Authentication Canceled" before this process dispatches RequestPasskey. Pump the bus ourselves
// so the agent reply goes out while the call is still in flight.
static DBusMessage *call(DBusConnection *c, const char *path, const char *iface, const char *method, DBusMessage *msg, int ms, std::string *err) {
  (void)path;
  DBusPendingCall *pending = nullptr;
  if (!dbus_connection_send_with_reply(c, msg, &pending, ms) || !pending) {
    dbus_message_unref(msg);
    if (err) *err = "couldn't send";
    std::fprintf(stderr, "[ble] %s.%s: couldn't send\n", iface, method);
    return nullptr;
  }
  dbus_message_unref(msg);
  int64_t deadline = monoMs() + ms;
  while (!dbus_pending_call_get_completed(pending)) {
    int64_t left = deadline - monoMs();
    if (left <= 0) break;
    int wait = left > 200 ? 200 : (int)left;
    dbus_connection_read_write_dispatch(c, wait);
  }
  DBusMessage *r = dbus_pending_call_steal_reply(pending);
  dbus_pending_call_unref(pending);
  if (!r) {
    if (err) *err = "no reply";
    std::fprintf(stderr, "[ble] %s.%s: no reply\n", iface, method);
    return nullptr;
  }
  if (dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_ERROR) {
    const char *name = dbus_message_get_error_name(r);
    const char *text = nullptr;
    DBusMessageIter it;
    if (dbus_message_iter_init(r, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) dbus_message_iter_get_basic(&it, &text);
    std::string why = text && text[0] ? text : (name ? name : "error");
    if (err) *err = why;
    std::fprintf(stderr, "[ble] %s.%s: %s\n", iface, method, why.c_str());
    dbus_message_unref(r);
    return nullptr;
  }
  return r;
}

static DBusMessage *call0(DBusConnection *c, const char *path, const char *iface, const char *method, int ms, std::string *err) {
  DBusMessage *m = dbus_message_new_method_call("org.bluez", path, iface, method);
  return call(c, path, iface, method, m, ms, err);
}

static bool setBool(DBusConnection *c, const char *path, const char *iface, const char *prop, bool v) {
  DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.freedesktop.DBus.Properties", "Set");
  DBusMessageIter it, var;
  const char *i = iface;
  const char *p = prop;
  dbus_bool_t b = v ? 1 : 0;
  dbus_message_iter_init_append(m, &it);
  dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &i);
  dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &p);
  dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &var);
  dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &b);
  dbus_message_iter_close_container(&it, &var);
  std::string err;
  DBusMessage *r = call(c, path, iface, "Set", m, 8000, &err);
  if (!r) return false;
  dbus_message_unref(r);
  return true;
}

struct Prop {
  std::string s;
  bool b = false;
  bool hasB = false, hasS = false, hasBytes = false;
  int32_t n = 0;
  bool hasN = false;
  std::vector<std::string> strs;
  std::vector<uint8_t> bytes;
};

static void readBasic(DBusMessageIter *it, Prop &out) {
  int t = dbus_message_iter_get_arg_type(it);
  if (t == DBUS_TYPE_STRING || t == DBUS_TYPE_OBJECT_PATH) {
    const char *s = "";
    dbus_message_iter_get_basic(it, &s);
    out.s = s ? s : "";
    out.hasS = true;
  } else if (t == DBUS_TYPE_BOOLEAN) {
    dbus_bool_t b = 0;
    dbus_message_iter_get_basic(it, &b);
    out.b = b;
    out.hasB = true;
  } else if (t == DBUS_TYPE_INT16 || t == DBUS_TYPE_UINT16 || t == DBUS_TYPE_INT32 || t == DBUS_TYPE_UINT32) {
    if (t == DBUS_TYPE_INT16) {
      dbus_int16_t v = 0;
      dbus_message_iter_get_basic(it, &v);
      out.n = v;
    } else if (t == DBUS_TYPE_UINT16) {
      dbus_uint16_t v = 0;
      dbus_message_iter_get_basic(it, &v);
      out.n = v;
    } else if (t == DBUS_TYPE_INT32) {
      dbus_int32_t v = 0;
      dbus_message_iter_get_basic(it, &v);
      out.n = v;
    } else {
      dbus_uint32_t v = 0;
      dbus_message_iter_get_basic(it, &v);
      out.n = (int32_t)v;
    }
    out.hasN = true;
  } else if (t == DBUS_TYPE_ARRAY) {
    DBusMessageIter sub;
    dbus_message_iter_recurse(it, &sub);
    int et = dbus_message_iter_get_arg_type(&sub);
    if (et == DBUS_TYPE_BYTE) {
      const uint8_t *data = nullptr;
      int len = 0;
      dbus_message_iter_get_fixed_array(&sub, &data, &len);
      if (data && len > 0) out.bytes.assign(data, data + len);
      out.hasBytes = true;
    } else if (et == DBUS_TYPE_STRING) {
      do {
        const char *s = "";
        dbus_message_iter_get_basic(&sub, &s);
        if (s) out.strs.push_back(s);
      } while (dbus_message_iter_next(&sub));
    }
  }
}

static bool getProp(DBusConnection *c, const char *path, const char *iface, const char *prop, Prop &out) {
  DBusMessage *m = dbus_message_new_method_call("org.bluez", path, "org.freedesktop.DBus.Properties", "Get");
  const char *i = iface, *p = prop;
  dbus_message_append_args(m, DBUS_TYPE_STRING, &i, DBUS_TYPE_STRING, &p, DBUS_TYPE_INVALID);
  std::string err;
  DBusMessage *r = call(c, path, iface, "Get", m, 4000, &err);
  if (!r) return false;
  DBusMessageIter it;
  if (dbus_message_iter_init(r, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
    DBusMessageIter var;
    dbus_message_iter_recurse(&it, &var);
    readBasic(&var, out);
  }
  dbus_message_unref(r);
  return true;
}

struct Dev {
  std::string path, name, addr;
  int rssi = -127;
  bool paired = false, trusted = false, connected = false, resolved = false;
  bool mesh = false;
};

static std::vector<Dev> listDevices(DBusConnection *c) {
  std::vector<Dev> out;
  std::string err;
  DBusMessage *r = call0(c, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", 8000, &err);
  if (!r) return out;
  DBusMessageIter it;
  if (!dbus_message_iter_init(r, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) {
    dbus_message_unref(r);
    return out;
  }
  DBusMessageIter objs;
  dbus_message_iter_recurse(&it, &objs);
  do {
    if (dbus_message_iter_get_arg_type(&objs) != DBUS_TYPE_DICT_ENTRY) break;
    DBusMessageIter ent;
    dbus_message_iter_recurse(&objs, &ent);
    const char *path = "";
    dbus_message_iter_get_basic(&ent, &path);
    dbus_message_iter_next(&ent);
    DBusMessageIter ifaces;
    dbus_message_iter_recurse(&ent, &ifaces);
    Dev d;
    d.path = path ? path : "";
    bool isDev = false;
    do {
      if (dbus_message_iter_get_arg_type(&ifaces) != DBUS_TYPE_DICT_ENTRY) break;
      DBusMessageIter ie;
      dbus_message_iter_recurse(&ifaces, &ie);
      const char *iname = "";
      dbus_message_iter_get_basic(&ie, &iname);
      dbus_message_iter_next(&ie);
      if (iname && std::strcmp(iname, "org.bluez.Device1") == 0) {
        isDev = true;
        DBusMessageIter props;
        dbus_message_iter_recurse(&ie, &props);
        do {
          if (dbus_message_iter_get_arg_type(&props) != DBUS_TYPE_DICT_ENTRY) break;
          DBusMessageIter pe;
          dbus_message_iter_recurse(&props, &pe);
          const char *key = "";
          dbus_message_iter_get_basic(&pe, &key);
          dbus_message_iter_next(&pe);
          DBusMessageIter var;
          dbus_message_iter_recurse(&pe, &var);
          Prop pv;
          readBasic(&var, pv);
          if (key && std::strcmp(key, "Name") == 0) d.name = pv.s;
          else if (key && std::strcmp(key, "Address") == 0) d.addr = pv.s;
          else if (key && std::strcmp(key, "RSSI") == 0) d.rssi = pv.n;
          else if (key && std::strcmp(key, "Paired") == 0) d.paired = pv.b;
          else if (key && std::strcmp(key, "Trusted") == 0) d.trusted = pv.b;
          else if (key && std::strcmp(key, "Connected") == 0) d.connected = pv.b;
          else if (key && std::strcmp(key, "ServicesResolved") == 0) d.resolved = pv.b;
          else if (key && std::strcmp(key, "UUIDs") == 0) {
            for (auto &u : pv.strs)
              if (lower(u) == NUS) d.mesh = true;
          }
        } while (dbus_message_iter_next(&props));
      }
    } while (dbus_message_iter_next(&ifaces));
    if (isDev) {
      if (lower(d.name).rfind("meshcore", 0) == 0) d.mesh = true;
      out.push_back(std::move(d));
    }
  } while (dbus_message_iter_next(&objs));
  dbus_message_unref(r);
  return out;
}

static bool findChars(DBusConnection *c, const std::string &devPath) {
  rxPath.clear();
  txPath.clear();
  std::string err;
  DBusMessage *r = call0(c, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", 8000, &err);
  if (!r) return false;
  DBusMessageIter it;
  if (!dbus_message_iter_init(r, &it)) {
    dbus_message_unref(r);
    return false;
  }
  DBusMessageIter objs;
  dbus_message_iter_recurse(&it, &objs);
  std::string prefix = devPath + "/";
  do {
    if (dbus_message_iter_get_arg_type(&objs) != DBUS_TYPE_DICT_ENTRY) break;
    DBusMessageIter ent;
    dbus_message_iter_recurse(&objs, &ent);
    const char *path = "";
    dbus_message_iter_get_basic(&ent, &path);
    std::string p = path ? path : "";
    if (p.compare(0, prefix.size(), prefix) != 0) continue;
    dbus_message_iter_next(&ent);
    DBusMessageIter ifaces;
    dbus_message_iter_recurse(&ent, &ifaces);
    do {
      if (dbus_message_iter_get_arg_type(&ifaces) != DBUS_TYPE_DICT_ENTRY) break;
      DBusMessageIter ie;
      dbus_message_iter_recurse(&ifaces, &ie);
      const char *iname = "";
      dbus_message_iter_get_basic(&ie, &iname);
      dbus_message_iter_next(&ie);
      if (!iname || std::strcmp(iname, "org.bluez.GattCharacteristic1") != 0) continue;
      DBusMessageIter props;
      dbus_message_iter_recurse(&ie, &props);
      std::string uuid;
      do {
        if (dbus_message_iter_get_arg_type(&props) != DBUS_TYPE_DICT_ENTRY) break;
        DBusMessageIter pe;
        dbus_message_iter_recurse(&props, &pe);
        const char *key = "";
        dbus_message_iter_get_basic(&pe, &key);
        dbus_message_iter_next(&pe);
        DBusMessageIter var;
        dbus_message_iter_recurse(&pe, &var);
        Prop pv;
        readBasic(&var, pv);
        if (key && std::strcmp(key, "UUID") == 0) uuid = lower(pv.s);
      } while (dbus_message_iter_next(&props));
      if (uuid == NUS_RX) rxPath = p;
      if (uuid == NUS_TX) txPath = p;
    } while (dbus_message_iter_next(&ifaces));
  } while (dbus_message_iter_next(&objs));
  dbus_message_unref(r);
  return !rxPath.empty() && !txPath.empty();
}

static bool writeValue(DBusConnection *c, const std::vector<uint8_t> &frame) {
  if (rxPath.empty()) return false;
  DBusMessage *m = dbus_message_new_method_call("org.bluez", rxPath.c_str(), "org.bluez.GattCharacteristic1", "WriteValue");
  DBusMessageIter args, arr, dict, entry, var;
  dbus_message_iter_init_append(m, &args);
  dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "y", &arr);
  if (!frame.empty()) {
    const uint8_t *p = frame.data();
    int n = (int)frame.size();
    dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &p, n);
  }
  dbus_message_iter_close_container(&args, &arr);
  dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &dict);
  const char *k = "type";
  const char *v = "request";
  dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
  dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
  dbus_message_iter_close_container(&entry, &var);
  dbus_message_iter_close_container(&dict, &entry);
  dbus_message_iter_close_container(&args, &dict);
  std::string err;
  DBusMessage *r = call(c, rxPath.c_str(), "org.bluez.GattCharacteristic1", "WriteValue", m, 8000, &err);
  if (!r) return false;
  dbus_message_unref(r);
  return true;
}

static DBusHandlerResult onSignal(DBusConnection *, DBusMessage *msg, void *) {
  if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  if (!dbus_message_is_signal(msg, "org.freedesktop.DBus.Properties", "PropertiesChanged")) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  const char *path = dbus_message_get_path(msg);
  if (!path || txPath.empty() || txPath != path) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  DBusMessageIter it;
  if (!dbus_message_iter_init(msg, &it)) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  dbus_message_iter_next(&it);  // skip interface name, now at a{sv}
  if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  DBusMessageIter props;
  dbus_message_iter_recurse(&it, &props);
  do {
    if (dbus_message_iter_get_arg_type(&props) != DBUS_TYPE_DICT_ENTRY) break;
    DBusMessageIter pe;
    dbus_message_iter_recurse(&props, &pe);
    const char *key = "";
    dbus_message_iter_get_basic(&pe, &key);
    dbus_message_iter_next(&pe);
    DBusMessageIter var;
    dbus_message_iter_recurse(&pe, &var);
    if (key && std::strcmp(key, "Value") == 0) {
      Prop pv;
      readBasic(&var, pv);
      if (!pv.bytes.empty()) {
        Event e;
        e.type = Event::FRAME;
        e.up = true;
        e.data = std::move(pv.bytes);
        post(std::move(e));
      }
    }
  } while (dbus_message_iter_next(&props));
  return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static std::string findAdapter(DBusConnection *c) {
  std::string err;
  DBusMessage *r = call0(c, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", 8000, &err);
  if (!r) return "";
  DBusMessageIter it;
  if (!dbus_message_iter_init(r, &it)) {
    dbus_message_unref(r);
    return "";
  }
  DBusMessageIter objs;
  dbus_message_iter_recurse(&it, &objs);
  std::string found;
  do {
    if (dbus_message_iter_get_arg_type(&objs) != DBUS_TYPE_DICT_ENTRY) break;
    DBusMessageIter ent;
    dbus_message_iter_recurse(&objs, &ent);
    const char *path = "";
    dbus_message_iter_get_basic(&ent, &path);
    dbus_message_iter_next(&ent);
    DBusMessageIter ifaces;
    dbus_message_iter_recurse(&ent, &ifaces);
    do {
      if (dbus_message_iter_get_arg_type(&ifaces) != DBUS_TYPE_DICT_ENTRY) break;
      DBusMessageIter ie;
      dbus_message_iter_recurse(&ifaces, &ie);
      const char *iname = "";
      dbus_message_iter_get_basic(&ie, &iname);
      if (iname && std::strcmp(iname, "org.bluez.Adapter1") == 0 && found.empty()) found = path ? path : "";
    } while (dbus_message_iter_next(&ifaces));
  } while (found.empty() && dbus_message_iter_next(&objs));
  dbus_message_unref(r);
  return found;
}

static void loop() {
  dbus_threads_init_default();
  DBusError err;
  dbus_error_init(&err);
  DBusConnection *conn = dbus_bus_get(DBUS_BUS_SYSTEM, &err);
  if (!conn) {
    status(false, std::string("Bluetooth isn't available") + (err.message ? std::string(": ") + err.message : ""));
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    return;
  }
  DBusObjectPathVTable vt{};
  vt.message_function = agentMsg;
  dbus_error_init(&err);
  if (!dbus_connection_try_register_object_path(conn, AGENT, &vt, nullptr, &err)) {
    std::fprintf(stderr, "[ble] agent path not registered: %s\n", err.message ? err.message : "dbus error");
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
  } else {
    std::fprintf(stderr, "[ble] agent path %s\n", AGENT);
  }
  dbus_connection_add_filter(conn, onSignal, nullptr, nullptr);
  dbus_bus_add_match(conn, "type='signal',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'", nullptr);
  std::string adapter;
  std::string devPath, devName;
  bool link = false;
  int backoff = 5000;
  int64_t nextScan = 0;
  auto now = []() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
  };
  while (run) {
    bool on;
    std::string filter, saved;
    uint32_t p;
    {
      std::lock_guard<std::mutex> g(cfgMu);
      on = enabled;
      filter = lower(nameFilter);
      saved = lower(savedAddr);
      p = pin ? pin : 123456;
    }
    pinAtom = p;
    dbus_connection_read_write_dispatch(conn, 100);
    if (forgetReq.exchange(false)) {
      if (!devPath.empty()) {
        DBusMessage *m = dbus_message_new_method_call("org.bluez", adapter.c_str(), "org.bluez.Adapter1", "RemoveDevice");
        const char *o = devPath.c_str();
        dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &o, DBUS_TYPE_INVALID);
        std::string e;
        DBusMessage *r = call(conn, adapter.c_str(), "org.bluez.Adapter1", "RemoveDevice", m, 8000, &e);
        if (r) dbus_message_unref(r);
      }
      devPath.clear();
      link = false;
      Event ev;
      ev.type = Event::ADDR;
      ev.text = "";
      post(std::move(ev));
      status(false, "Forgot the radio. Looking again...");
    }
    if (!on) {
      if (link && !devPath.empty()) call0(conn, devPath.c_str(), "org.bluez.Device1", "Disconnect", 4000, nullptr);
      if (link) status(false, "Radio off");
      link = false;
      devPath.clear();
      continue;
    }
    if (adapter.empty()) {
      adapter = findAdapter(conn);
      if (adapter.empty()) {
        status(false, "No Bluetooth adapter. Is bluetoothd running?");
        pollfd dummy{-1, 0, 0};
        poll(&dummy, 0, 2000);
        continue;
      }
      setBool(conn, adapter.c_str(), "org.bluez.Adapter1", "Powered", true);
      const char *path = AGENT;
      const char *cap = "KeyboardOnly";
      DBusMessage *m = dbus_message_new_method_call("org.bluez", "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent");
      dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
      std::string e;
      DBusMessage *r = call(conn, "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent", m, 4000, &e);
      if (r) dbus_message_unref(r);
      m = dbus_message_new_method_call("org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent");
      dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_STRING, &cap, DBUS_TYPE_INVALID);
      r = call(conn, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", m, 8000, &e);
      bool registered = r != nullptr;
      if (r) dbus_message_unref(r);
      m = dbus_message_new_method_call("org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent");
      dbus_message_append_args(m, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
      r = call(conn, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", m, 8000, &e);
      bool isDefault = r != nullptr;
      if (r) dbus_message_unref(r);
      std::fprintf(stderr, "[ble] agent %s KeyboardOnly, default %s\n", registered ? "registered" : "NOT registered", isDefault ? "yes" : "NO");
      if (!registered || !isDefault) status(false, "Bluetooth agent didn't register. Pairing will fail until bluetoothd accepts it.");
      // LE only
      m = dbus_message_new_method_call("org.bluez", adapter.c_str(), "org.bluez.Adapter1", "SetDiscoveryFilter");
      DBusMessageIter args, dict, entry, var;
      dbus_message_iter_init_append(m, &args);
      dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &dict);
      const char *k = "Transport", *v = "le";
      dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
      dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
      dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
      dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
      dbus_message_iter_close_container(&entry, &var);
      dbus_message_iter_close_container(&dict, &entry);
      dbus_message_iter_close_container(&args, &dict);
      r = call(conn, adapter.c_str(), "org.bluez.Adapter1", "SetDiscoveryFilter", m, 8000, &e);
      if (r) dbus_message_unref(r);
    }
    if (link) {
      std::deque<std::vector<uint8_t>> batch;
      {
        std::lock_guard<std::mutex> g(wqMu);
        batch.swap(wq);
      }
      for (auto &f : batch) {
        if (!writeValue(conn, f)) {
          status(false, "Write to the radio failed, reconnecting...");
          link = false;
          break;
        }
      }
      Prop connP;
      if (!getProp(conn, devPath.c_str(), "org.bluez.Device1", "Connected", connP) || (connP.hasB && !connP.b)) {
        status(false, "Radio disconnected, reconnecting...");
        link = false;
        rxPath.clear();
        txPath.clear();
      }
      continue;
    }
    if (now() < nextScan) continue;
    status(false, "Looking for your MeshCore radio...");
    call0(conn, adapter.c_str(), "org.bluez.Adapter1", "StartDiscovery", 8000, nullptr);
    pollfd dummy{-1, 0, 0};
    poll(&dummy, 0, 2500);
    dbus_connection_read_write_dispatch(conn, 100);
    auto devs = listDevices(conn);
    const Dev *best = nullptr;
    int score = -9999;
    for (auto &d : devs) {
      if (!d.mesh) continue;
      if (!filter.empty() && lower(d.name).find(filter) == std::string::npos && lower(d.addr).find(filter) == std::string::npos) continue;
      int s = d.rssi + (saved.size() && lower(d.addr) == saved ? 1000 : 0);
      if (s > score) {
        score = s;
        best = &d;
      }
    }
    if (!best) {
      status(false, filter.empty() ? "No MeshCore radio found yet. Is it on, and disconnected from the phone app?"
                                   : "No radio matching \"" + filter + "\" found yet");
      nextScan = now() + backoff;
      backoff = std::min(backoff * 2, 60000);
      continue;
    }
    backoff = 5000;
    nextScan = 0;
    devPath = best->path;
    devName = best->name.empty() ? best->addr : best->name;
    bool bonded = best->paired || best->trusted;
    call0(conn, adapter.c_str(), "org.bluez.Adapter1", "StopDiscovery", 4000, nullptr);
    auto connectDev = [&](std::string &err) {
      return call0(conn, devPath.c_str(), "org.bluez.Device1", "Connect", 45000, &err);
    };
    std::string e;
    DBusMessage *r = nullptr;
    if (bonded) {
      std::fprintf(stderr, "[ble] %s is already %s in BlueZ, skipping Pair\n", devName.c_str(), best->paired ? "paired" : "trusted");
      status(false, "Connecting to " + devName + " (already paired)...");
      r = connectDev(e);
    } else {
      // The companion's link encrypts on connect (static passkey, MITM). Connect first so the
      // agent can answer while that call is still open. Pair only if connect itself is refused.
      std::fprintf(stderr, "[ble] connecting to %s; PIN is sent if the radio asks\n", devName.c_str());
      status(false, "Connecting to " + devName + "...");
      r = connectDev(e);
      if (!r) {
        std::fprintf(stderr, "[ble] connect failed, calling Pair\n");
        status(false, "Pairing with " + devName + " (PIN)...");
        DBusMessage *pr = call0(conn, devPath.c_str(), "org.bluez.Device1", "Pair", 60000, &e);
        if (pr) {
          dbus_message_unref(pr);
          r = connectDev(e);
        }
      }
    }
    if (!r) {
      status(false, "Couldn't connect to " + devName + (e.empty() ? "" : " (" + e + ")"));
      nextScan = now() + 5000;
      continue;
    }
    dbus_message_unref(r);
    setBool(conn, devPath.c_str(), "org.bluez.Device1", "Trusted", true);
    bool resolved = false;
    for (int i = 0; i < 30 && run; i++) {
      Prop pr;
      if (getProp(conn, devPath.c_str(), "org.bluez.Device1", "ServicesResolved", pr) && pr.b) {
        resolved = true;
        break;
      }
      dbus_connection_read_write_dispatch(conn, 400);
    }
    if (!resolved || !findChars(conn, devPath)) {
      status(false, "Connected to " + devName + " but the MeshCore service wasn't found");
      call0(conn, devPath.c_str(), "org.bluez.Device1", "Disconnect", 4000, nullptr);
      nextScan = now() + 5000;
      continue;
    }
    r = call0(conn, txPath.c_str(), "org.bluez.GattCharacteristic1", "StartNotify", 8000, &e);
    if (!r) {
      status(false, "Couldn't subscribe to " + devName);
      nextScan = now() + 5000;
      continue;
    }
    dbus_message_unref(r);
    link = true;
    Event addr;
    addr.type = Event::ADDR;
    addr.up = true;
    addr.text = best->addr;
    post(std::move(addr));
    status(true, "Bluetooth connected to " + devName);
    std::fprintf(stderr, "[ble] NUS ready on %s rx %s tx %s\n", devName.c_str(), rxPath.c_str(), txPath.c_str());
  }
}

#else

static void loop() {
  status(false, "Bluetooth support was not built (install libdbus-1-dev and rebuild)");
  while (run) {
    pollfd dummy{-1, 0, 0};
    poll(&dummy, 0, 1000);
  }
}

#endif

void configure(bool on, uint32_t p, const std::string &filter, const std::string &saved) {
  {
    std::lock_guard<std::mutex> g(cfgMu);
    enabled = on;
    pin = p ? p : 123456;
    nameFilter = filter;
    savedAddr = saved;
  }
  if (!run.exchange(true)) {
    worker = std::thread(loop);
    worker.detach();
  }
}

}  // namespace blelink
