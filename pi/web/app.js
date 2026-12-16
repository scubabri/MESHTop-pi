"use strict";
const $ = (s) => document.querySelector(s);
let S = null;
let nodes = [];
function normalizeScreen(name) {
  const alias = {
    chatter: "channels", mesh: "chats",
    nodes: "contacts",
    feed: "activity", packets: "activity",
    status: "settings"
  };
  const n = alias[name] || name || "map";
  return ["chats", "contacts", "channels", "map", "tools", "activity", "settings"].indexOf(n) >= 0 ? n : "map";
}
let screen = normalizeScreen((location.hash || "#map").slice(1));
let activityView = "summary";
let ws;
let map, layerNodes, layerObs, layerStreaks, tileLayer;
let mapReady = false;
let seenToast = 0;
let toastedUpTo = 0;
let primedToasts = false;
let meshTab = "chats";
let publicStream = false;
let chatFocus = false;
let tracePick = null;
let traceNote = "";
let detailKey = "";
let chanPage = "";
let chanMenuOpen = false;
let scopePickOpen = false;
let pathDialog = false;
let senderSheet = null;
try { localStorage.removeItem("meshtop-traces"); } catch (e) {}
let toolPick = "";
let contactTab = "all";
let manageOpen = false;
let addOpen = false;
let rowMenuKey = "";
let repOpen = false;
let meshCType = "all";
let meshCHeard = "all";
let meshCQuery = "";
let meshCFav = false;
let meshQueryTimer = 0;
let openConv = "";
let openChan = "";
let pickedRepeater = "";
let link = "connecting";
let lastPush = 0;
let pollTimer = null;
let connectTimer = null;
let wsStarted = 0;
let reconnectStep = 0;
let lastClose = null;
let wsLiveSince = 0;
let via = "ws";
let wsNote = "starting";
let traceClearAt = 0;
let nodeClearAt = 0;
let nodeClearWant = null; // null: follow the server. A number: the clear we asked for, until the server agrees.
// The Live filter starts collapsed. Each browser remembers whether it was open.
var liveMenuOpen = false;
var liveChOpen = false;
var liveChQuery = "";
var livePanelOpen = true;
function narrowMap() { return window.innerWidth < 700; }
function loadLivePanel() {
  try {
    const v = localStorage.getItem("meshtop-live-panel");
    if (v === "0" || v === "1") return v === "1";
  } catch (e) {}
  return !narrowMap();
}
try { liveMenuOpen = localStorage.getItem("meshtop-live-menu") === "1"; } catch (e) {}
try { livePanelOpen = loadLivePanel(); } catch (e) {}
let livePos = null;
let liveDrag = null;
let liveJustDragged = false;
let liveSeenTs = 0;
function defaultLivePos() { return { x: 12, y: 122 }; }
function loadLivePos() {
  try {
    const j = JSON.parse(localStorage.getItem("meshtop-live-pos") || "null");
    if (j && Number.isFinite(Number(j.x)) && Number.isFinite(Number(j.y))) return { x: Number(j.x), y: Number(j.y) };
  } catch (e) {}
  return null;
}
try { livePos = loadLivePos(); } catch (e) {}
function noteLiveSeen() {
  let max = liveSeenTs;
  ((S && S.feed) || []).forEach((r) => {
    if (liveRowOk(r)) max = Math.max(max, Number(r.ts) || 0);
  });
  liveSeenTs = max;
}
function liveNewCount() {
  if (livePanelOpen) return 0;
  let n = 0;
  ((S && S.feed) || []).forEach((r) => {
    if (!liveRowOk(r)) return;
    if ((Number(r.ts) || 0) > liveSeenTs) n++;
  });
  return n;
}
function applyLivePos() {
  const feed = document.getElementById("mapfeed");
  const wrap = document.getElementById("mapwrap");
  if (!feed || !wrap || wrap.clientWidth < 20 || wrap.clientHeight < 20) return;
  if (!livePos) livePos = defaultLivePos();
  const maxX = Math.max(0, wrap.clientWidth - feed.offsetWidth);
  const maxY = Math.max(0, wrap.clientHeight - feed.offsetHeight);
  livePos.x = Math.min(Math.max(0, livePos.x), maxX);
  livePos.y = Math.min(Math.max(0, livePos.y), maxY);
  feed.style.left = livePos.x + "px";
  feed.style.top = livePos.y + "px";
  feed.style.right = "auto";
  feed.style.bottom = "auto";
}
function resetLivePos() {
  livePos = defaultLivePos();
  try { localStorage.removeItem("meshtop-live-pos"); } catch (e) {}
  applyLivePos();
}
function wireLiveDrag() {
  const feed = document.getElementById("mapfeed");
  const head = document.getElementById("feedhead");
  if (feed && !feed.dataset.block) {
    feed.dataset.block = "1";
    ["pointerdown", "mousedown", "touchstart", "click", "dblclick", "wheel", "contextmenu"].forEach((name) => {
      feed.addEventListener(name, (ev) => ev.stopPropagation());
    });
  }
  if (!head || head.dataset.drag) return;
  head.dataset.drag = "1";
  head.title = "Drag to move. Double-click to reset.";
  head.addEventListener("pointerdown", (ev) => {
    if (ev.button != null && ev.button !== 0) return;
    if (ev.target.closest("#liveactivity, #feedhide, #feedcollapse, input, a, label")) return;
    const wrap = document.getElementById("mapwrap");
    if (!feed || !wrap) return;
    ev.stopPropagation();
    const fr = feed.getBoundingClientRect();
    liveDrag = { id: ev.pointerId, dx: ev.clientX - fr.left, dy: ev.clientY - fr.top, x0: ev.clientX, y0: ev.clientY, moved: false };
  });
  head.addEventListener("pointermove", (ev) => {
    if (!liveDrag || ev.pointerId !== liveDrag.id) return;
    const wrap = document.getElementById("mapwrap");
    if (!feed || !wrap) return;
    if (!liveDrag.moved && Math.abs(ev.clientX - liveDrag.x0) + Math.abs(ev.clientY - liveDrag.y0) > 4) {
      liveDrag.moved = true;
      try { head.setPointerCapture(ev.pointerId); } catch (e) {}
    }
    if (!liveDrag.moved) return;
    ev.preventDefault();
    ev.stopPropagation();
    const wr = wrap.getBoundingClientRect();
    let x = ev.clientX - wr.left - liveDrag.dx;
    let y = ev.clientY - wr.top - liveDrag.dy;
    const maxX = Math.max(0, wrap.clientWidth - feed.offsetWidth);
    const maxY = Math.max(0, wrap.clientHeight - feed.offsetHeight);
    x = Math.min(Math.max(0, x), maxX);
    y = Math.min(Math.max(0, y), maxY);
    livePos = { x: x, y: y };
    feed.style.left = x + "px";
    feed.style.top = y + "px";
  });
  const endDrag = (ev) => {
    if (!liveDrag || ev.pointerId !== liveDrag.id) return;
    ev.stopPropagation();
    if (liveDrag.moved) {
      liveJustDragged = true;
      setTimeout(() => { liveJustDragged = false; }, 0);
      try { localStorage.setItem("meshtop-live-pos", JSON.stringify(livePos)); } catch (e) {}
    }
    liveDrag = null;
  };
  head.addEventListener("pointerup", endDrag);
  head.addEventListener("pointercancel", endDrag);
  head.addEventListener("dblclick", (ev) => {
    if (ev.target.closest("#liveactivity, #feedhide, #feedcollapse")) return;
    ev.preventDefault();
    ev.stopPropagation();
    resetLivePos();
  });
}
const LIVE_NAMED = ["advert", "channel", "direct", "data", "path", "ack"];
const LIVE_LABEL = { advert: "Advert", channel: "Channel", direct: "Direct", data: "Data", path: "Path/Trace", ack: "Ack" };
let rawLog = [];
let rawFrozen = null;
let chatRev = 0;
let rawSeq = 0;
let rawClearAt = 0;
let rawPaused = false;
let rawSrc = "all";
let rawType = "all";
let rawOpen = 0;

function noteRev(m) {
  const n = Number(m && m.rev) || 0;
  if (n > chatRev) chatRev = n;
}
function dropMsg(id) {
  if (!id || !S || !S.radio) return;
  for (const c of S.radio.convs || []) c.msgs = (c.msgs || []).filter((m) => m.id !== id);
  const hist = S.histories || {};
  Object.keys(hist).forEach((k) => { hist[k] = (hist[k] || []).filter((m) => m.id !== id); });
}
function fresher(prev, m) {
  if (!prev) return true;
  const real = m.id && String(m.id).indexOf("pending-") !== 0;
  if (prev.pending && real) return true;
  const a = Number(prev.rev) || 0;
  const b = Number(m.rev) || 0;
  if (a && b && b < a) return false;
  if (a && !b && !m.pending) return false;
  return true;
}
function placeMsg(m) {
  if (!m || !S) return;
  noteRev(m);
  S.radio = S.radio || {};
  S.radio.convs = S.radio.convs || [];
  S.histories = S.histories || {};
  let conv = S.radio.convs.find((c) => c.id === m.conv);
  if (!conv && m.conv) {
    conv = { id: m.conv, title: m.title || "", channel: !!m.channel, msgs: [] };
    S.radio.convs.push(conv);
  }
  const real = m.id && String(m.id).indexOf("pending-") !== 0;
  const same = (x) => {
    if (m.id && x.id === m.id) return true;
    if (x.pending && real && x.mine && m.mine && x.text === m.text && x.conv === m.conv) return true;
    if (!m.id && Number(x.ts) === Number(m.ts) && x.who === m.who && x.text === m.text && !!x.mine === !!m.mine) return true;
    return false;
  };
  const put = (list) => {
    const i = list.findIndex(same);
    if (i >= 0) {
      if (!fresher(list[i], m)) return list[i];
      list[i] = Object.assign({}, list[i], m);
      return list[i];
    }
    list.push(m);
    return m;
  };
  let kept = m;
  if (conv) {
    conv.msgs = conv.msgs || [];
    kept = put(conv.msgs);
  }
  const title = String(m.title || (conv && conv.title) || "");
  const key = title.replace(/^#/, "").toLowerCase();
  if (key) {
    const arr = S.histories[key] || S.histories[title] || [];
    put(arr);
    S.histories[key] = arr;
    if (title && title !== key) S.histories[title] = arr;
  }
  if (msgAct && kept && kept.id && msgAct.id === kept.id) openMsgAct(Object.assign({}, msgAct, kept), !!(m.channel || (conv && conv.channel)));
}
function send(op) {
  const body = JSON.stringify(op);
  // Channel and direct messages must not ride the live socket. A backed-up
  // stream was dropping them with no error. HTTP answers ok or the reason.
  // The stored message comes back in the response so this tab can draw it
  // before the broadcast reaches the other browsers.
  if (op && op.op === "send") {
    const pending = {
      id: "pending-" + Date.now().toString(36) + Math.random().toString(36).slice(2, 6),
      conv: op.conv, channel: String(op.conv || "").indexOf("c:") === 0,
      who: (S && S.radio && S.radio.selfName) || "me", text: op.text || "", mine: true,
      ts: Date.now(), status: 1, pending: true
    };
    placeMsg(pending);
    requestPaint();
    fetch("/api/cmd", { method: "POST", headers: { "Content-Type": "application/json", "X-MESHtop": "1" }, body })
      .then((res) => res.json().catch(() => ({})).then((j) => ({ res, j })))
      .then(({ res, j }) => {
        dropMsg(pending.id);
        if (!res.ok || (j && j.ok === false)) {
          toast((j && j.error) || "Couldn't send that", "");
          requestPaint();
          return;
        }
        if (j && j.msg) placeMsg(j.msg);
        requestPaint();
      })
      .catch(() => { dropMsg(pending.id); toast("Couldn't send that", ""); requestPaint(); });
    return;
  }
  const socketLive = ws && ws.readyState === 1 && link === "live" && ws.bufferedAmount < 65536;
  if (socketLive) ws.send(body);
  else fetch("/api/cmd", { method: "POST", headers: { "Content-Type": "application/json", "X-MESHtop": "1" }, body }).catch(() => toast("Couldn't reach the Pi", ""));
}
function esc(s) {
  return String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
}
function piParts(ts) {
  const n = Number(ts) || 0;
  if (!n) return null;
  const ms = (n > 1e12 ? n : n * 1000) + (Number(S && S.tzOff) || 0) * 60000;
  const d = new Date(ms);
  if (Number.isNaN(d.getTime())) return null;
  return { Y: d.getUTCFullYear(), M: d.getUTCMonth(), D: d.getUTCDate(), h: d.getUTCHours(), m: d.getUTCMinutes(), s: d.getUTCSeconds() };
}
function when(ts) {
  const p = piParts(ts);
  if (!p) return "—";
  const z = (x) => String(x).padStart(2, "0");
  return z(p.D) + " " + MSG_MONTHS[p.M] + " " + p.Y + " " + z(p.h) + ":" + z(p.m);
}
// Signal bands for the sparkline and the margin text.
// Green: SNR at least +5 dB, or RSSI at least 10 dB above the noise floor stored with that packet.
// Yellow: SNR from 0 up to +5 dB (marginal). Red: SNR below 0 dB (at or under the noise).
const SIG_GREEN_SNR = 5;
const SIG_GREEN_MARGIN = 10;
const SIG_YELLOW_SNR = 0;
const SIG_SPARK = 48;
function sigClass(snr) {
  const s = Number(snr);
  if (!Number.isFinite(s)) return "";
  if (s < SIG_YELLOW_SNR) return "weak";
  if (s < SIG_GREEN_SNR) return "marginal";
  return "good";
}
function sigBars(snr, rssi, noise, local) {
  if (snr == null || !Number.isFinite(Number(snr))) return "";
  const s = Number(snr);
  const cls = sigClass(s);
  let n = 1;
  if (cls === "marginal") n = 2;
  else if (cls === "good") n = s < SIG_GREEN_SNR + 5 ? 3 : 4;
  const tip = ["SNR " + s.toFixed(1) + " dB", rssi != null && rssi !== "" ? "RSSI " + rssi + " dBm" : "", local && noise != null && noise !== "" ? marginText(rssi, noise) : ""].filter(Boolean).join(" · ");
  const marks = [1, 2, 3, 4].map((i) => "<i class='" + (i <= n ? "on" : "") + "'></i>").join("");
  return "<span class='bars " + cls + "' title='" + esc(tip) + "'>" + marks + "</span>";
}
function pathBuf() { return Number(S && S.radio && S.radio.pathBytes) || 64; }
function maxHopsFor(bytes) { return Math.floor(pathBuf() / (Number(bytes) || 1)); }
function pathSizeText(bytes) { return bytes + "-byte (max " + maxHopsFor(bytes) + " hops)"; }
function latestSig(key) {
  const k = String(key || "").toLowerCase();
  if (!k) return null;
  const all = (S && S.sig) || [];
  for (let i = all.length - 1; i >= 0; i--) {
    const id = String(all[i].key || "").toLowerCase();
    if (id && (id.indexOf(k.slice(0, 12)) === 0 || k.indexOf(id.slice(0, 12)) === 0)) return all[i];
  }
  return null;
}
function marginDb(rssi, noise) {
  if (rssi == null || noise == null || noise === "") return null;
  const n = Number(rssi) - Number(noise);
  return Number.isFinite(n) ? n : null;
}
function marginText(rssi, noise) {
  const n = marginDb(rssi, noise);
  if (n == null) return "";
  const r = Math.round(n);
  if (r > 0) return "+" + r + " dB over noise";
  // SF7 still decodes to about -7.5 dB SNR, so a few dB under the idle floor is a real copy.
  if (r >= -9) return r === 0 ? "at noise" : Math.abs(r) + " dB below floor";
  return "floor reading suspect";
}
function rssiLine(rssi, noise, local) {
  if (rssi == null || rssi === "") return "";
  let s = rssi + " dBm";
  if (local) {
    const extra = marginText(rssi, noise);
    if (extra) s += " · " + extra;
  }
  return s;
}
function noiseFloorText() {
  const st = (S && S.radio && S.radio.stats) || {};
  if (st.noiseKnown) return st.noise + " dBm · raw " + st.noiseRaw + " · bytes " + (st.noiseHex || "");
  if (st.noiseReported && st.noiseRaw != null) return "unavailable — radio reported " + st.noiseRaw + " dBm (bytes " + (st.noiseHex || "") + "), outside -140 to -50";
  return "unavailable — this radio did not report it";
}
function noiseKnownNow() {
  const st = (S && S.radio && S.radio.stats) || {};
  return !!st.noiseKnown;
}
function noiseNow() {
  const st = (S && S.radio && S.radio.stats) || {};
  return st.noiseKnown ? st.noise : null;
}
function sparkSvg(samples, noise) {
  const pts = (samples || []).filter((s) => s && s.rssi != null).slice(-SIG_SPARK);
  if (pts.length < 2) return "";
  const nf = noise != null ? Number(noise) : (pts[pts.length - 1].noise != null ? Number(pts[pts.length - 1].noise) : null);
  let lo = Math.min.apply(null, pts.map((p) => Number(p.rssi)));
  let hi = Math.max.apply(null, pts.map((p) => Number(p.rssi)));
  if (nf != null) { lo = Math.min(lo, nf); hi = Math.max(hi, nf + SIG_GREEN_MARGIN); }
  if (!(hi > lo)) { lo -= 4; hi += 4; }
  if (hi - lo < 8) { lo -= 4; hi += 4; }
  const w = 280, h = 72, pad = 6;
  const x = (i) => pad + (i * (w - pad * 2)) / (pts.length - 1);
  const y = (v) => pad + ((hi - v) * (h - pad * 2)) / (hi - lo);
  let bands = "";
  if (nf != null && Number.isFinite(nf)) {
    const yNoise = y(nf);
    const yGreen = y(nf + SIG_GREEN_MARGIN);
    const top = Math.max(0, Math.min(h, yGreen));
    const mid = Math.max(0, Math.min(h, yNoise) - top);
    bands = "<rect x='0' y='0' width='" + w + "' height='" + top.toFixed(1) + "' class='band good'></rect>" +
      "<rect x='0' y='" + top.toFixed(1) + "' width='" + w + "' height='" + mid.toFixed(1) + "' class='band marginal'></rect>" +
      "<rect x='0' y='" + yNoise.toFixed(1) + "' width='" + w + "' height='" + Math.max(0, h - yNoise).toFixed(1) + "' class='band weak'></rect>" +
      "<line x1='0' x2='" + w + "' y1='" + yNoise.toFixed(1) + "' y2='" + yNoise.toFixed(1) + "' class='noise-line'></line>";
  }
  const d = pts.map((p, i) => (i ? "L" : "M") + x(i).toFixed(1) + "," + y(Number(p.rssi)).toFixed(1)).join(" ");
  const last = pts[pts.length - 1];
  const band = (function () {
    const snr = last.snr == null ? null : Number(last.snr);
    const m = marginDb(last.rssi, last.noise != null ? last.noise : nf);
    if ((snr != null && snr >= SIG_GREEN_SNR) || (m != null && m >= SIG_GREEN_MARGIN)) return "good";
    if (snr != null && snr >= SIG_YELLOW_SNR) return "marginal";
    if ((snr != null && snr < SIG_YELLOW_SNR) || (m != null && m < 0)) return "weak";
    return "";
  })();
  return "<svg class='spark " + band + "' viewBox='0 0 " + w + " " + h + "' role='img' aria-label='RSSI versus noise floor'>" +
    bands + "<path d='" + d + "' class='spark-line'></path></svg>";
}
function sigFor(key) {
  const all = (S && S.sig) || [];
  const k = String(key || "").toLowerCase();
  if (!k) return all;
  const mine = all.filter((s) => {
    const id = String(s.key || "").toLowerCase();
    return id && (id.indexOf(k.slice(0, 12)) === 0 || k.indexOf(id.slice(0, 12)) === 0);
  });
  return mine.length >= 2 ? mine : all;
}
function noiseHead(title) {
  const known = noiseKnownNow();
  const label = known ? ("Noise floor " + noiseNow() + " dBm") : "Noise floor unavailable";
  const chart = sparkSvg(S && S.sig, known ? noiseNow() : null);
  return "<div class='sig-head'><span class='small'>" + esc(label) + (title ? " · " + esc(title) : "") + "</span>" + chart + "</div>";
}
function ago(ts) {
  if (!ts) return "never";
  const s = Math.max(0, Math.round((Date.now() - ts) / 1000));
  if (s < 60) return s + "s ago";
  if (s < 3600) return Math.round(s / 60) + "m ago";
  if (s < 86400) return Math.round(s / 3600) + "h ago";
  return Math.round(s / 86400) + "d ago";
}
function miles(a, b) {
  const R = 3958.8, p = Math.PI / 180;
  const dLat = (b[0] - a[0]) * p, dLon = (b[1] - a[1]) * p;
  const x = Math.sin(dLat / 2) ** 2 + Math.cos(a[0] * p) * Math.cos(b[0] * p) * Math.sin(dLon / 2) ** 2;
  return 2 * R * Math.asin(Math.min(1, Math.sqrt(x)));
}

function apply(msg) {
  if (!msg || typeof msg !== "object") return;
  if (via === "ws") {
    lastPush = Date.now();
    if (link !== "live") {
      link = "live";
      stopPoll();
    }
  }
  if (msg.t === "resync") {
    fetch("/api/state", { cache: "no-store" }).then((r) => r.ok ? r.json() : null).then((j) => { if (j) apply(j); }).catch(() => {});
    fetch("/api/nodes", { cache: "no-store" }).then((r) => r.ok ? r.json() : null).then((j) => { if (j) apply(j); }).catch(() => {});
    return;
  }
  if (msg.t === "chat") {
    if (!S) return;
    const items = (msg.items || []).slice().sort((a, b) => (Number(a.rev) || 0) - (Number(b.rev) || 0));
    for (const m of items) placeMsg(m);
    if (Number(msg.rev) > chatRev) chatRev = Number(msg.rev);
    paintChrome();
    requestPaint();
    return;
  }
  if (msg.t === "feed") {
    if (!S) return;
    const have = {};
    (S.feed || []).forEach((r) => { have[String(r.ts) + "|" + (r.who || "") + "|" + (r.txt || "") + "|" + (r.label || "")] = 1; });
    const add = [];
    for (const r of msg.items || []) {
      if (traceClearAt > 0 && Number(r.ts) <= traceClearAt) { r.pts = []; r.legs = []; }
      const k = String(r.ts) + "|" + (r.who || "") + "|" + (r.txt || "") + "|" + (r.label || "");
      if (have[k]) continue;
      have[k] = 1;
      add.push(r);
    }
    if (add.length) {
      S.feed = add.concat(S.feed || []).slice(0, 200);
      if (screen === "map" && mapReady) { drawNodes(); drawStreaks(); paintMapStat(); }
      requestPaint();
    }
    return;
  }
  if (msg.t === "raw" || msg.t === "packets") {
    mergePackets(msg.items || msg.packets || []);
    return;
  }
  if (msg.t === "nodes") {
    // A snapshot must not wipe a clear. Show all is the only way back to 0.
    if (msg.nodeClearAt != null) {
      const n = Number(msg.nodeClearAt) || 0;
      if (nodeClearWant === 0) {
        if (n === 0) { nodeClearAt = 0; nodeClearWant = null; }
      } else if (n > nodeClearAt) nodeClearAt = n;
    }
    nodes = msg.nodes || [];
    if (msg.hopBook) hopBook = msg.hopBook;
    if (mapReady) drawNodes();
    return;
  }
  if (msg.t && msg.t !== "state") return;
  const prevAlert = S && S.alerts && S.alerts[0] ? S.alerts[0].ts + S.alerts[0].title : "";
  if (msg.compact) {
    const prev = S || {};
    const prevRadio = prev.radio || {};
    const nextRadio = Object.assign({}, msg.radio || {});
    if (Array.isArray(nextRadio.convs)) {
      nextRadio.convs = nextRadio.convs.map((c) => {
        const old = (prevRadio.convs || []).find((x) => x.id === c.id);
        if (old && (!c.msgs || !c.msgs.length)) c.msgs = old.msgs || [];
        return c;
      });
    }
    msg.radio = Object.assign({}, prevRadio, nextRadio);
    const histories = prev.histories;
    const feed = prev.feed;
    S = Object.assign({}, prev, msg);
    if (!msg.histories) S.histories = histories || {};
    if (!msg.feed) S.feed = feed || [];
    delete S.packets;
    delete S.raw;
  } else S = msg;
  pullNodes(false);
  if (Number(S.traceClearAt) > traceClearAt) traceClearAt = Number(S.traceClearAt);
  if (traceClearAt > 0 && Array.isArray(S.feed)) {
    for (const r of S.feed) {
      if (Number(r.ts) <= traceClearAt) { r.pts = []; r.legs = []; }
    }
  }
  if (S.nodeClearAt != null) {
    const n = Number(S.nodeClearAt) || 0;
    const prev = nodeClearAt;
    if (nodeClearWant === 0) {
      if (n === 0) { nodeClearAt = 0; nodeClearWant = null; }
    } else if (nodeClearWant != null) {
      if (n >= nodeClearWant) { nodeClearAt = n; nodeClearWant = null; }
      else nodeClearAt = nodeClearWant;
    } else if (n > nodeClearAt) nodeClearAt = n;
    if (nodeClearAt !== prev && mapReady) drawNodes();
  }
  if (Number(S.pktClearAt) > rawClearAt) {
    rawClearAt = Number(S.pktClearAt);
    rawLog = rawLog.filter((r) => !r.ts || Number(r.ts) > rawClearAt);
    if (rawFrozen) rawFrozen = rawFrozen.filter((r) => !r.ts || Number(r.ts) > rawClearAt);
  }
  if (Array.isArray(S.packets) || Array.isArray(S.raw)) mergePackets(Array.isArray(S.packets) ? S.packets : S.raw);
  paintChrome();
  showServerToasts();
  if (S.alerts && S.alerts[0]) {
    const id = S.alerts[0].ts + S.alerts[0].title;
    if (id !== prevAlert && S.alerts[0].ts !== seenToast) {
      seenToast = S.alerts[0].ts;
      toast(S.alerts[0].title, S.alerts[0].body);
      if (S.settings && S.settings.alertSound) beep();
    }
  }
  // Markers keep up with the stream. The feed button and the other screens do not
  // rebuild on this tick; requestPaint coalesces those.
  if (mapTrace && mapTrace.open) paintMapTrace();
  if (screen === "map" && mapReady) {
    drawNodes();
    drawStreaks();
    paintMapStat();
  }
  requestPaint();
}
function showServerToasts() {
  const list = (S && S.toasts) || [];
  if (!primedToasts) {
    primedToasts = true;
    for (const t of list) if (t.ts > toastedUpTo) toastedUpTo = t.ts;
    return;
  }
  for (const t of list) {
    if (!t.ts || t.ts <= toastedUpTo) continue;
    toastedUpTo = t.ts;
    toast(t.text, "");
    if (sectionWait) {
      noteSection(sectionWait, t.text || (t.ok === false ? "Not saved" : "Saved"), t.ok !== false);
      sectionWait = null;
    }
  }
}
function paintChrome() {
  const pill = $("#pill");
  if (!S) return;
  if (link !== "live") {
    pill.className = "pill down";
    const age = lastPush ? Math.max(0, Math.round((Date.now() - lastPush) / 1000)) : null;
    const why = link === "polling" ? "polling" : "reconnecting";
    pill.textContent = why + (wsNote ? " (" + wsNote + ")" : "") + (age != null ? " · " + age + "s" : "");
    let tip = "Reconnect now";
    if (lastClose) tip += ". Last close " + lastClose.code + (lastClose.reason ? " " + lastClose.reason : "");
    if (lastClose && lastClose.liveSec != null) tip += ". Was live " + lastClose.liveSec + "s";
    pill.title = tip;
  } else {
    pill.className = "pill " + (S.conn || "wait");
    pill.textContent = S.conn === "demo" ? "demo" : S.conn === "live" ? "live" : S.conn === "err" ? "offline" : "connecting";
    pill.title = lastClose ? ("Last close " + lastClose.code + (lastClose.liveSec != null ? ". Was live " + lastClose.liveSec + "s" : "")) : "";
  }
  pill.onclick = () => { if (link !== "live") reconnectNow(); };
  const cs = document.getElementById("cspull");
  if (cs) {
    const sc = S.scope || {};
    const st = sc.state || (S.source === "radio" ? "off" : "offline");
    const label = st === "live" ? "CoreScope" : st === "stale" ? "CoreScope stale" : st === "offline" ? "CoreScope offline" : "CoreScope off";
    cs.className = "pill cs-" + (st === "live" || st === "stale" || st === "offline" || st === "off" ? st : "off");
    cs.textContent = label;
    if (st === "live") cs.title = "Updated " + (sc.lastData ? piAgo(sc.lastData) : "just now");
    else if (st === "stale") cs.title = sc.lastData ? ("No CoreScope data for " + piAgo(sc.lastData)) : "No CoreScope data yet";
    else if (st === "offline") cs.title = (sc.err || "Unreachable") + (sc.lastOk ? " · last success " + piWhen(sc.lastOk) : " · no successful contact yet");
    else cs.title = "CoreScope is off. The radio still works.";
    cs.onclick = () => {
      show("settings");
      const el = document.getElementById("sec-scope");
      if (el) el.scrollIntoView({ block: "start" });
    };
  }
  const src = S.source === "radio" ? "Radio only" : S.source === "corescope" ? "CoreScope only" : "CoreScope + radio";
  $("#src").textContent = src + (S.radio && S.radio.selfName ? " · " + S.radio.selfName : "");
  const ppm = $("#ppm");
  ppm.textContent = (S.ppm || 0) + " pkt/min · " + (S.nodesKnown || 0) + " nodes";
  const wx = document.getElementById("wx");
  if (wx) {
    const w = S.weather || {};
    wx.textContent = w.ok ? (w.temp || "") + "  " + (w.rh || "") + "  " + (w.wind || "") : (w.on ? (w.status || "weather") : "");
    wx.title = w.line || w.status || "";
  }
  ppm.dataset.now = String(S.now || 0);
  noteClock(S.clock);
  paintNeedDot();
}
// A state frame used to rebuild the open page on every packet. That replaced a
// control between mousedown and click. Data ticks wait only for a press, a
// select that is actually open, or a text field the user just typed in.
var pointerDown = false;
var selectOpen = false;
var lastTypeAt = 0;
var holdSince = 0;
var renderDue = false;
var renderTimer = 0;
var lastPaintAt = 0;
var lastPaintSig = "";
const TEXT_ENTRY = { text: 1, search: 1, number: 1, email: 1, url: 1, password: 1, tel: 1 };
function isTextEntry(el) {
  if (!el || el === document.body || el === document.documentElement) return false;
  if (el.isContentEditable) return true;
  if (el.tagName === "TEXTAREA") return true;
  if (el.tagName !== "INPUT") return false;
  return !!TEXT_ENTRY[(el.type || "text").toLowerCase()];
}
function uiHeld() {
  if (pointerDown) return true;
  if (selectOpen) return true;
  const a = document.activeElement;
  return isTextEntry(a) && Date.now() - lastTypeAt < 2500;
}
function holdTooLong() {
  if (screen === "settings") return false;
  return !!(renderDue && holdSince && Date.now() - holdSince > 5000);
}
function captureFocus() {
  const a = document.activeElement;
  if (!isTextEntry(a) && !(a && a.tagName === "SELECT")) return null;
  return {
    id: a.id || "",
    name: a.name || "",
    value: a.value,
    start: typeof a.selectionStart === "number" ? a.selectionStart : null,
    end: typeof a.selectionEnd === "number" ? a.selectionEnd : null
  };
}
function restoreFocus(saved) {
  if (!saved) return;
  let el = saved.id ? document.getElementById(saved.id) : null;
  if (!el && saved.name) {
    const all = document.getElementsByName(saved.name);
    el = all && all.length ? all[0] : null;
  }
  if (!el || !el.focus) return;
  if (isTextEntry(el) && saved.value != null && el.value !== saved.value) el.value = saved.value;
  if (document.activeElement !== el) el.focus();
  if (saved.start != null && el.setSelectionRange) {
    try { el.setSelectionRange(saved.start, saved.end); } catch (e) {}
  }
}
document.addEventListener("pointerdown", (ev) => {
  pointerDown = true;
  if (ev.target && ev.target.tagName === "SELECT") selectOpen = true;
}, true);
document.addEventListener("pointerup", () => {
  if (!pointerDown) return;
  pointerDown = false;
  setTimeout(flushRender, 0);
}, true);
document.addEventListener("pointercancel", () => {
  pointerDown = false;
  setTimeout(flushRender, 0);
}, true);
document.addEventListener("focusin", (ev) => {
  if (ev.target && ev.target.tagName === "SELECT") selectOpen = true;
}, true);
document.addEventListener("change", (ev) => {
  if (!ev.target || ev.target.tagName !== "SELECT") return;
  selectOpen = false;
  setTimeout(flushRender, 0);
}, true);
document.addEventListener("focusout", (ev) => {
  if (ev.target && ev.target.tagName === "SELECT") selectOpen = false;
  setTimeout(flushRender, 0);
}, true);
document.addEventListener("input", (ev) => {
  if (isTextEntry(ev.target)) lastTypeAt = Date.now();
}, true);
function viewSig() {
  if (!S) return "";
  const r = S.radio || {};
  if (screen === "settings") {
    if (document.querySelector(".set-sec.dirty")) return lastPaintSig || "settings";
    const s = S.settings || {};
    const ch = (r.channels || []).map((c) => c.idx + ":" + c.name).join(",");
    return ["settings", s.source, s.server, s.area, s.radiusMi, s.transport, s.serialDevice, s.demo ? 1 : 0,
      s.phoneMode ? 1 : 0, s.mapStyle, s.traceMin, r.state, r.fw, r.fwCode, r.pathHashKnown ? 1 : 0, r.pathHashBytes,
      r.selfName, r.selfKey || "", r.manualAdd, r.autoaddKnown ? 1 : 0, r.autoaddConfig || 0, r.autoaddMaxHops || 0, r.maxContacts || 0,
      r.locPolicy, r.freq, r.sf, r.txPower, ch, (r.contacts || []).length].join("|");
  }
  if (screen === "packets" || screen === "activity" || screen === "feed") {
    const last = rawLog.length ? rawLog[rawLog.length - 1].seq : 0;
    const f = (S.feed || []).length;
    return [screen, rawLog.length, last, rawSrc, rawType, rawInRadius ? 1 : 0, rawPaused ? 1 : 0, rawOpen, rawQuery, f, activityView].join("|");
  }
  if (screen === "feed-unused") {
    const f = S.feed || [];
    return ["feed", f.length, f[0] ? f[0].ts : 0, (S.groups || []).join("")].join("|");
  }
  if (screen === "chatter") {
    const key = (openChan || "").replace(/^#/, "").toLowerCase();
    const hist = (S.histories && (S.histories[key] || S.histories[openChan])) || [];
    const last = hist.length ? hist[hist.length - 1] : null;
    const paths = hist.reduce((n, m) => n + ((m.paths && m.paths.length) || Number(m.rep) || 0), 0);
    const chans = (S.channels || []).map((c) => {
      const ck = (c.name || "").replace(/^#/, "").toLowerCase();
      const h = (S.histories && (S.histories[ck] || S.histories[c.name])) || [];
      return [c.name, c.last || "", c.unread || 0, unreadCount(c.name, h)].join(":");
    }).join(",");
    const lastPaths = (last && last.paths && last.paths.length) || (last && Number(last.rep)) || 0;
    return ["chatter", openChan, chatterScope(), chans, hist.length,
      last ? last.ts || 0 : 0, last ? (last.text || "") : "", lastPaths, paths].join("|");
  }
  if (screen === "nodes") {
    return ["nodes", (S.myNodes || []).map((n) => n.key + ":" + n.status + ":" + n.last).join(",")].join("|");
  }
  if (screen === "tools") {
    const t = (S.radio && S.radio.trace) || {};
    const p = (S.radio && S.radio.path) || {};
    const d = (S.radio && S.radio.discovery) || {};
    const left = d.running ? Math.max(0, Math.ceil(((Number(d.until) || 0) - (Number(S.now) || 0)) / 1000)) : 0;
    return ["tools", toolPick, tracePick ? 1 : 0, t.waiting ? 1 : 0, t.done ? 1 : 0, t.failed ? 1 : 0,
      (t.route || []).join(","), (t.snrs || []).join(","), t.note || "", t.heardHops || 0, p.waiting ? 1 : 0, p.done ? 1 : 0, p.note || "",
      d.running ? 1 : 0, d.done ? 1 : 0, (d.found || []).length, left].join("|");
  }
  if (screen === "mesh" || screen === "chats" || screen === "channels" || screen === "contacts") {
    const convs = (r.convs || []).map((c) => {
      const msgs = c.msgs || [];
      const last = msgs.length ? msgs[msgs.length - 1] : null;
      return [c.id, msgs.length, c.unread || 0, last ? last.ts || 0 : 0, last ? last.status || 0 : 0, last ? (last.text || "") : ""].join(":");
    }).join(",");
    const open = (r.convs || []).find((c) => c.id === openConv);
    const omsgs = (open && open.msgs) || [];
    const olast = omsgs.length ? omsgs[omsgs.length - 1] : null;
    const opaths = olast && olast.paths ? olast.paths.length : 0;
    const favs = (r.contacts || []).reduce((n, c) => n + (c.fav ? 1 : 0), 0);
    const detail = (r.contacts || []).find((c) => c.key === detailKey);
    const pd = r.path || {};
    const pathSig = [detailKey, detail ? detail.pathLen : "", ((detail && detail.route) || []).join("."), pd.waiting ? 1 : 0, pd.done ? 1 : 0, pd.failed ? 1 : 0, (pd.out || []).join("."), (pd.back || []).join("."), pd.foundAt || 0].join(":");
    const routeSig = (r.contacts || []).map((c) => (c.pathLen == null || c.pathLen < 0 ? "f" : String(c.pathLen))).join(",");
    const delivery = omsgs.filter((m) => m.mine).map((m) => [m.status || 0, m.tries || 0, m.tryMax || 0, m.rttMs || 0, m.heard || 0, (m.attempts || []).length, ((m.attempts || []).slice(-1)[0] || {}).result || ""].join("/")).join(",");
    return ["mesh", screen, meshTab, openConv, publicStream ? 1 : 0, contactTab, (S.myNodes || []).length, r.state, r.selfName || "", r.selfKey || "", convs, olast ? olast.ts || 0 : 0, olast ? olast.status || 0 : 0, opaths, delivery, pathSig, routeSig,
      (r.contacts || []).length, favs, (r.discovered || []).length, r.pathHashKnown ? 1 : 0, r.pathHashBytes, r.fwCode].join("|");
  }
  if (screen === "status") {
    const w = S.weather || {};
    return ["status", S.conn, S.ppm, S.v, S.wsClients || 0, (S.scope && S.scope.state) || "", w.temp || "", w.status || ""].join("|");
  }
  if (screen === "map") {
    const f = S.feed || [];
    return ["map", liveMenuOpen ? 1 : 0, f.length, f[0] ? f[0].ts : 0].join("|");
  }
  return screen;
}
function flushRender() {
  if (!renderDue || (uiHeld() && !holdTooLong())) return;
  lastPaintAt = 0;
  requestPaint();
}
function requestPaint() {
  if (!S) return;
  const forced = holdTooLong();
  if (uiHeld() && !forced) {
    renderDue = true;
    if (!holdSince) holdSince = Date.now();
    if (!renderTimer) {
      renderTimer = setTimeout(() => {
        renderTimer = 0;
        requestPaint();
      }, 400);
    }
    return;
  }
  holdSince = 0;
  const now = Date.now();
  if (!forced && lastPaintAt && now - lastPaintAt < 1000) {
    renderDue = true;
    if (!renderTimer) {
      renderTimer = setTimeout(() => {
        renderTimer = 0;
        requestPaint();
      }, Math.max(40, 1000 - (now - lastPaintAt)));
    }
    return;
  }
  const sig = viewSig();
  if (sig === lastPaintSig) { renderDue = false; return; }
  render();
}
window.requestPaint = requestPaint;
// The header clock follows the Pi's configured time zone (the server stamps HH:MM:SS).
// Tick it here so it moves every second even when no new packets arrive, and across tab switches.
let clockAnchor = null;
function noteClock(text) {
  const m = /^(\d{2}):(\d{2}):(\d{2})$/.exec(text || "");
  if (!m) return;
  const secs = (+m[1]) * 3600 + (+m[2]) * 60 + (+m[3]);
  const shown = clockAnchor ? clockNowSecs() : null;
  let drift = shown == null ? 99 : shown - secs;
  if (drift > 43200) drift -= 86400;
  if (drift < -43200) drift += 86400;
  if (shown == null || Math.abs(drift) > 1) clockAnchor = { at: Date.now(), secs };
  paintClock();
}
function clockNowSecs() {
  const add = Math.floor((Date.now() - clockAnchor.at) / 1000);
  return (clockAnchor.secs + add) % 86400;
}
function paintClock() {
  const el = $("#clock");
  if (!el || !clockAnchor) return;
  const s = clockNowSecs();
  const p = (n) => String(n).padStart(2, "0");
  el.textContent = p(Math.floor(s / 3600)) + ":" + p(Math.floor((s % 3600) / 60)) + ":" + p(s % 60);
}
setInterval(paintClock, 1000);
function toast(title, body) {
  const el = document.createElement("div");
  el.className = "toast";
  el.innerHTML = "<strong>" + esc(title) + "</strong><div class='small'>" + esc(body || "") + "</div>";
  $("#toasts").prepend(el);
  setTimeout(() => el.remove(), 8000);
}
function beep() {
  try {
    const ctx = new (window.AudioContext || window.webkitAudioContext)();
    const o = ctx.createOscillator(), g = ctx.createGain();
    o.frequency.value = 880; o.connect(g); g.connect(ctx.destination); g.gain.value = 0.04;
    o.start(); o.stop(ctx.currentTime + 0.12);
  } catch (e) {}
}

function mergePackets(list) {
  if (!Array.isArray(list) || !list.length) return;
  const have = new Set();
  for (const r of rawLog) if (r && r.seq) have.add(r.seq);
  let added = false;
  for (const it of list) {
    if (!it) continue;
    if (rawClearAt && it.ts && Number(it.ts) <= rawClearAt) continue;
    const seq = Number(it.seq) || 0;
    if (seq && have.has(seq)) continue;
    if (seq) have.add(seq);
    rawLog.push(it);
    if (seq > rawSeq) rawSeq = seq;
    added = true;
  }
  trimRawLog();
  if (!added || rawPaused) return;
  if (screen === "packets" || screen === "activity") requestPaint();
}
function trimRawLog() {
  const radio = [];
  const other = [];
  for (const r of rawLog) (r && r.src === "radio" ? radio : other).push(r);
  const keepR = radio.length > 120 ? radio.slice(radio.length - 120) : radio;
  const keepO = other.length > 500 ? other.slice(other.length - 500) : other;
  rawLog = keepR.concat(keepO);
  rawLog.sort((a, b) => (Number(a.seq) || 0) - (Number(b.seq) || 0));
}
function packetRows() {
  return rawPaused && rawFrozen ? rawFrozen : rawLog;
}
let rawInRadius = false;
let rawQuery = "";
let rawQueryTimer = 0;
// Same center and radius the map uses for Inside radius. A packet stays when
// any located hop is inside, including a path that started outside.
function packetTouchesRadius(path, center, radiusMi) {
  const c = center && center.length >= 2 ? center : [0, 0];
  const rad = Number(radiusMi);
  const limit = rad > 0 ? rad : 30;
  if (!Array.isArray(path) || !path.length) return false;
  return path.some((p) => Array.isArray(p) && p.length >= 2 && miles(c, [Number(p[0]), Number(p[1])]) <= limit);
}
function packetInRadius(r) {
  if (!rawInRadius) return true;
  return packetTouchesRadius(r && r.path, S && S.center, S && S.radiusMi);
}
function packetQueryHit(r) {
  const q = (rawQuery || "").trim().toLowerCase();
  if (!q) return true;
  const hay = [r && r.from, r && r.to, r && r.hops, r && r.detail, r && r.hex, r && r.type, r && r.src].join("\n").toLowerCase();
  return hay.indexOf(q) >= 0;
}
function lastHopLabel(hops) {
  const s = String(hops || "").trim();
  if (!s) return "direct";
  const i = s.lastIndexOf(">");
  return (i >= 0 ? s.slice(i + 1) : s).trim() || "direct";
}
function packetCopyHtml(r) {
  const local = r.src === "radio";
  const bars = local ? sigBars(r.snr, r.rssi, r.noise, true) : "";
  const snr = r.snr == null ? "" : Number(r.snr).toFixed(1) + " dB";
  const rssi = r.rssi == null ? "" : rssiLine(r.rssi, local ? r.noise : null, local);
  const show = (r.path && r.path.length >= 2) || (r.hops && /[0-9a-f]{2}/i.test(r.hops));
  return "<div class='raw-copy'><div><b>via " + esc(lastHopLabel(r.hops)) + "</b> <span class='small'>" + bars +
    esc([snr, rssi].filter(Boolean).join(" · ")) + "</span></div><div class='small'>" + esc(r.hops || "no path") +
    (show ? " <button type='button' class='btn act' data-showpath='" + r.seq + "'>Show on map</button>" : "") + "</div></div>";
}
function groupPacketRows(rows) {
  const out = [];
  const at = new Map();
  for (const r of rows || []) {
    const id = r && r.src === "radio" && r.id ? String(r.id) : "";
    if (!id) { out.push([r]); continue; }
    if (!at.has(id)) {
      const g = [r];
      at.set(id, g);
      out.push(g);
    } else at.get(id).push(r);
  }
  return out;
}
function packetGroupHtml(g) {
  const rows = g || [];
  const r = rows[0];
  if (!r) return "";
  if (rows.length === 1) {
    const local = r.src === "radio";
    const bars = local ? sigBars(r.snr, r.rssi, r.noise, true) : "";
    const snr = r.snr == null ? "" : " · " + Number(r.snr).toFixed(1) + " dB";
    const rssi = r.rssi == null ? "" : " · " + rssiLine(r.rssi, local ? r.noise : null, local);
    const show = (r.path && r.path.length >= 2) || (r.hops && /[0-9a-f]{2}/i.test(r.hops));
    return "<div class='raw-row" + (rawOpen === r.seq ? " open" : "") + "' data-seq='" + r.seq + "'><div><span class='tag'>" + esc(r.type) + "</span> " +
      "<b>" + esc(r.from || "—") + "</b> → " + esc(r.to || "—") + " <span class='small'>" + bars + esc(r.src) + snr + rssi + " · " + ago(r.ts) + "</span></div>" +
      "<div class='small'>" + esc(r.hops || "no path") +
      (show ? " <button type='button' class='btn act' data-showpath='" + r.seq + "'>Show on map</button>" : "") + "</div>" +
      "<pre class='hex mono'>" + esc(r.detail || "") + (r.hex ? "\n" + esc(r.hex) : "") + "</pre></div>";
  }
  const open = rows.some((x) => x.seq === rawOpen);
  return "<div class='raw-row" + (open ? " open" : "") + "' data-seq='" + r.seq + "'><div><span class='tag'>" + esc(r.type) + "</span> " +
    "<b>" + esc(r.from || "—") + "</b> → " + esc(r.to || "—") + " <span class='small'>" + esc(r.src) + " · heard " + rows.length + "× · " + ago(r.ts) + "</span></div>" +
    "<div class='raw-copies'>" + rows.map(packetCopyHtml).join("") + "</div>" +
    "<pre class='hex mono'>" + esc(r.detail || "") + (r.hex ? "\n" + esc(r.hex) : "") + "</pre></div>";
}
function renderPackets() {
  const srcs = ["all", "radio", "corescope", "demo"];
  const types = ["all"];
  const viewRows = packetRows();
  for (const r of viewRows) if (r && r.type && types.indexOf(r.type) < 0) types.push(r.type);
  for (const t of ["ADVERT", "GRP_TXT", "TXT_MSG", "TRACE", "PATH"]) if (types.indexOf(t) < 0) types.push(t);
  if (rawType !== "all" && types.indexOf(rawType) < 0) rawType = "all";
  const chips = srcs.map((s) => "<button data-src='" + s + "' class='" + (rawSrc === s ? "on" : "") + "'>" + (s === "all" ? "All sources" : s) + "</button>").join("") +
    "<button data-radius='1' class='" + (rawInRadius ? "on" : "") + "'>In Radius</button>" +
    types.map((t) => "<button data-ty='" + t + "' class='" + (rawType === t ? "on" : "") + "'>" + (t === "all" ? "All types" : t) + "</button>").join("");
  const follow = listFollow("rawlist", sortPref("packets") === "asc", "packets");
  const matched = viewRows.filter((r) => (rawSrc === "all" || r.src === rawSrc) && (rawType === "all" || r.type === rawType) && packetInRadius(r) && packetQueryHit(r));
  const seen = Number(S && S.linesSeen) || 0;
  const radioHeard = Number(S && S.pktFromRadio) || 0;
  const coreHeard = Number(S && S.pktFromCore) || 0;
  const rows = groupPacketRows(timeSort(matched, (r) => r.ts, "packets")).map((g) => packetGroupHtml(g)).join("");
  const empty = rows ? "" : (viewRows.length
    ? "<div class='pad muted'>Nothing matches this filter. <button type='button' class='btn' id='rawreset'>Show all</button></div>"
    : "<div class='pad muted'>No packets yet. The map has seen " + seen + ".</div>");
  const qnote = (rawQuery || "").trim() ? (matched.length + (matched.length === 1 ? " match" : " matches") + " · ") : "";
  const countLabel = rawPaused
    ? (qnote + matched.length + " shown · " + viewRows.length + " paused · " + rawLog.length + " buffered")
    : (qnote + (rawInRadius ? matched.length + " in radius · " : "") + rawLog.length + " in this log · " + seen + " seen by the map · radio " + radioHeard + " · corescope " + coreHeard);
  const searchBox = "<label class='raw-search'>Search<input id='rawq' type='search' value='" + esc(rawQuery) + "' placeholder='Name, key, hop, channel, text, type' autocomplete='off'>" +
    "<button type='button' class='raw-x' id='rawx' title='Clear search'" + ((rawQuery || "").trim() ? "" : " hidden") + ">×</button></label>";
  const list = document.getElementById("rawlist");
  const countEl = document.getElementById("rawcount");
  if (list && countEl && document.getElementById("rawchips") && document.getElementById("rawpause")) {
    countEl.textContent = countLabel;
    list.innerHTML = rows || empty;
    const pauseBtn = document.getElementById("rawpause");
    if (pauseBtn) pauseBtn.textContent = rawPaused ? "Resume" : "Pause";
    document.querySelectorAll("#rawchips button").forEach((b) => {
      if (b.dataset.src) b.classList.toggle("on", rawSrc === b.dataset.src);
      if (b.dataset.ty) b.classList.toggle("on", rawType === b.dataset.ty);
      if (b.dataset.radius) b.classList.toggle("on", rawInRadius);
    });
    const reset = document.getElementById("rawreset");
    if (reset) reset.onclick = () => { rawSrc = "all"; rawType = "all"; rawInRadius = false; rawQuery = ""; renderPackets(); };
    const x = document.getElementById("rawx");
    if (x) x.hidden = !(rawQuery || "").trim();
    wirePacketSearch();
    document.querySelectorAll("#rawlist .raw-row").forEach((row) => row.onclick = () => {
      const seq = Number(row.dataset.seq);
      rawOpen = rawOpen === seq ? 0 : seq;
      renderPackets();
    });
    wirePacketPath();
    follow();
    return;
  }
  $("#view").innerHTML = "<div class='pad'><div class='row'><button type='button' class='btn' id='actback'>Tools</button><h2>Activity</h2></div>" + activityBar() + noiseHead("radio RSSI") + "<p class='muted'>Every packet the map counts, from the radio receive log and from CoreScope. The list stays until you clear it. Search covers this list: up to 120 radio packets and 500 others. The noise margin is only on packets this radio heard.</p>" +
    "<div class='chips row' id='rawchips'>" + chips + "</div>" +
    "<div class='row' style='margin:8px 0'><button class='btn' id='rawpause'>" + (rawPaused ? "Resume" : "Pause") + "</button><button class='btn' id='rawclear'>Clear</button>" +
    sortButton("packets") + searchBox + "<span class='small' id='rawcount'>" + countLabel + "</span></div></div>" +
    "<div class='list' id='rawlist'>" + (rows || empty) + "</div>";
  follow();
  wireSort("packets", renderPackets);
  wirePacketSearch();
  wireActivityBar();
  document.querySelectorAll("#rawchips button").forEach((b) => b.onclick = () => {
    if (b.dataset.src) rawSrc = b.dataset.src;
    if (b.dataset.ty) rawType = b.dataset.ty;
    if (b.dataset.radius) rawInRadius = !rawInRadius;
    renderPackets();
  });
  const pause = document.getElementById("rawpause");
  if (pause) pause.onclick = () => {
    rawPaused = !rawPaused;
    rawFrozen = rawPaused ? rawLog.slice() : null;
    renderPackets();
  };
  const clear = document.getElementById("rawclear");
  if (clear) clear.onclick = () => {
    rawClearAt = (S && S.now) ? Number(S.now) : Date.now();
    if (S) S.pktClearAt = rawClearAt;
    rawLog = rawLog.filter((r) => !r.ts || Number(r.ts) > rawClearAt);
    if (rawFrozen) rawFrozen = rawFrozen.filter((r) => !r.ts || Number(r.ts) > rawClearAt);
    send({ op: "clearRaw" });
    renderPackets();
  };
  const reset = document.getElementById("rawreset");
  if (reset) reset.onclick = () => { rawSrc = "all"; rawType = "all"; rawInRadius = false; rawQuery = ""; renderPackets(); };
  wirePacketSearch();
}
function wirePacketPath() {
  document.querySelectorAll("[data-showpath]").forEach((b) => b.onclick = (ev) => {
    ev.stopPropagation();
    const seq = Number(b.dataset.showpath);
    const r = (rawLog || []).find((x) => Number(x.seq) === seq);
    if (!r) return;
    const prefs = String(r.hops || "").split(/[^0-9a-f]+/i).filter((t) => t.length === 2 || t.length === 4 || t.length === 6);
    enterPathView({ kind: "Packet path", who: r.from || "Sender", hops: prefs, inbound: true, hashBytes: prefs[0] ? prefs[0].length / 2 : 0, backScreen: "packets" });
  });
}
function wirePacketSearch() {
  const input = document.getElementById("rawq");
  const clear = document.getElementById("rawx");
  if (input && !input.dataset.wired) {
    input.dataset.wired = "1";
    input.oninput = () => {
      clearTimeout(rawQueryTimer);
      rawQueryTimer = setTimeout(() => {
        rawQuery = input.value;
        renderPackets();
      }, 200);
    };
    input.onkeydown = (ev) => {
      if (ev.key !== "Escape") return;
      rawQuery = "";
      input.value = "";
      clearTimeout(rawQueryTimer);
      renderPackets();
    };
  }
  if (clear && !clear.dataset.wired) {
    clear.dataset.wired = "1";
    clear.onclick = () => {
      rawQuery = "";
      clearTimeout(rawQueryTimer);
      const box = document.getElementById("rawq");
      if (box) box.value = "";
      renderPackets();
      if (box) box.focus();
    };
  }
  document.querySelectorAll("#rawlist .raw-row").forEach((row) => row.onclick = () => {
    const seq = Number(row.dataset.seq);
    rawOpen = rawOpen === seq ? 0 : seq;
    renderPackets();
  });
  wirePacketPath();
}
function syncPane() {
  const wrap = document.getElementById("mapwrap");
  const view = document.getElementById("view");
  document.querySelectorAll("nav button").forEach((b) => b.classList.toggle("on", b.dataset.s === screen || (screen === "activity" && b.dataset.s === "tools")));
  const gear = document.getElementById("settingsbtn");
  if (gear) gear.classList.toggle("on", screen === "settings");
  if (screen === "map") {
    if (wrap) wrap.classList.remove("hidden");
    if (view) view.classList.add("hidden");
  } else {
    if (wrap) wrap.classList.add("hidden");
    if (view) view.classList.remove("hidden");
  }
}
function render() {
  if (!S) return;
  syncPane();
  const kept = captureFocus();
  const view = document.getElementById("view");
  if (view) {
    const chatting = screen === "chats" || screen === "channels" || screen === "chatter";
    view.classList.toggle("chat-screen", chatting);
    view.classList.toggle("chat-open", !!(chatFocus && chatting));
  }
  if (screen === "map") renderMap();
  else if (screen === "chats" || screen === "channels" || screen === "chatter") {
    meshTab = (screen === "channels" || screen === "chatter") ? "channels" : "chats";
    renderMesh();
  }
  else if (screen === "contacts" || screen === "nodes") { meshTab = "contacts"; renderMesh(); }
  else if (screen === "tools") renderTools();
  else if (screen === "activity" || screen === "packets") {
    if (activityView === "summary") renderFeed();
    else if (!rawPaused) renderPackets();
  } else if (screen === "feed") renderFeed();
  else if (screen === "mesh") renderMesh();
  else if (screen === "status") renderStatus();
  else if (screen === "settings") renderSettings();
  restoreFocus(kept);
  lastPaintAt = Date.now();
  lastPaintSig = viewSig();
  renderDue = false;
  holdSince = 0;
}

function ensureMap() {
  if (mapReady || !document.getElementById("map")) return;
  map = L.map("map", { zoomControl: true, zoomSnap: 0.25, zoomDelta: 0.5, wheelPxPerZoomLevel: 120 });
  ensurePathsPane();
  map.on("zoomend", applyPinSize);
  map.on("moveend", saveMapView);
  layerStreaks = L.layerGroup().addTo(map);
  layerNodes = L.layerGroup().addTo(map);
  layerObs = L.layerGroup().addTo(map);
  const savedView = loadMapView();
  const c = (S && S.center) || [41.88, -87.63];
  const r = ((S && S.radiusMi) || 30) / 69;
  if (savedView) map.setView([savedView.lat, savedView.lng], savedView.zoom);
  else map.fitBounds([[c[0] - r, c[1] - r], [c[0] + r, c[1] + r]]);
  map.getContainer().dataset.mapAlive = "1";
  mapReady = true;
  document.addEventListener("keydown", (ev) => {
    const k = ev.key || ev.code || "";
    if ((k !== "Escape" && k !== "Esc") || !map) return;
    if (pathView) { exitPathView(false); return; }
    const open = [];
    map.eachLayer((layer) => { if (layer instanceof L.Popup) open.push(layer); });
    for (const m of nodeMarkers.values()) if (m.isPopupOpen && m.isPopupOpen()) open.push(m.getPopup());
    for (const m of obsMarkers.values()) if (m.isPopupOpen && m.isPopupOpen()) open.push(m.getPopup());
    open.forEach((p) => p && p.close && p.close());
    map.closePopup();
  });
  const ClearCtl = L.Control.extend({
    onAdd: function () {
      const box = L.DomUtil.create("div", "map-clear");
      box.innerHTML = "<button type='button' id='maptools' class='clear-traces map-tools-btn' title='Tools'>Tools</button>" +
        "<button type='button' id='clearTraces' class='clear-traces' title='Hide path lines already on the map'>Clear traces</button>" +
        "<button type='button' id='clearNodes' class='clear-traces' title='Hide every node now. A node comes back only when that node itself is heard after this click.'>Clear nodes</button>" +
        "<button type='button' id='showNodes' class='clear-traces' title='Show every node again'>Show all</button>";
      L.DomEvent.disableClickPropagation(box);
      L.DomEvent.on(box, "click", (ev) => {
        const id = ev.target && ev.target.id;
        if (!id) return;
        L.DomEvent.stop(ev);
        const now = (S && S.now) ? Number(S.now) : Date.now();
        if (id === "maptools") {
          show("tools");
          return;
        }
        if (id === "clearTraces") {
          traceClearAt = now;
          if (S) S.traceClearAt = traceClearAt;
          drawStreaks();
          send({ op: "clearTraces" });
        } else if (id === "clearNodes") {
          nodeClearWant = now;
          nodeClearAt = now;
          if (S) S.nodeClearAt = nodeClearAt;
          drawNodes();
          paintMapStat();
          // Always POST. A live socket that isn't actually delivering would leave
          // the cutoff only in this tab, and a refresh would draw every node again.
          fetch("/api/cmd", { method: "POST", headers: { "Content-Type": "application/json", "X-MESHtop": "1" }, body: JSON.stringify({ op: "clearNodes" }) });
        } else if (id === "showNodes") {
          nodeClearWant = 0;
          nodeClearAt = 0;
          if (S) S.nodeClearAt = 0;
          drawNodes();
          paintMapStat();
          fetch("/api/cmd", { method: "POST", headers: { "Content-Type": "application/json", "X-MESHtop": "1" }, body: JSON.stringify({ op: "showNodes" }) });
        }
      });
      return box;
    }
  });
  map.addControl(new ClearCtl({ position: "topright" }));
  installFilter();
  setTiles();
  drawNodes();
  ensureFx();
  drawStreaks();
  wakeMap();
}
// The map stays in the page when another tab is shown. Leaflet measured it at 0×0 while it was
// display:none, so the tiles stay grey until we tell it the pane has a size again.
function wakeMap() {
  if (!map) return;
  const fix = () => {
    if (!map) return;
    map.invalidateSize({ pan: false, animate: false });
    pokeMarkers();
  };
  requestAnimationFrame(fix);
  setTimeout(fix, 50);
  setTimeout(fix, 250);
}
window.addEventListener("resize", () => {
  if (map && screen === "map") {
    map.invalidateSize({ pan: false });
    let chosen = "";
    try { chosen = localStorage.getItem("meshtop-live-panel") || ""; } catch (e) {}
    if (!chosen && narrowMap() && livePanelOpen) {
      livePanelOpen = false;
      refreshMapLive();
    }
    applyLivePos();
  }
});
function defaultLiveFilter() {
  const types = {};
  for (const k of LIVE_NAMED) types[k] = true;
  return { types: types, extra: {}, source: "both", radius: false, channels: [], typeSnap: null };
}
function normChannel(name) {
  const s = String(name || "").trim();
  if (!s) return "";
  if (s.charAt(0) === "#") {
    const bare = s.slice(1).trim();
    if (!bare) return "";
    if (bare.toLowerCase() === "public") return "Public";
    return "#" + bare;
  }
  if (s.toLowerCase() === "public") return "Public";
  return s;
}
function loadLiveFilter() {
  const base = defaultLiveFilter();
  try {
    const j = JSON.parse(localStorage.getItem("meshtop-live-filter") || "null");
    if (!j) return base;
    if (j.types) for (const k of LIVE_NAMED) if (j.types[k] === false) base.types[k] = false;
    if (j.extra && typeof j.extra === "object") {
      for (const k of Object.keys(j.extra)) if (j.extra[k] === false) base.extra[k] = false;
    }
    if (j.source === "radio" || j.source === "corescope") base.source = j.source;
    base.radius = !!j.radius;
    if (Array.isArray(j.channels)) {
      const seen = {};
      for (const c of j.channels) {
        const name = normChannel(c);
        if (!name || seen[name.toLowerCase()]) continue;
        seen[name.toLowerCase()] = 1;
        base.channels.push(name);
      }
    }
    if (j.typeSnap && j.typeSnap.types) base.typeSnap = j.typeSnap;
  } catch (e) {}
  return base;
}
function saveLiveFilter() {
  try { localStorage.setItem("meshtop-live-filter", JSON.stringify(liveF)); } catch (e) {}
}
let liveF = loadLiveFilter();
function feedTypeKey(r) {
  const g = String((r && r.group) || "").toUpperCase();
  const lab = String((r && r.label) || "").toUpperCase();
  if (g === "ADVERT" || lab === "ADVERT") return "advert";
  if (g === "CHANNEL" || lab === "CHANNEL") return "channel";
  if (g === "DM" || lab === "DM" || lab === "TXT_MSG") return "direct";
  if (lab === "DATA" || lab === "GRP_DATA") return "data";
  if (g === "TRACE" || g === "PATH" || lab === "TRACE" || lab === "PATH") return "path";
  if (lab === "ACK") return "ack";
  return "other:" + (lab || g || "OTHER").toLowerCase();
}
function channelName(name) {
  const n = normChannel(name);
  if (!n) return "";
  const bare = n.replace(/^#/, "");
  if (/^\d+$/.test(bare)) {
    const idx = Number(bare);
    const radio = ((S && S.radio && S.radio.channels) || []).find((c) => Number(c.idx) === idx);
    const named = radio && normChannel(radio.name);
    if (named && !/^\d+$/.test(named.replace(/^#/, ""))) return named;
    return "slot " + bare;
  }
  return n;
}
function feedChannelName(r) {
  if (feedTypeKey(r) !== "channel") return "";
  const txt = String((r && r.txt) || "");
  const head = txt.split(": ")[0];
  return channelName(head);
}
function liveExtraKeys() {
  const seen = {};
  const keys = [];
  const add = (name) => {
    if (!name || seen[name]) return;
    seen[name] = 1;
    keys.push(name);
  };
  for (const r of (S && S.feed) || []) {
    const k = feedTypeKey(r);
    if (k.indexOf("other:") === 0) add(k.slice(6));
  }
  for (const name of Object.keys(liveF.extra || {})) add(name);
  keys.sort();
  return keys;
}
function liveTypeOn(key) {
  if (key.indexOf("other:") === 0) {
    const name = key.slice(6);
    if (liveF.extra[name] === false) return false;
    if (liveF.extra[name] === true) return true;
    // A type that shows up during a channel preset stays off until it is turned on.
    if (liveF.channels.length && liveAutoNarrow()) return false;
    return true;
  }
  return liveF.types[key] !== false;
}
function radioChannelNames() {
  const radio = ((S && S.radio && S.radio.channels) || []).slice();
  radio.sort((a, b) => {
    const an = channelName(a && a.name);
    const bn = channelName(b && b.name);
    if (an === "Public") return -1;
    if (bn === "Public") return 1;
    return (Number(a && a.idx) || 0) - (Number(b && b.idx) || 0);
  });
  const names = [];
  const seen = {};
  for (const c of radio) {
    const name = channelName(c && c.name);
    if (!name || seen[name.toLowerCase()]) continue;
    seen[name.toLowerCase()] = 1;
    names.push(name);
  }
  return names;
}
function heardChannelNames() {
  const own = {};
  for (const n of radioChannelNames()) own[n.toLowerCase()] = 1;
  const names = [];
  const seen = {};
  const add = (n) => {
    const name = channelName(n);
    if (!name || own[name.toLowerCase()] || seen[name.toLowerCase()]) return;
    seen[name.toLowerCase()] = 1;
    names.push(name);
  };
  for (const c of (S && S.channels) || []) add(c && c.name);
  for (const r of (S && S.feed) || []) add(feedChannelName(r));
  for (const c of liveF.channels) add(c);
  names.sort((a, b) => a.localeCompare(b));
  return names;
}
function liveChannelNames() {
  return radioChannelNames().concat(heardChannelNames());
}
function selectedChannels() {
  const want = {};
  for (const c of liveF.channels) want[c.toLowerCase()] = 1;
  return liveChannelNames().filter((n) => want[n.toLowerCase()]);
}
function liveAutoNarrow() {
  if (liveF.types.channel === false) return false;
  for (const k of LIVE_NAMED) if (k !== "channel" && liveF.types[k] !== false) return false;
  for (const k of Object.keys(liveF.extra)) if (liveF.extra[k] !== false) return false;
  return true;
}
function liveSummary() {
  const parts = [];
  const chans = selectedChannels();
  let on = 0;
  const total = LIVE_NAMED.length + liveExtraKeys().length;
  for (const k of LIVE_NAMED) if (liveF.types[k] !== false) on++;
  for (const name of liveExtraKeys()) if (liveF.extra[name] !== false) on++;
  if (on < total) parts.push(on + (on === 1 ? " type" : " types"));
  if (liveF.source === "radio") parts.push("radio");
  else if (liveF.source === "corescope") parts.push("scope");
  if (chans.length) parts.push(chans.join(", "));
  if (liveF.radius) parts.push("radius");
  return parts.join(" · ");
}
function liveHeader() {
  const summary = liveSummary();
  return "Live " + (liveMenuOpen ? "▴" : "▾") + (summary ? " · " + summary : "");
}
function setLiveMenu(open) {
  liveMenuOpen = !!open;
  if (!liveMenuOpen) liveChOpen = false;
  try { localStorage.setItem("meshtop-live-menu", liveMenuOpen ? "1" : "0"); } catch (e) {}
}
function liveSourceOk(r) {
  const src = liveF.source || "both";
  if (src === "both") return true;
  if (src === "radio") return radioRoute(r);
  if (src === "corescope") return !!(r && r.src === "corescope");
  return true;
}
function liveTouchesRadius(r) {
  const pts = [];
  for (const p of (r && r.pts) || []) if (Array.isArray(p)) pts.push(p);
  for (const lg of (r && r.legs) || []) {
    if (lg && Number.isFinite(Number(lg.lat)) && Number.isFinite(Number(lg.lon))) pts.push([Number(lg.lat), Number(lg.lon)]);
  }
  return packetTouchesRadius(pts, S && S.center, S && S.radiusMi);
}
function liveRowOk(r) {
  if (!liveTypeOn(feedTypeKey(r))) return false;
  if (!liveSourceOk(r)) return false;
  if (liveF.radius && !liveTouchesRadius(r)) return false;
  if (liveF.channels.length && feedTypeKey(r) === "channel") {
    const ch = feedChannelName(r);
    return !!ch && liveF.channels.some((c) => c.toLowerCase() === ch.toLowerCase());
  }
  return true;
}
function setLiveChannel(name, on) {
  name = normChannel(name);
  if (!name) return;
  const had = liveF.channels.length > 0;
  if (on) {
    if (!had) {
      liveF.typeSnap = { types: Object.assign({}, liveF.types), extra: Object.assign({}, liveF.extra) };
      for (const k of LIVE_NAMED) liveF.types[k] = k === "channel";
      for (const name of liveExtraKeys()) liveF.extra[name] = false;
    }
    if (!liveF.channels.some((c) => c.toLowerCase() === name.toLowerCase())) liveF.channels.push(name);
  } else {
    liveF.channels = liveF.channels.filter((c) => c.toLowerCase() !== name.toLowerCase());
    if (!liveF.channels.length && liveF.typeSnap && liveAutoNarrow()) {
      liveF.types = Object.assign({}, liveF.typeSnap.types);
      liveF.extra = Object.assign({}, liveF.typeSnap.extra);
      liveF.typeSnap = null;
    }
  }
  saveLiveFilter();
}
function setLiveType(key, on) {
  if (key.indexOf("other:") === 0) liveF.extra[key.slice(6)] = on;
  else if (LIVE_NAMED.indexOf(key) >= 0) liveF.types[key] = on;
  saveLiveFilter();
}
function setAllLiveTypes(on) {
  for (const k of LIVE_NAMED) liveF.types[k] = on;
  for (const name of liveExtraKeys()) liveF.extra[name] = on;
  saveLiveFilter();
}
function setChannelsOnly() {
  if (!liveF.typeSnap) liveF.typeSnap = { types: Object.assign({}, liveF.types), extra: Object.assign({}, liveF.extra) };
  for (const k of LIVE_NAMED) liveF.types[k] = k === "channel";
  for (const name of liveExtraKeys()) liveF.extra[name] = false;
  saveLiveFilter();
}
function setAllChannels(on) {
  if (!on) {
    const had = liveF.channels.slice();
    liveF.channels = [];
    if (had.length && liveF.typeSnap && liveAutoNarrow()) {
      liveF.types = Object.assign({}, liveF.typeSnap.types);
      liveF.extra = Object.assign({}, liveF.typeSnap.extra);
      liveF.typeSnap = null;
    }
    saveLiveFilter();
    return;
  }
  const names = liveChannelNames();
  if (!liveF.channels.length) setChannelsOnly();
  liveF.channels = names.slice();
  saveLiveFilter();
}
function paintLiveTypes() {
  const box = document.getElementById("livetypes");
  if (!box) return;
  const items = LIVE_NAMED.map((k) => [k, LIVE_LABEL[k]]).concat(liveExtraKeys().map((n) => ["other:" + n, n.toUpperCase()]));
  const keep = {};
  for (const [key, label] of items) {
    keep[key] = 1;
    let b = null;
    for (const el of box.querySelectorAll("button")) if (el.dataset.lt === key) b = el;
    if (!b) {
      b = document.createElement("button");
      b.type = "button";
      b.dataset.lt = key;
      b.textContent = label;
      box.appendChild(b);
    } else b.textContent = label;
    b.classList.toggle("on", liveTypeOn(key));
  }
  for (const el of Array.from(box.querySelectorAll("button"))) {
    if (!keep[el.dataset.lt]) el.remove();
  }
}
function paintLiveChannels() {
  const btn = document.getElementById("livechbtn");
  const chips = document.getElementById("livechchips");
  const menu = document.getElementById("livechmenu");
  const list = document.getElementById("livechlist");
  const q = document.getElementById("livechq");
  if (!btn || !chips || !list) return;
  const selected = selectedChannels();
  btn.textContent = selected.length ? selected.join(", ") : "All channels";
  btn.setAttribute("aria-expanded", liveChOpen ? "true" : "false");
  if (menu) menu.hidden = !liveChOpen;
  const have = {};
  for (const el of Array.from(chips.querySelectorAll("button"))) have[(el.dataset.ch || "").toLowerCase()] = el;
  const keepChip = {};
  for (const name of selected) {
    keepChip[name.toLowerCase()] = 1;
    let chip = have[name.toLowerCase()];
    if (!chip) {
      chip = document.createElement("button");
      chip.type = "button";
      chip.dataset.ch = name;
    }
    chip.textContent = name + " ×";
    chips.appendChild(chip);
  }
  for (const el of Array.from(chips.querySelectorAll("button"))) {
    if (!keepChip[(el.dataset.ch || "").toLowerCase()]) el.remove();
  }
  if (q && document.activeElement !== q) q.value = liveChQuery;
  const query = (q ? q.value : liveChQuery).trim().toLowerCase();
  const match = (n) => !query || n.toLowerCase().indexOf(query) >= 0;
  const radio = radioChannelNames().filter(match);
  const heardAll = heardChannelNames();
  const heard = heardAll.filter(match);
  const on = {};
  for (const c of liveF.channels) on[c.toLowerCase()] = 1;
  const frag = document.createDocumentFragment();
  const take = (name) => {
    let row = null;
    for (const el of list.querySelectorAll("[data-ch]")) {
      if ((el.dataset.ch || "").toLowerCase() === name.toLowerCase()) row = el;
    }
    if (!row) {
      row = document.createElement("button");
      row.type = "button";
      row.dataset.ch = name;
      row.innerHTML = "<span class='tick'></span><span class='nm'></span>";
    }
    row.querySelector(".nm").textContent = name;
    row.querySelector(".tick").textContent = on[name.toLowerCase()] ? "✓" : "";
    row.classList.toggle("on", !!on[name.toLowerCase()]);
    return row;
  };
  const head = (text) => {
    const h = document.createElement("div");
    h.className = "live-ch-sec";
    h.textContent = text;
    frag.appendChild(h);
  };
  if (radio.length) {
    head("On this radio");
    for (const name of radio) frag.appendChild(take(name));
  }
  if (heard.length) {
    head("Other channels heard (" + heardAll.length + ")");
    for (const name of heard) frag.appendChild(take(name));
  }
  if (!radio.length && !heard.length) {
    const empty = document.createElement("div");
    empty.className = "small";
    empty.textContent = query ? "No channels match." : "No channels yet.";
    frag.appendChild(empty);
  }
  list.replaceChildren(frag);
}
function paintLiveRows() {
  const list = document.getElementById("liverows");
  if (!list) return;
  const matched = ((S && S.feed) || []).filter(liveRowOk).slice(0, 6);
  const empty = (S.feed || []).length ? "Nothing matches this filter." : "Waiting for packets…";
  list.innerHTML = matched.map(feedRow).join("") || "<div class='small'>" + empty + "</div>";
}
function wireLiveFilter() {
  const root = document.getElementById("livefilter");
  if (!root || root.dataset.wired) return;
  root.dataset.wired = "1";
  const types = document.getElementById("livetypes");
  if (types) types.addEventListener("click", (ev) => {
    const b = ev.target.closest("button");
    if (!b || !b.dataset.lt) return;
    setLiveType(b.dataset.lt, !liveTypeOn(b.dataset.lt));
    refreshMapLive();
  });
  const src = document.getElementById("livesrc");
  if (src) src.addEventListener("click", (ev) => {
    const b = ev.target.closest("[data-src]");
    if (!b) return;
    liveF.source = b.dataset.src === "radio" || b.dataset.src === "corescope" ? b.dataset.src : "both";
    saveLiveFilter();
    refreshMapLive();
  });
  root.addEventListener("click", (ev) => {
    const b = ev.target.closest("[data-act]");
    if (!b || !root.contains(b)) return;
    if (b.dataset.act === "types-all") setAllLiveTypes(true);
    else if (b.dataset.act === "types-none") setAllLiveTypes(false);
    else if (b.dataset.act === "ch-all") setAllChannels(true);
    else if (b.dataset.act === "ch-none") setAllChannels(false);
    else return;
    refreshMapLive();
  });
  const rad = document.getElementById("liveradius");
  if (rad) rad.addEventListener("change", () => {
    liveF.radius = !!rad.checked;
    saveLiveFilter();
    refreshMapLive();
  });
  const chBtn = document.getElementById("livechbtn");
  if (chBtn) chBtn.addEventListener("click", () => {
    liveChOpen = !liveChOpen;
    paintLiveChannels();
  });
  const chips = document.getElementById("livechchips");
  if (chips) chips.addEventListener("click", (ev) => {
    const b = ev.target.closest("[data-ch]");
    if (!b) return;
    setLiveChannel(b.dataset.ch, false);
    refreshMapLive();
  });
  const list = document.getElementById("livechlist");
  if (list) list.addEventListener("click", (ev) => {
    const b = ev.target.closest("[data-ch]");
    if (!b) return;
    const name = b.dataset.ch;
    const on = !liveF.channels.some((c) => c.toLowerCase() === name.toLowerCase());
    setLiveChannel(name, on);
    refreshMapLive();
  });
  const q = document.getElementById("livechq");
  if (q) q.addEventListener("input", () => {
    liveChQuery = q.value;
    paintLiveChannels();
  });
  if (!window.__liveMenuDoc) {
    window.__liveMenuDoc = 1;
    document.addEventListener("keydown", (ev) => {
      if ((ev.key !== "Escape" && ev.key !== "Esc") || !liveMenuOpen) return;
      setLiveMenu(false);
      refreshMapLive();
    });
    document.addEventListener("pointerdown", (ev) => {
      if (!liveMenuOpen) return;
      const pop = document.getElementById("livefilter");
      const toggle = document.getElementById("feedtoggle");
      if (toggle && toggle.contains(ev.target)) return;
      if (pop && pop.contains(ev.target)) {
        const menu = document.getElementById("livechmenu");
        const opener = document.getElementById("livechbtn");
        if (liveChOpen && menu && !menu.contains(ev.target) && opener && !opener.contains(ev.target)) {
          liveChOpen = false;
          paintLiveChannels();
        }
        return;
      }
      setLiveMenu(false);
      refreshMapLive();
    });
  }
}
function loadMapView() {
  try {
    const j = JSON.parse(localStorage.getItem("meshtop-map-view") || "null");
    if (!j) return null;
    const lat = Number(j.lat), lng = Number(j.lng), zoom = Number(j.zoom);
    if (!Number.isFinite(lat) || !Number.isFinite(lng) || !Number.isFinite(zoom)) return null;
    if (Math.abs(lat) > 90 || Math.abs(lng) > 180) return null;
    return { lat: lat, lng: lng, zoom: zoom };
  } catch (e) { return null; }
}
function saveMapView() {
  if (!map) return;
  const c = map.getCenter();
  try { localStorage.setItem("meshtop-map-view", JSON.stringify({ lat: c.lat, lng: c.lng, zoom: map.getZoom() })); } catch (e) {}
}
function refreshMapLive() {
  if (!S || !mapReady || screen !== "map") return;
  drawNodes();
  drawStreaks();
  const feed = document.getElementById("mapfeed");
  if (feed) {
    const panelClosed = !livePanelOpen;
    feed.classList.toggle("panel-closed", panelClosed);
    feed.classList.toggle("under-filter", !!(mapF && mapF.open));
    feed.classList.toggle("menu-open", !!liveMenuOpen && !panelClosed);
    feed.classList.toggle("ch-open", !!liveMenuOpen && !!liveChOpen && !panelClosed);
    const wrap = document.getElementById("mapwrap");
    if (wrap) wrap.classList.toggle("menu-open", !!liveMenuOpen);
    // Keep the Live button and the filter controls. Replacing them on a packet tick ate the click.
    let body = feed.querySelector(".map-feed-body");
    let toggle = document.getElementById("feedtoggle");
    if (!body || !toggle || !document.getElementById("livefilter")) {
      feed.innerHTML = "<div class='feed-head' id='feedhead'><button type='button' id='feedcollapse' class='feed-collapse' aria-label='Collapse live'>▾</button><button type='button' id='feedtoggle' class='feed-toggle'></button><span id='feedcount' class='feed-count' hidden></span><button type='button' id='liveactivity' class='feed-act'>Open in Activity</button><button type='button' id='feedhide' class='feed-hide'>Hide</button></div><div class='map-feed-body'>" +
        "<div class='live-pop' id='livefilter'>" +
        "<div class='live-tools'><span class='live-k'>Types</span><button type='button' data-act='types-all'>All</button><button type='button' data-act='types-none'>None</button></div>" +
        "<div class='live-chips' id='livetypes'></div>" +
        "<div class='live-k'>Source</div>" +
        "<div class='live-seg' id='livesrc'><button type='button' data-src='radio'>Radio-heard</button><button type='button' data-src='corescope'>CoreScope</button><button type='button' data-src='both'>Both</button></div>" +
        "<label class='live-check'><input id='liveradius' type='checkbox'><span>In radius</span></label>" +
        "<div class='live-k'>Channels</div>" +
        "<div class='live-ch-wrap'>" +
        "<button type='button' id='livechbtn' class='live-ch-btn'>All channels</button>" +
        "<div class='live-ch-chips' id='livechchips'></div>" +
        "<div class='live-ch-menu' id='livechmenu' hidden>" +
        "<input type='search' id='livechq' placeholder='Search channels' autocomplete='off'>" +
        "<div class='live-tools'><button type='button' data-act='ch-all'>All</button><button type='button' data-act='ch-none'>None</button></div>" +
        "<div class='live-ch-list' id='livechlist'></div></div></div>" +
        "</div><div id='liverows'></div></div>";
      toggle = document.getElementById("feedtoggle");
      if (toggle) toggle.onclick = () => {
        if (liveJustDragged) return;
        if (!livePanelOpen) {
          livePanelOpen = true;
          noteLiveSeen();
          try { localStorage.setItem("meshtop-live-panel", "1"); } catch (e) {}
          refreshMapLive();
          return;
        }
        setLiveMenu(!liveMenuOpen);
        refreshMapLive();
      };
      const collapse = document.getElementById("feedcollapse");
      if (collapse) collapse.onclick = (ev) => {
        ev.stopPropagation();
        noteLiveSeen();
        livePanelOpen = !livePanelOpen;
        if (!livePanelOpen) setLiveMenu(false);
        try { localStorage.setItem("meshtop-live-panel", livePanelOpen ? "1" : "0"); } catch (e) {}
        refreshMapLive();
      };
      wireLiveDrag();
      const hide = document.getElementById("feedhide");
      if (hide) hide.onclick = () => {
        noteLiveSeen();
        livePanelOpen = false;
        setLiveMenu(false);
        try { localStorage.setItem("meshtop-live-panel", "0"); } catch (e) {}
        refreshMapLive();
      };
      const act = document.getElementById("liveactivity");
      if (act) act.onclick = (ev) => {
        ev.preventDefault();
        ev.stopPropagation();
        show("activity");
      };
      wireLiveFilter();
    }
    if (toggle) {
      if (!livePanelOpen) {
        const summary = liveSummary();
        toggle.textContent = "Live" + (summary ? " · " + summary : "");
      } else toggle.textContent = liveHeader();
    }
    const count = document.getElementById("feedcount");
    if (count) {
      const n = liveNewCount();
      count.hidden = !n;
      count.textContent = n ? String(n) : "";
    }
    const chev = document.getElementById("feedcollapse");
    if (chev) {
      chev.textContent = livePanelOpen ? "▾" : "▸";
      chev.setAttribute("aria-label", livePanelOpen ? "Collapse live" : "Expand live");
    }
    applyLivePos();
    const src = document.getElementById("livesrc");
    if (src) src.querySelectorAll("[data-src]").forEach((b) => b.classList.toggle("on", b.dataset.src === (liveF.source || "both")));
    const rad = document.getElementById("liveradius");
    if (rad && document.activeElement !== rad) rad.checked = !!liveF.radius;
    paintLiveTypes();
    paintLiveChannels();
    paintLiveRows();
  }
  const stat = document.getElementById("mapstat");
  if (stat) {
    paintMapStat();
  }
}
function renderMap() {
  ensureMap();
  setTiles();
  refreshMapLive();
  paintTracePick();
  paintMapTrace();
}
let tileStyle = "";
function setTiles() {
  if (!map) return;
  const style = (S.settings && S.settings.mapStyle) || "dark";
  if (style === tileStyle && (style === "none" || tileLayer)) return;
  tileStyle = style;
  if (tileLayer) { map.removeLayer(tileLayer); tileLayer = null; }
  document.body.classList.toggle("map-dark", style === "dark");
  if (style === "none") return;
  tileLayer = L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
    attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>',
    maxZoom: 19
  }).addTo(map);
}
const nodeMarkers = new Map();
const obsMarkers = new Map();
const streakLines = new Map();
const popupOpts = { autoClose: true, closeOnClick: true, autoPan: false };
const NODE_DISC = "#667b89";
const NODE_PX = 32;
let pinPxNow = NODE_PX;
function pinPxForZoom(z) {
  if (z <= 5) return 14;
  if (z <= 7) return 18;
  if (z <= 9) return 24;
  return NODE_PX;
}
function fnv1a(str) {
  let h = 0x811c9dc5;
  for (let i = 0; i < str.length; i++) {
    h ^= str.charCodeAt(i);
    h = Math.imul(h, 0x01000193);
  }
  return h >>> 0;
}
function nameColor(name) {
  return "hsl(" + (fnv1a(name || "?") % 360) + " 60% 50%)";
}
function initials(name) {
  const words = String(name || "").trim().split(/\s+/).filter(Boolean);
  if (!words.length) return "?";
  const chars = (w) => Array.from(w);
  const first = chars(words[0])[0] || "?";
  if (words.length === 1) return first;
  return first + (chars(words[words.length - 1])[0] || "");
}
function stationKind(role) {
  if (role === "repeater") return "repeater";
  if (role === "companion" || role === "chat") return "companion";
  if (role === "room" || role === "room_server") return "room";
  if (role === "sensor") return "sensor";
  if (role === "observer") return "observer";
  return "unknown";
}
function glyph(kind) {
  if (kind === "repeater") {
    return "<svg viewBox='0 0 24 24'><path d='M7.6 9.1a4.2 4.2 0 0 0 0 5.8M4.6 6.2a8 8 0 0 0 0 11.6M16.4 9.1a4.2 4.2 0 0 1 0 5.8M19.4 6.2a8 8 0 0 1 0 11.6' fill='none' stroke='#fff' stroke-width='1.6' stroke-linecap='round'/><path d='M12 13.2 9.4 19.4h5.2z' fill='#fff'/></svg>";
  }
  if (kind === "room") {
    return "<svg viewBox='0 0 24 24'><circle cx='12' cy='7.2' r='2.2' fill='#fff'/><path d='M7.4 18.6v-1c0-2 2-3.4 4.6-3.4s4.6 1.4 4.6 3.4v1z' fill='#fff'/><circle cx='6.1' cy='9.2' r='1.5' fill='#fff'/><circle cx='17.9' cy='9.2' r='1.5' fill='#fff'/><path d='M3.4 18.2v-.5c0-1.4 1.2-2.4 2.7-2.6M20.6 18.2v-.5c0-1.4-1.2-2.4-2.7-2.6' fill='none' stroke='#fff' stroke-width='1.5' stroke-linecap='round'/></svg>";
  }
  if (kind === "sensor") {
    return "<svg viewBox='0 0 24 24'><rect x='7.5' y='7.5' width='9' height='9' rx='1' fill='none' stroke='#fff' stroke-width='1.6'/><rect x='10.2' y='10.2' width='3.6' height='3.6' fill='#fff'/><path d='M9.2 7.5V4.6M12 7.5V4.6M14.8 7.5V4.6M9.2 19.4v-2.9M12 19.4v-2.9M14.8 19.4v-2.9M7.5 9.2H4.6M7.5 12H4.6M7.5 14.8H4.6M19.4 9.2H16.5M19.4 12H16.5M19.4 14.8H16.5' fill='none' stroke='#fff' stroke-width='1.4' stroke-linecap='round'/></svg>";
  }
  if (kind === "observer") {
    return "<svg viewBox='0 0 24 24'><ellipse cx='12' cy='12' rx='7' ry='4.2' fill='none' stroke='#fff' stroke-width='1.7'/><circle cx='12' cy='12' r='2' fill='#fff'/></svg>";
  }
  return "<span class='node-q'>?</span>";
}
function badge(kind, name, hit, scopeOnly, pathOnly) {
  const bg = kind === "companion" ? nameColor(name || "Companion") : NODE_DISC;
  const inner = kind === "companion" ? esc(initials(name)) : glyph(kind);
  const extra = (hit ? " hit" : "") + (scopeOnly ? " scope-only" : "") + (pathOnly ? " path-only" : "");
  return "<span class='node-badge" + (kind === "companion" ? " initials" : "") + extra + "' data-kind='" + kind + "' style='background:" + bg + "'>" + inner + "</span>";
}
function markerIcon(html) {
  const px = pinPxNow;
  return L.divIcon({
    className: "node-pin",
    html: html,
    iconSize: [px, px],
    iconAnchor: [px / 2, px / 2],
    popupAnchor: [0, -px / 2]
  });
}
function applyPinSize() {
  if (!map) return;
  const px = pinPxForZoom(map.getZoom());
  if (px === pinPxNow && map._pinReady) return;
  pinPxNow = px;
  map._pinReady = true;
  const box = map.getContainer();
  if (box) box.style.setProperty("--pin-font", Math.max(9, Math.round(px * 0.42)) + "px");
  const redo = (m) => { if (m && m._meshIcon) m.setIcon(markerIcon(m._meshIcon)); };
  nodeMarkers.forEach(redo);
  obsMarkers.forEach(redo);
}
function ensurePathsPane() {
  if (!map || map.getPane("paths")) return;
  const pane = map.createPane("paths");
  // Above the marker pane (600) so a hop line is not covered by the station disc.
  // pointer-events stay off, so the disc underneath remains the click target.
  pane.style.zIndex = "625";
  pane.style.pointerEvents = "none";
}
function installLegend() {
  if (!map || map._meshLegend) return;
  const Legend = L.Control.extend({
    options: { position: "bottomright" },
    onAdd: function () {
      const el = L.DomUtil.create("div", "map-legend");
      const rows = [
        ["repeater", "Repeater", ""],
        ["companion", "Companion", "Ada"],
        ["room", "Room server", ""],
        ["sensor", "Sensor", ""],
        ["observer", "Observer", ""],
        ["unknown", "Unknown", ""]
      ];
      el.innerHTML = rows.map(([k, label, name]) =>
        "<button type='button' class='leg-row" + (mapF.types[k] === false ? " off" : "") + "' data-kind='" + k + "'>" + badge(k, name) + "<span>" + label + "</span></button>").join("");
      L.DomEvent.disableClickPropagation(el);
      L.DomEvent.on(el, "click", (ev) => {
        const row = ev.target.closest && ev.target.closest("[data-kind]");
        if (!row) return;
        L.DomEvent.stop(ev);
        mapF.types[row.dataset.kind] = mapF.types[row.dataset.kind] === false;
        applyMapFilter();
        paintFilter();
      });
      return el;
    }
  });
  map._meshLegend = new Legend();
  map.addControl(map._meshLegend);
}
function tracePinPane() {
  if (!map) return null;
  if (!map.getPane("tracepins")) {
    const pane = map.createPane("tracepins");
    pane.style.zIndex = "635";
  }
  return map.getPane("tracepins");
}
function syncTracePane(m, iconHtml) {
  if (!map || !m || !m.getElement) return;
  const el = m.getElement();
  if (!el) return;
  const on = String(iconHtml || "").indexOf("trace-on") >= 0 || String(iconHtml || "").indexOf("trace-start") >= 0;
  const pane = on ? tracePinPane() : map.getPane("markerPane");
  if (pane && el.parentNode !== pane) pane.appendChild(el);
}
function keepMarker(markers, layer, key, ll, iconHtml, html) {
  let m = markers.get(key);
  if (!m) {
    m = L.marker(ll, { icon: markerIcon(iconHtml), keyboard: true }).bindPopup(html, popupOpts);
    m._meshHtml = html;
    m._meshIcon = iconHtml;
    m._meshKey = key;
    m.on("click", () => {
      if (autoBusy()) return;
      if (!tracePick && !canExtendMapTrace() && !cardAuto()) return;
      m.closePopup();
      onTraceMarker(m._meshKey);
    });
    m.addTo(layer);
    markers.set(key, m);
    syncTracePane(m, iconHtml);
    return;
  }
  const at = m.getLatLng();
  if (!at || Math.abs(at.lat - ll[0]) > 1e-7 || Math.abs(at.lng - ll[1]) > 1e-7) m.setLatLng(ll);
  if (m._meshIcon !== iconHtml) {
    m._meshIcon = iconHtml;
    m.setIcon(markerIcon(iconHtml));
  }
  if (m._meshHtml !== html) {
    m._meshHtml = html;
    m.setPopupContent(html);
  }
  syncTracePane(m, iconHtml);
}
const HEARD_MS = { "15m": 15 * 60000, "1h": 3600000, "6h": 6 * 3600000, "24h": 86400000, "7d": 7 * 86400000 };
function defaultMapFilter() {
  return {
    open: false,
    types: { companion: true, repeater: true, room: true, sensor: true, observer: true, unknown: true },
    source: "both",
    heard: "all",
    paths: true,
    radioPaths: false,
    radius: "area",
    q: ""
  };
}
let mapF = defaultMapFilter();
let zoomedFor = null;
function loadMapFilter() {
  const base = defaultMapFilter();
  try {
    const j = JSON.parse(localStorage.getItem("meshtop-map-filter") || "null");
    if (!j) return base;
    base.open = !!j.open;
    base.source = j.source || "both";
    base.heard = j.heard || "all";
    base.paths = j.paths !== false;
    base.radioPaths = !!j.radioPaths;
    base.radius = j.radius === "all" ? "all" : "area";
    base.q = typeof j.q === "string" ? j.q : "";
    if (j.types) for (const k of Object.keys(base.types)) if (j.types[k] === false) base.types[k] = false;
  } catch (e) {}
  return base;
}
function saveMapFilter() {
  try { localStorage.setItem("meshtop-map-filter", JSON.stringify(mapF)); } catch (e) {}
}
mapF = loadMapFilter();
function sourceOk(src) {
  if (!mapF.source || mapF.source === "both") return true;
  return src === mapF.source || src === "both";
}
function heardOk(last) {
  const win = HEARD_MS[mapF.heard] || 0;
  if (!win) return true;
  const now = (S && S.now) ? Number(S.now) : Date.now();
  return !!last && now - Number(last) <= win;
}
function inArea(ll) {
  if (mapF.radius !== "area") return true;
  const c = (S && S.center) || [0, 0];
  return miles(c, ll) <= ((S && S.radiusMi) || 30);
}
function queryHit(name, key) {
  const q = (mapF.q || "").trim().toLowerCase();
  if (!q) return false;
  const n = (name || "").toLowerCase();
  const k = (key || "").toLowerCase();
  return n.indexOf(q) >= 0 || (k && k.indexOf(q) === 0);
}
function radioRoute(r) {
  if (!r) return false;
  // Source wins. A CoreScope copy is not radio-heard just because a hop is named like the radio.
  if (r.src === "corescope" || r.src === "demo") return false;
  if (r.src === "radio") return true;
  if (/your radio/i.test(r.obs || "")) return true;
  if (r.legs && r.legs.some((l) => /your radio/i.test(l.name || ""))) return true;
  return false;
}
let shownKeys = new Set();
let shownPts = [];
function selfRadio() {
  return (S && S.radio && S.radio.selfKey) ? S.radio : null;
}
function isSelfKey(key) {
  const r = selfRadio();
  if (!r || !key) return false;
  return String(key).toLowerCase() === String(r.selfKey).toLowerCase();
}
function finiteLL(ll) {
  return Array.isArray(ll) && Number.isFinite(ll[0]) && Number.isFinite(ll[1]) && Math.abs(ll[0]) <= 90 && Math.abs(ll[1]) <= 180 && !(ll[0] === 0 && ll[1] === 0);
}
function radioVisible(n) {
  const src = n[6] || "";
  if (src !== "radio" && src !== "both") return false;
  const last = Number(n[5]) || 0;
  return nodeFresh(last) && heardOk(last);
}
function scopeVisible(n) {
  const src = n[6] || "";
  if (src !== "corescope" && src !== "both") return false;
  const t = Number(n[7]) || 0;
  // Directory presence is not activity. scopeLast is a CoreScope packet or advert.
  if (!t) return false;
  return nodeFresh(t) && heardOk(t);
}
function contactVisible(n) {
  if ((n[6] || "") !== "contact") return false;
  if ((mapF.source || "both") === "corescope") return false;
  // A contact has no radio-hear time. The heard window does not hide it.
  // Clear nodes still does, using the Pi clock stored when it was first known.
  return nodeFresh(Number(n[8]) || 0);
}
function showMode(n) {
  const src = mapF.source || "both";
  const radio = radioVisible(n);
  const scope = scopeVisible(n);
  if (src === "radio") return radio ? "radio" : (contactVisible(n) ? "contact" : "");
  if (src === "corescope") return scope ? "scope" : "";
  if (radio) return "radio";
  if (scope) return "scope";
  if (contactVisible(n)) return "contact";
  return "";
}
function pinMode(n) {
  if (radioVisible(n)) return "radio";
  if (scopeVisible(n)) return "scope";
  return "path";
}
// Vertices of a radio-heard packet. Source Radio-heard uses only these routes.
// Inside radius does not clip them. CoreScope-only routes never add pins.
function radioPathPinKeys() {
  const keys = new Set();
  if (!S || (mapF && mapF.source === "corescope")) return keys;
  for (const r of S.feed || []) {
    if (!radioRoute(r) || !traceVisible(r)) continue;
    for (const lg of r.legs || []) {
      if (lg && lg.key) keys.add(String(lg.key).toLowerCase());
    }
  }
  return keys;
}
function nodePasses(n, pinKeys) {
  if (!n || !n[0]) return false;
  const kind = stationKind(n[2]);
  const ll = [n[3], n[4]];
  if (!finiteLL(ll) || mapF.types[kind] === false) return false;
  if (isSelfKey(n[0])) return true;
  if (pinKeys && pinKeys.has(String(n[0]).toLowerCase())) return true;
  if (!inArea(ll)) return false;
  return showMode(n) !== "";
}
function rememberShown(key, ll) {
  if (key) shownKeys.add(key);
  if (finiteLL(ll)) shownPts.push({ lat: ll[0], lon: ll[1] });
}
function pointInside(leg) {
  if (!leg || !Number.isFinite(Number(leg.lat)) || !Number.isFinite(Number(leg.lon))) return false;
  if (!mapF || mapF.radius !== "area") return true;
  return inArea([Number(leg.lat), Number(leg.lon)]);
}
function pointShown(leg) {
  if (!leg) return false;
  if (leg.key && (shownKeys.has(leg.key) || isSelfKey(leg.key))) return true;
  const lat = Number(leg.lat), lon = Number(leg.lon);
  if (!Number.isFinite(lat)) return false;
  for (const p of shownPts) {
    if (Math.abs(p.lat - lat) < 0.002 && Math.abs(p.lon - lon) < 0.002) return true;
  }
  return false;
}
function pathRouteOk(r) {
  if (!r || !mapF.paths) return false;
  if ((mapF.radioPaths || mapF.source === "radio") && !radioRoute(r)) return false;
  if (mapF.source === "corescope" && radioRoute(r)) return false;
  return true;
}
// Source and Where:
//   Radio-heard: only packets this radio heard, full path and origin, inside or outside the circle.
//   Radio + CoreScope, Everywhere: every route, full path.
//   Radio + CoreScope, Inside radius: CoreScope stays in the circle. A radio-heard packet keeps its whole path.
function pathSegments(r) {
  if (!pathRouteOk(r)) return [];
  const legs = Array.isArray(r.legs) && r.legs.length >= 2
    ? r.legs
    : (r.pts || []).map((p) => ({ lat: p[0], lon: p[1], dash: false, name: "", key: "" }));
  const heardHere = radioRoute(r);
  const out = [];
  for (let i = 1; i < legs.length; i++) {
    const a = legs[i - 1], b = legs[i];
    if (!Number.isFinite(Number(a.lat)) || !Number.isFinite(Number(a.lon))) continue;
    if (!Number.isFinite(Number(b.lat)) || !Number.isFinite(Number(b.lon))) continue;
    if (!heardHere) {
      if (!pointInside(a) || !pointInside(b)) continue;
      if (!pointShown(a) || !pointShown(b)) continue;
    }
    out.push({ a, b, dash: !!b.dash });
  }
  return out;
}
function pathAllowed(r) {
  return pathSegments(r).length > 0;
}
function nodeFresh(last) {
  // Heard window never cancels a clear. Show all is the only path back to 0.
  let cut = nodeClearAt || 0;
  if (nodeClearWant != null && nodeClearWant > cut) cut = nodeClearWant;
  if (!cut) return true;
  let t = Number(last) || 0;
  if (t > 0 && t < 1e11) t *= 1000; // a device clock left in seconds
  if (!t) return false;
  const now = (S && Number(S.now)) || 0;
  // More than half a minute ahead of the Pi is a radio clock, not a new advert.
  if (now && t > now + 30000) return false;
  return t > cut;
}
function applyMapFilter() {
  saveMapFilter();
  syncFilterUi();
  if (mapReady) {
    drawNodes();
    drawStreaks();
    paintMapStat();
  }
}
function syncFilterUi() {
  const root = document.getElementById("mapfilter");
  if (root) {
    root.classList.toggle("open", !!mapF.open);
    root.querySelectorAll("[data-kind]").forEach((b) => b.classList.toggle("on", mapF.types[b.dataset.kind] !== false));
  }
  const leg = document.querySelector(".map-legend");
  if (leg) leg.querySelectorAll("[data-kind]").forEach((b) => b.classList.toggle("off", mapF.types[b.dataset.kind] === false));
}
function paintFilter() {
  const el = document.getElementById("mapfilter");
  if (!el) return;
  const types = [["companion", "Companion"], ["repeater", "Repeater"], ["room", "Room"], ["sensor", "Sensor"], ["observer", "Observer"], ["unknown", "?"]];
  const heard = [["all", "Any time"], ["15m", "15 min"], ["1h", "1 hour"], ["6h", "6 hours"], ["24h", "24 hours"], ["7d", "7 days"]];
  el.classList.toggle("open", !!mapF.open);
  const feed = document.getElementById("mapfeed");
  if (feed) feed.classList.toggle("under-filter", !!mapF.open);
  el.innerHTML = "<button type='button' id='mapfilterbtn'>" + (mapF.open ? "Filter ▴" : "Filter ▾") + "</button>" +
    "<div class='body'>" +
    "<div class='map-legend kinds'>" + types.map(([k, lab]) => "<button type='button' data-kind='" + k + "' class='leg-row" + (mapF.types[k] !== false ? " on" : "") + "'>" + badge(k, k === "companion" ? "Ada" : "") + "<span>" + lab + "</span></button>").join("") + "</div>" +
    "<label>Source<select id='mapsrc'>" + ["both", "radio", "corescope"].map((s) => "<option value='" + s + "'" + (mapF.source === s ? " selected" : "") + ">" + (s === "both" ? "Radio + CoreScope" : s === "radio" ? "Radio-heard" : "CoreScope") + "</option>").join("") + "</select></label>" +
    "<label>Heard<select id='mapheard'>" + heard.map(([v, lab]) => "<option value='" + v + "'" + (mapF.heard === v ? " selected" : "") + ">" + lab + "</option>").join("") + "</select></label>" +
    "<label class='chk'><input id='mappaths' type='checkbox'" + (mapF.paths ? " checked" : "") + "> Path lines</label>" +
    "<label class='chk'><input id='mapradio' type='checkbox'" + (mapF.radioPaths ? " checked" : "") + "> Radio paths only</label>" +
    "<label>Where<select id='mapradius'><option value='area'" + (mapF.radius !== "all" ? " selected" : "") + ">Inside radius</option><option value='all'" + (mapF.radius === "all" ? " selected" : "") + ">Everywhere</option></select></label>" +
    "<input id='mapq' placeholder='Name or key prefix' value='" + esc(mapF.q || "") + "'>" +
    "</div>";
}
function installFilter() {
  if (!map || document.getElementById("mapfilter")) return;
  const el = L.DomUtil.create("div", "map-filter", document.getElementById("mapwrap") || map.getContainer());
  el.id = "mapfilter";
  L.DomEvent.disableClickPropagation(el);
  L.DomEvent.disableScrollPropagation(el);
  paintFilter();
  el.addEventListener("click", (ev) => {
    if (ev.target.id === "mapfilterbtn") {
      mapF.open = !mapF.open;
      paintFilter();
      saveMapFilter();
      return;
    }
    const b = ev.target.closest && ev.target.closest("[data-kind]");
    if (!b) return;
    mapF.types[b.dataset.kind] = mapF.types[b.dataset.kind] === false;
    applyMapFilter();
    paintFilter();
  });
  el.addEventListener("change", (ev) => {
    const t = ev.target;
    if (t.id === "mapsrc") mapF.source = t.value;
    else if (t.id === "mapheard") mapF.heard = t.value;
    else if (t.id === "mappaths") mapF.paths = t.checked;
    else if (t.id === "mapradio") mapF.radioPaths = t.checked;
    else if (t.id === "mapradius") mapF.radius = t.value;
    else return;
    applyMapFilter();
  });
  el.addEventListener("input", (ev) => {
    if (ev.target.id !== "mapq") return;
    mapF.q = ev.target.value;
    saveMapFilter();
    if (mapReady) { drawNodes(); paintMapStat(); }
  });
}
function dropMissing(markers, layer, seen) {
  for (const [key, m] of markers) {
    if (seen.has(key)) continue;
    layer.removeLayer(m);
    markers.delete(key);
  }
}
function pokeMarkers() {
  const poke = (m) => { try { if (m && m.update) m.update(); } catch (e) {} };
  nodeMarkers.forEach(poke);
  obsMarkers.forEach(poke);
}
function sweepOrphanPins() {
  if (!map) return;
  const pane = map.getPane("markerPane");
  if (!pane) return;
  const live = new Set();
  nodeMarkers.forEach((m) => { if (m._icon) live.add(m._icon); });
  obsMarkers.forEach((m) => { if (m._icon) live.add(m._icon); });
  pane.querySelectorAll(".node-pin").forEach((el) => { if (!live.has(el)) el.remove(); });
}
function drawNodes() {
  if (!layerNodes || !layerObs) return;
  const center = S.center || [0, 0];
  const seen = new Set();
  const hits = [];
  shownKeys = new Set();
  shownPts = [];
  const pinKeys = radioPathPinKeys();
  for (const n of nodes) {
    const key = n[0];
    if (!key) continue;
    const role = n[2];
    const kind = stationKind(role);
    const name = n[1] || key.slice(0, 8);
    const ll = [n[3], n[4]];
    if (!nodePasses(n, pinKeys)) continue;
    const onPath = pinKeys.has(String(key).toLowerCase());
    const mode = isSelfKey(key) ? "radio" : (onPath ? pinMode(n) : showMode(n));
    seen.add(key);
    rememberShown(key, ll);
    const hit = queryHit(name, key);
    if (hit) hits.push(ll);
    const dist = miles(center, ll).toFixed(1);
    const via = mode === "scope" ? "CoreScope" : mode === "path" ? "on a radio path" : mode === "contact" ? "contact" : "radio";
    let icon = badge(kind, name, hit, mode === "scope", mode === "path");
    icon = traceMarkIcon(icon, key);
    const html = "<b>" + esc(name) + "</b><br>" + esc(role) + " · " + via + " · " + dist + " mi" +
      "<br><button class='btn' onclick=\"watchNode('" + esc(key) + "','" + esc(name).replace(/'/g, "") + "',true," +
      ((S.myNodes || []).some((n) => n.key === key) ? "false" : "true") + ")\">" +
      ((S.myNodes || []).some((n) => n.key === key) ? "Unwatch" : "Watch") + "</button>";
    keepMarker(nodeMarkers, layerNodes, key, ll, icon, html);
  }
  const self = selfRadio();
  let haveSelf = false;
  for (const k of seen) if (isSelfKey(k)) haveSelf = true;
  if (self && !haveSelf && mapF.types.companion !== false) {
    let ll = null;
    if (self.hasLoc && finiteLL([self.lat, self.lon])) ll = [Number(self.lat), Number(self.lon)];
    else if (finiteLL(center)) ll = center.slice();
    if (ll) {
      const name = self.selfName || "Your radio";
      const html = "<b>" + esc(name) + "</b><br>companion";
      keepMarker(nodeMarkers, layerNodes, self.selfKey, ll, traceMarkIcon(badge("companion", name, false), self.selfKey), html);
      seen.add(self.selfKey);
      rememberShown(self.selfKey, ll);
    }
  }
  dropMissing(nodeMarkers, layerNodes, seen);
  const seenObs = new Set();
  for (const o of S.observers || []) {
    if (!o.hasLoc) continue;
    if (!nodeFresh(o.last) || mapF.types.observer === false || !sourceOk("corescope") || !heardOk(o.last) || !inArea([o.lat, o.lon])) continue;
    const key = o.id || o.name || (o.lat + "," + o.lon);
    seenObs.add(key);
    rememberShown(key, [o.lat, o.lon]);
    const hit = queryHit(o.name, key);
    if (hit) hits.push([o.lat, o.lon]);
    const html = "<b>" + esc(o.name) + "</b><br>observer · " + (o.pkh || 0) + "/h";
    keepMarker(obsMarkers, layerObs, key, [o.lat, o.lon], badge("observer", o.name, hit), html);
  }
  dropMissing(obsMarkers, layerObs, seenObs);
  const q = (mapF.q || "").trim();
  if (q !== zoomedFor) {
    zoomedFor = q;
    if (q && hits.length === 1) map.setView(hits[0], Math.max(map.getZoom(), 13), { animate: true });
    else if (q && hits.length > 1) map.fitBounds(L.latLngBounds(hits), { padding: [48, 48], maxZoom: 12, animate: true });
  }
  if (map) map.getContainer().dataset.nodes = String(layerNodes.getLayers().length);
  sweepOrphanPins();
  pokeMarkers();
  applyPinSize();
  paintMapStat();
}
window.watchNode = (key, name, mine, on) => {
  const enable = on !== false;
  if (mine) send({ op: "mynode", key, name, on: enable });
  else send({ op: "mention", key, name, on: enable });
  toast(enable ? "Watching " + name : "Stopped watching " + name, name);
};
function drawnPaths() {
  let n = streakAnims.filter((a) => !a.revealed).length;
  if (layerStreaks) {
    layerStreaks.eachLayer((g) => {
      let segs = 0;
      if (g.eachLayer) g.eachLayer((l) => { if (l instanceof L.Polyline) segs++; });
      n += segs;
    });
  }
  return n;
}
function clearFx() {
  if (!fxCanvas) return;
  const ctx = fxCanvas.getContext("2d");
  if (!ctx) return;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, fxCanvas.width, fxCanvas.height);
}
function paintMapStat() {
  const stat = document.getElementById("mapstat");
  if (!stat || !S) return;
  const nodesN = nodeMarkers.size + obsMarkers.size;
  const linesN = drawnPaths();
  const seen = S.linesSeen || 0, miss = S.linesUnresolved || 0;
  stat.textContent = narrowMap()
    ? (nodesN + " nodes · " + linesN + (linesN === 1 ? " path" : " paths"))
    : (nodesN + " nodes · " + linesN + (linesN === 1 ? " path · " : " paths · ") + seen + " pkts · " + miss + " no position");
}
function traceVisible(r) {
  const geom = r && ((r.legs && r.legs.length >= 2) || (r.pts && r.pts.length >= 2));
  if (!geom) return false;
  const cut = Math.max(traceClearAt || 0, S && Number(S.traceClearAt) || 0);
  if (cut && r.ts && r.ts <= cut) return false;
  const mins = S && S.settings && S.settings.traceMin != null ? Number(S.settings.traceMin) : 10;
  const now = (S && S.now) ? Number(S.now) : Date.now();
  if (mins > 0 && r.ts && now - r.ts > mins * 60000) return false;
  return true;
}
// Streak motion from the panel: src/ui/ui_map.cpp mapRoute, fxDraw, fxTimer.
// Duration is linear along screen pixels (no extra easing). Lines already in the feed
// when the map first paints stay still. Clear traces and the fade timer drop in-flight ones.
const FX_MAX_ANIMS = 36;
const FX_MAX_PULSES = 40;
const GROUP_DARK = { ADVERT: "#FFB547", CHANNEL: "#39D0FF", DM: "#5EEAD4", TRACE: "#B78CFF", PATH: "#3DDC97", CONTROL: "#8B98A8" };
const GROUP_DAY = { ADVERT: "#D98A00", CHANNEL: "#0A8FD6", DM: "#0E9E8A", TRACE: "#7B4FE0", PATH: "#18A060", CONTROL: "#6B7785" };
let fxCanvas = null;
let fxCtx = null;
let fxRAF = 0;
let tracePrimed = false;
const seenTraces = new Set();
let streakAnims = [];
let streakPulses = [];
let traceDot = null;
function mapDark() { return document.body.classList.contains("map-dark"); }
function routeColor(r) {
  const table = mapDark() ? GROUP_DARK : GROUP_DAY;
  return table[r.group] || r.color || (mapDark() ? "#39D0FF" : "#0A8FD6");
}
function traceKey(r) {
  const a = r.pts && r.pts[0] ? Number(r.pts[0][0]).toFixed(4) + "," + Number(r.pts[0][1]).toFixed(4) : "";
  const b = r.pts && r.pts.length > 1 ? Number(r.pts[r.pts.length - 1][0]).toFixed(4) + "," + Number(r.pts[r.pts.length - 1][1]).toFixed(4) : "";
  return [r.ts || 0, r.sender || "", r.who || "", r.label || "", r.hops || 0, a, b].join("|");
}
function ensureFx() {
  if (!map || fxCanvas) return;
  if (!map.getPane("fx")) {
    map.createPane("fx");
    const pane = map.getPane("fx");
    pane.style.zIndex = "640";
    pane.style.pointerEvents = "none";
  }
  fxCanvas = document.createElement("canvas");
  fxCanvas.className = "map-fx";
  fxCanvas.style.position = "absolute";
  fxCanvas.style.left = "0";
  fxCanvas.style.top = "0";
  fxCanvas.style.pointerEvents = "none";
  map.getPane("fx").appendChild(fxCanvas);
  const redraw = () => {
    if (!streakAnims.length && !streakPulses.length && !traceDot) return;
    layoutFx();
    paintFx();
  };
  map.on("move zoom resize", redraw);
}
function layoutFx() {
  if (!fxCanvas || !map) return false;
  const size = map.getSize();
  if (!size || size.x < 2 || size.y < 2) return false;
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  const w = Math.round(size.x * dpr);
  const h = Math.round(size.y * dpr);
  if (fxCanvas.width !== w || fxCanvas.height !== h) {
    fxCanvas.width = w;
    fxCanvas.height = h;
    fxCanvas.style.width = size.x + "px";
    fxCanvas.style.height = size.y + "px";
  }
  L.DomUtil.setPosition(fxCanvas, map.containerPointToLayerPoint([0, 0]));
  fxCtx = fxCanvas.getContext("2d");
  fxCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
  return true;
}
function projectPts(latlngs) {
  const p = latlngs.map((ll) => {
    const c = map.latLngToContainerPoint(ll);
    return { x: c.x, y: c.y };
  });
  const cum = [0];
  for (let i = 1; i < p.length; i++) cum.push(cum[i - 1] + Math.hypot(p[i].x - p[i - 1].x, p[i].y - p[i - 1].y));
  return { p, cum, L: cum[cum.length - 1] || 0 };
}
function pointAt(p, cum, d) {
  for (let i = 1; i < p.length; i++) {
    if (cum[i] >= d) {
      const seg = cum[i] - cum[i - 1];
      const f = seg > 0 ? (d - cum[i - 1]) / seg : 0;
      return { x: p[i - 1].x + (p[i].x - p[i - 1].x) * f, y: p[i - 1].y + (p[i].y - p[i - 1].y) * f };
    }
  }
  return { x: p[p.length - 1].x, y: p[p.length - 1].y };
}
function strokeRange(a, b, proj, color, width, opa) {
  if (b <= a || opa < 4 || !proj.p.length) return;
  const prev = pointAt(proj.p, proj.cum, a);
  fxCtx.beginPath();
  fxCtx.moveTo(prev.x, prev.y);
  let last = prev;
  for (let i = 1; i < proj.p.length; i++) {
    if (proj.cum[i] > a && proj.cum[i] < b) {
      const q = proj.p[i];
      if (Math.abs(q.x - last.x) < 1 && Math.abs(q.y - last.y) < 1) continue;
      fxCtx.lineTo(q.x, q.y);
      last = q;
    }
  }
  const end = pointAt(proj.p, proj.cum, b);
  if (Math.abs(end.x - last.x) >= 1 || Math.abs(end.y - last.y) >= 1) fxCtx.lineTo(end.x, end.y);
  fxCtx.strokeStyle = color;
  fxCtx.lineWidth = width;
  fxCtx.lineCap = "round";
  fxCtx.lineJoin = "round";
  fxCtx.globalAlpha = opa / 255;
  fxCtx.stroke();
  fxCtx.globalAlpha = 1;
}
function pushPulse(ll, color, ts, small, now) {
  streakPulses.push({ ll, color, t0: now, small, ts });
  while (streakPulses.length > FX_MAX_PULSES) streakPulses.shift();
}
function startRouteAnim(r, key) {
  if (!traceVisible(r) || !pathAllowed(r)) return;
  const segs = pathSegments(r);
  if (!segs.length) return;
  const geom = geomKeyFromSegs(segs);
  if (!geom || settledGeoms.has(geom)) return;
  if (streakAnims.some((a) => a.geom === geom && !a.revealed)) return;
  const nowMs = (S && S.now) ? Number(S.now) : Date.now();
  if (!r.ts || nowMs - Number(r.ts) > 8000) {
    settledGeoms.add(geom);
    return;
  }
  const now = performance.now();
  const color = routeColor(r);
  const animPts = [];
  segs.forEach((s) => { animPts.push([s.a.lat, s.a.lon], [s.b.lat, s.b.lon]); });
  streakAnims.push({
    pts: animPts, legs: r.legs, segs, runs: segmentRuns(segs), geom, color, t0: now, dur: animDuration(segs),
    mine: !!r.mine, pulsed: false, key, ts: r.ts, src: r.src || ""
  });
  if (streakAnims.length > FX_MAX_ANIMS) streakAnims.shift();
  pushPulse([segs[0].a.lat, segs[0].a.lon], color, r.ts, true, now);
  kickFx();
}
function settleVisible(slice) {
  for (const r of slice) {
    if (!traceVisible(r) || !pathAllowed(r)) continue;
    seenTraces.add(traceKey(r));
    const g = geomKeyFromSegs(pathSegments(r));
    if (g) settledGeoms.add(g);
  }
}
function noteTraces() {
  const slice = ((S && S.feed) || []).slice(0, 160);
  const token = traceFilterToken();
  if (!tracePrimed || token !== traceFilterSig) {
    const visible = slice.filter((r) => traceVisible(r) && pathAllowed(r));
    if (!tracePrimed && !visible.length) return; // the feed hasn't arrived; don't replay it when it does
    traceFilterSig = token;
    settleVisible(slice);
    tracePrimed = true;
    return;
  }
  for (const r of slice) {
    if (!traceVisible(r) || !pathAllowed(r)) continue;
    const k = traceKey(r);
    if (seenTraces.has(k)) continue;
    seenTraces.add(k);
    startRouteAnim(r, k);
  }
  if (seenTraces.size > 800) {
    const live = new Set();
    for (const r of slice) if (traceVisible(r) && pathAllowed(r)) live.add(traceKey(r));
    for (const k of seenTraces) {
      if (seenTraces.size <= 500) break;
      if (!live.has(k)) seenTraces.delete(k);
    }
  }
}
function pruneAnims() {
  streakAnims = streakAnims.filter((a) => traceVisible({ ts: a.ts, pts: a.pts }) && pathAllowed({ src: a.src, pts: a.pts, ts: a.ts }));
  streakPulses = streakPulses.filter((p) => traceVisible({ ts: p.ts, pts: [[0, 0], [1, 1]] }));
}
function stepAnims(now) {
  let ended = false;
  for (let i = 0; i < streakAnims.length;) {
    const a = streakAnims[i];
    const prog = (now - a.t0) / a.dur;
    const fade = prog <= 1 ? 1 : 1 - (prog - 1) * a.dur / 1600;
    if (fade <= 0) {
      streakAnims.splice(i, 1);
      ended = true;
      continue;
    }
    if (prog >= 1 && !a.revealed) {
      a.revealed = true;
      if (a.geom) settledGeoms.add(a.geom);
      ended = true;
    }
    if (prog >= 1 && !a.pulsed) {
      a.pulsed = true;
      if (streakPulses.length < FX_MAX_PULSES) pushPulse(a.pts[a.pts.length - 1], a.color, a.ts, false, now);
    }
    i++;
  }
  for (let i = 0; i < streakPulses.length;) {
    const age = (now - streakPulses[i].t0) / (streakPulses[i].small ? 700 : 1100);
    if (age >= 1) streakPulses.splice(i, 1);
    else i++;
  }
  return ended;
}
function animProgress(n, prog) {
  const travel = Math.min(1, Math.max(0, prog)) * n;
  const base = Math.floor(travel + 1e-6);
  const whole = Math.min(n, base);
  const frac = travel - base;
  return { whole, frac, partial: prog < 1 && whole < n };
}
function segKm(seg) {
  if (!seg || !seg.a || !seg.b) return Infinity;
  return hopKm([Number(seg.a.lat), Number(seg.a.lon)], [Number(seg.b.lat), Number(seg.b.lon)]);
}
const TRACE_MIN_MS = 900;
const TRACE_MAX_MS = 20000;
const TRACE_MS_PER_KM = 45;
function animDuration(segs) {
  let km = 0;
  for (const s of segs || []) km += segKm(s);
  return Math.max(TRACE_MIN_MS, Math.min(TRACE_MAX_MS, 700 + km * TRACE_MS_PER_KM));
}
function sameLL(p, q) {
  return !!p && !!q && Math.abs(Number(p.lat) - Number(q.lat)) < 1e-4 && Math.abs(Number(p.lon) - Number(q.lon)) < 1e-4;
}
function segmentRuns(segs) {
  const runs = [];
  let cur = [];
  for (const s of segs || []) {
    if (cur.length && !sameLL(cur[cur.length - 1].b, s.a)) {
      runs.push(cur);
      cur = [];
    }
    cur.push(s);
  }
  if (cur.length) runs.push(cur);
  return runs;
}
function geomKeyFromSegs(segs) {
  if (!segs || !segs.length) return "";
  return segs.map((s) => [s.a.lat, s.a.lon, s.b.lat, s.b.lon].map((n) => Number(n).toFixed(3)).join(",")).join(">");
}
const settledGeoms = new Set();
let traceFilterSig = "";
function traceFilterToken() {
  return JSON.stringify({
    source: mapF.source, heard: mapF.heard, paths: mapF.paths, radioPaths: mapF.radioPaths,
    radius: mapF.radius, q: mapF.q || "", types: mapF.types
  });
}
function paintSegs(a, prog, fade, dark) {
  const runs = a.runs && a.runs.length ? a.runs : segmentRuns(a.segs);
  const pieces = [];
  let total = 0;
  for (const run of runs) {
    for (const seg of run) {
      const km = Math.max(0.05, segKm(seg));
      pieces.push({ seg, km, run });
      total += km;
    }
  }
  if (!pieces.length || total <= 0) return;
  let budget = Math.min(1, Math.max(0, prog)) * total;
  let head = null;
  let prevRun = null;
  const draw = (seg, t) => {
    const A = map.latLngToContainerPoint([seg.a.lat, seg.a.lon]);
    const B = map.latLngToContainerPoint([seg.b.lat, seg.b.lon]);
    const x = A.x + (B.x - A.x) * t;
    const y = A.y + (B.y - A.y) * t;
    fxCtx.beginPath();
    fxCtx.moveTo(A.x, A.y);
    fxCtx.lineTo(x, y);
    fxCtx.setLineDash(seg.dash ? [7, 5] : []);
    fxCtx.strokeStyle = a.color;
    fxCtx.lineWidth = a.mine ? 3 : 2;
    fxCtx.lineCap = "round";
    fxCtx.globalAlpha = (dark ? 0.55 : 0.72) * fade;
    fxCtx.stroke();
    fxCtx.setLineDash([]);
    fxCtx.globalAlpha = 1;
    head = { x, y };
  };
  for (const piece of pieces) {
    if (budget <= 0) break;
    if (prevRun && prevRun !== piece.run) head = null;
    prevRun = piece.run;
    const t = Math.min(1, budget / piece.km);
    draw(piece.seg, prog >= 1 ? 1 : Math.max(t, piece.km <= budget ? 1 : 0.02));
    budget -= piece.km;
  }
  if (head && prog <= 1.15) {
    fxCtx.beginPath();
    fxCtx.arc(head.x, head.y, 4, 0, Math.PI * 2);
    fxCtx.fillStyle = "#ffffff";
    fxCtx.strokeStyle = a.color;
    fxCtx.lineWidth = 2;
    fxCtx.globalAlpha = Math.min(1, fade + 0.15);
    fxCtx.fill();
    fxCtx.stroke();
    fxCtx.globalAlpha = 1;
  }
}
function paintLegs(a, prog, fade, dark) {
  if (a.segs && a.segs.length) {
    paintSegs(a, prog, fade, dark);
    return;
  }
  const legs = a.legs;
  const xy = legs.map((l) => map.latLngToContainerPoint([l.lat, l.lon]));
  const n = legs.length - 1;
  const travel = Math.min(1, Math.max(0, prog)) * n;
  const whole = Math.min(n, Math.floor(travel + 1e-6));
  const frac = travel - Math.floor(travel);
  let head = null;
  const seg = (i, t) => {
    const A = xy[i], B = xy[i + 1];
    const x = A.x + (B.x - A.x) * t, y = A.y + (B.y - A.y) * t;
    fxCtx.beginPath();
    fxCtx.moveTo(A.x, A.y);
    fxCtx.lineTo(x, y);
    fxCtx.setLineDash(legs[i + 1].dash ? [7, 5] : []);
    fxCtx.strokeStyle = a.color;
    fxCtx.lineWidth = a.mine ? 3 : 2;
    fxCtx.lineCap = "round";
    fxCtx.globalAlpha = (dark ? 0.55 : 0.72) * fade;
    fxCtx.stroke();
    fxCtx.setLineDash([]);
    fxCtx.globalAlpha = 1;
    head = { x, y };
  };
  const full = prog >= 1 ? n : whole;
  for (let i = 0; i < full; i++) seg(i, 1);
  if (prog < 1 && whole < n) seg(whole, Math.max(frac, 0.02));
  if (head && prog <= 1.15) {
    fxCtx.beginPath();
    fxCtx.arc(head.x, head.y, 3, 0, Math.PI * 2);
    fxCtx.fillStyle = dark ? "#ffffff" : "#10161D";
    fxCtx.globalAlpha = (242 / 255) * Math.min(1, fade + 0.15);
    fxCtx.fill();
    fxCtx.globalAlpha = 1;
  }
}
function pathTip(r) {
  let t = (r.who || r.label || "") + (r.txt ? ": " + r.txt : "");
  if (r.legs && r.legs.length) {
    const bits = r.legs.map((l) => l.name).filter(Boolean);
    if (bits.length) t += (t ? " — " : "") + bits.join(" → ");
  }
  return t;
}
function paintFx() {
  if (!fxCtx || !map) return;
  const size = map.getSize();
  fxCtx.clearRect(0, 0, size.x, size.y);
  const dark = mapDark();
  const now = performance.now();
  for (const a of streakAnims) {
    if (a.segs && a.segs.length) {
      const prog = (now - a.t0) / a.dur;
      const fade = prog <= 1 ? 1 : Math.max(0, 1 - (prog - 1) * a.dur / 1600);
      if (fade <= 0) continue;
      paintSegs(a, prog, fade, dark);
      continue;
    }
    if (a.legs && a.legs.length >= 2) {
      const prog = (now - a.t0) / a.dur;
      const fade = prog <= 1 ? 1 : Math.max(0, 1 - (prog - 1) * a.dur / 1600);
      if (fade <= 0) continue;
      paintLegs(a, prog, fade, dark);
      continue;
    }
    if (!a.pts || a.pts.length < 2) continue;
    const proj = projectPts(a.pts);
    if (proj.L < 1) continue;
    const prog = (now - a.t0) / a.dur;
    const fade = prog <= 1 ? 1 : Math.max(0, 1 - (prog - 1) * a.dur / 1600);
    if (fade <= 0) continue;
    const head = Math.min(1, prog) * proj.L;
    strokeRange(0, head, proj, a.color, a.mine ? 3 : 2, (dark ? 0.30 : 0.50) * fade * 255);
    if (prog <= 1.15) {
      const tail = Math.max(0, head - 70);
      strokeRange(tail, head, proj, a.color, 9, dark ? 56 : 80);
      strokeRange(tail, head, proj, a.color, 3, 255);
      const h = pointAt(proj.p, proj.cum, head);
      fxCtx.beginPath();
      fxCtx.arc(h.x, h.y, 3, 0, Math.PI * 2);
      fxCtx.fillStyle = dark ? "#ffffff" : "#10161D";
      fxCtx.globalAlpha = 242 / 255;
      fxCtx.fill();
      fxCtx.globalAlpha = 1;
    }
  }
  for (const pulse of streakPulses) {
    const age = (now - pulse.t0) / (pulse.small ? 700 : 1100);
    if (age < 0 || age >= 1) continue;
    const pt = map.latLngToContainerPoint(pulse.ll);
    fxCtx.beginPath();
    fxCtx.arc(pt.x, pt.y, (pulse.small ? 4 : 5) + age * (pulse.small ? 10 : 20), 0, Math.PI * 2);
    fxCtx.strokeStyle = pulse.color;
    fxCtx.lineWidth = 2;
    fxCtx.globalAlpha = (1 - age) * 0.9;
    fxCtx.stroke();
    fxCtx.globalAlpha = 1;
  }
  paintTraceDotNow();
}
function paintTraceDotNow() {
  if (!traceDot || !fxCtx || !map || !traceDot.pts || traceDot.pts.length < 2) return;
  const proj = projectPts(traceDot.pts);
  if (proj.L < 1) return;
  const limit = Math.max(1, Math.min(traceDot.limit || 1, traceDot.pts.length - 1));
  const maxD = proj.cum[limit] || proj.L;
  if (maxD < 1) return;
  const loop = Math.max(1400, Math.min(7000, maxD * 9));
  const dist = ((performance.now() - traceDot.t0) % loop) / loop * maxD;
  const h = pointAt(proj.p, proj.cum, dist);
  fxCtx.beginPath();
  fxCtx.arc(h.x, h.y, 6, 0, Math.PI * 2);
  fxCtx.fillStyle = "#ffffff";
  fxCtx.strokeStyle = "#ffb020";
  fxCtx.lineWidth = 2.5;
  fxCtx.globalAlpha = 1;
  fxCtx.fill();
  fxCtx.stroke();
}
function stopTraceDot() {
  if (!traceDot) return;
  traceDot = null;
  if (streakAnims.length || streakPulses.length) {
    if (map && layoutFx()) paintFx();
  } else clearFx();
}
function fxFrame() {
  fxRAF = 0;
  const ended = stepAnims(performance.now());
  if (!streakAnims.length && !streakPulses.length && !traceDot) {
    clearFx();
    if (ended) drawStreaks();
    return;
  }
  if (map && layoutFx()) paintFx();
  if (ended) drawStreaks();
  if (!fxRAF && (streakAnims.length || streakPulses.length || traceDot)) fxRAF = requestAnimationFrame(fxFrame);
}
function kickFx() {
  if (fxRAF || (!streakAnims.length && !streakPulses.length && !traceDot)) return;
  fxRAF = requestAnimationFrame(fxFrame);
}
function searchHidesPaths() {
  const au = mapTrace && mapTrace.open && mapTrace.mode === "auto" && mapTrace.auto;
  return !!(au && (au.phase === "run" || au.phase === "done"));
}
function dropPathLines() {
  streakAnims = [];
  streakPulses = [];
  if (layerStreaks) {
    streakLines.forEach((line) => layerStreaks.removeLayer(line));
    streakLines.clear();
  }
  if (window.pathFocus && map) {
    map.removeLayer(window.pathFocus);
    window.pathFocus = null;
  }
  if (traceDot) {
    ensureFx();
    kickFx();
  } else clearFx();
  paintMapStat();
}
function drawStreaks() {
  if (!map || !S) return;
  ensurePathsPane();
  ensureFx();
  if (mapF && !mapF.paths) {
    streakAnims = [];
    streakPulses = [];
    clearFx();
  }
  if (searchHidesPaths()) {
    dropPathLines();
    const boxHide = map.getContainer();
    if (boxHide) {
      boxHide.dataset.traces = "0";
      boxHide.dataset.anims = traceDot ? "1" : "0";
    }
    return;
  }
  pruneAnims();
  noteTraces();
  if (!layerStreaks || !map.hasLayer(layerStreaks)) {
    layerStreaks = L.layerGroup().addTo(map);
    for (const line of streakLines.values()) line.addTo(layerStreaks);
  }
  const moving = new Set(streakAnims.filter((a) => !a.revealed && a.geom).map((a) => a.geom));
  const want = new Map();
  (S.feed || []).slice(0, 160).forEach((r, i) => {
    if (!traceVisible(r) || !pathAllowed(r)) return;
    const segs = pathSegments(r);
    const g = geomKeyFromSegs(segs);
    if (!g || moving.has(g)) return;
    const prev = want.get(g);
    if (!prev || (Number(r.ts) || 0) >= (Number(prev.r.ts) || 0)) want.set(g, { r, i, segs });
  });
  for (const [k, line] of streakLines) {
    if (want.has(k)) continue;
    layerStreaks.removeLayer(line);
    streakLines.delete(k);
  }
  for (const [k, item] of want) {
    const segs = pathSegments(item.r);
    if (!segs.length) continue;
    const tip = pathTip(item.r);
    const opacity = Math.max(0.25, 1 - item.i / 40);
    const sig = JSON.stringify(segs.map((s) => [s.a.lat, s.a.lon, s.b.lat, s.b.lon, s.dash ? 1 : 0])) + "|" + (item.r.color || "") + "|" + opacity.toFixed(2);
    let group = streakLines.get(k);
    if (group && group._meshSig === sig) continue;
    if (group) layerStreaks.removeLayer(group);
    group = L.layerGroup();
    const style = { color: item.r.color || "#39d0ff", weight: 3, opacity, pane: "paths", interactive: false };
    for (const seg of segs) {
      const opt = Object.assign({}, style);
      if (seg.dash) opt.dashArray = "7 5";
      L.polyline([[seg.a.lat, seg.a.lon], [seg.b.lat, seg.b.lon]], opt).bindTooltip(tip, { sticky: true }).addTo(group);
    }
    group._meshSig = sig;
    group.addTo(layerStreaks);
    streakLines.set(k, group);
  }
  const box = map.getContainer();
  if (box) {
    box.dataset.traces = String(drawnPaths());
    box.dataset.anims = String(streakAnims.length);
  }
  if (!streakAnims.length && !streakPulses.length && !traceDot) clearFx();
  kickFx();
}
function dropStream() { if (ws) ws.close(); }
setInterval(() => { if (mapReady) drawStreaks(); }, 2000);
function sortPref(view) {
  try { return localStorage.getItem("meshtop-sort-" + view) === "asc" ? "asc" : "desc"; }
  catch (e) { return "desc"; }
}
function setSortPref(view, dir) {
  try { localStorage.setItem("meshtop-sort-" + view, dir); } catch (e) {}
}
function chrono(arr, getTs) {
  return (arr || []).map((item, i) => ({ item: item, i: i })).sort((a, b) => {
    const d = (Number(getTs(a.item)) || 0) - (Number(getTs(b.item)) || 0);
    return d || (a.i - b.i);
  }).map((x) => x.item);
}
function timeSort(arr, getTs, view) {
  const dir = sortPref(view);
  return (arr || []).slice().sort((a, b) => {
    const d = (Number(getTs(a)) || 0) - (Number(getTs(b)) || 0);
    return dir === "asc" ? d : -d;
  });
}
function sortButton(view) {
  const asc = sortPref(view) === "asc";
  return "<label class='sort-lab'>Sort<select class='sort-drop' data-sort='" + view + "'>" +
    "<option value='desc'" + (asc ? "" : " selected") + ">Newest first</option>" +
    "<option value='asc'" + (asc ? " selected" : "") + ">Oldest first</option></select></label>";
}
let forceFollow = "";
function wireSort(view, rerender) {
  document.querySelectorAll(".sort-drop[data-sort='" + view + "']").forEach((b) => b.onchange = (ev) => {
    ev.stopPropagation();
    setSortPref(view, b.value === "asc" ? "asc" : "desc");
    forceFollow = view;
    rerender();
    forceFollow = "";
  });
}
function listFollow(id, newestAtEnd, view) {
  const el = document.getElementById(id);
  const gap = 48;
  const forced = forceFollow === view;
  const atNewest = forced || !el || (newestAtEnd ? el.scrollHeight - el.scrollTop - el.clientHeight < gap : el.scrollTop < gap);
  const top = el ? el.scrollTop : 0;
  return () => {
    const box = document.getElementById(id);
    if (!box) return;
    if (atNewest) box.scrollTop = newestAtEnd ? box.scrollHeight : 0;
    else box.scrollTop = top;
  };
}
function channelHeadline(r) {
  let who = String((r && r.who) || "").trim();
  let txt = String((r && r.txt) || "").trim();
  if (who.toLowerCase() === "channel") who = "";
  let name = "";
  const tagged = txt.match(/^(#[^\s:]+)\s*:\s*([\s\S]*)$/);
  if (tagged) {
    name = tagged[1];
    txt = tagged[2].trim();
  } else if (/^#[^\s:]+$/.test(txt)) {
    name = txt;
    txt = "";
  }
  if (who && txt.indexOf(who + ": ") === 0) txt = txt.slice(who.length + 2).trim();
  if (!who) {
    const cut = txt.indexOf(": ");
    if (cut > 0 && cut < 48 && txt.slice(0, cut).indexOf("#") < 0) {
      who = txt.slice(0, cut).trim();
      txt = txt.slice(cut + 2).trim();
    }
  }
  const snippet = txt.length > 90 ? txt.slice(0, 90) : txt;
  if (who && name) return who + " " + name + (snippet ? ": " + snippet : "");
  if (who) return who + (snippet ? ": " + snippet : "");
  if (name) return name + (snippet ? ": " + snippet : "");
  return snippet;
}
function feedRow(r) {
  const channel = String((r && r.group) || "") === "CHANNEL" || String((r && r.label) || "") === "CHANNEL";
  const title = channel ? (channelHeadline(r) || r.who || "—") : (r.who || "—");
  const side = channel ? "" : (" <span class='small'>" + esc(r.txt || "") + "</span>");
  return "<div class='feed-item'><span class='tag' style='color:" + esc(r.color) + "'>" + esc(r.label || r.group) + "</span>" +
    "<b>" + esc(title) + "</b>" + side +
    "<div class='small'>" + (r.src === "radio" ? sigBars(r.snr, r.rssi, r.noise, true) : "") + esc(r.obs || "") + (r.snr != null ? " · " + Number(r.snr).toFixed(1) + " dB" : "") +
    (r.rssi != null ? " · " + rssiLine(r.rssi, r.src === "radio" ? r.noise : null, r.src === "radio") : "") +
    " · " + (r.hops >= 0 ? r.hops + " hops" : "") + " · " + ago(r.ts) + "</div></div>";
}

function activityBar() {
  return "<div class='tabs' id='actview'><button type='button' data-av='summary'" + (activityView === "summary" ? " class='on'" : "") + ">Summary</button>" +
    "<button type='button' data-av='raw'" + (activityView !== "summary" ? " class='on'" : "") + ">Raw</button></div>";
}
function wireActivityBar() {
  document.querySelectorAll("#actview button").forEach((b) => b.onclick = () => {
    activityView = b.dataset.av === "summary" ? "summary" : "raw";
    render();
  });
  const back = document.getElementById("actback");
  if (back) back.onclick = () => show("tools");
}
function renderFeed() {
  const names = ["ADVERT", "CHANNEL", "DM", "TRACE", "PATH", "CONTROL"];
  if (!S.groups || S.groups.length < names.length) S.groups = [true, true, true, true, true, false];
  const chips = names.map((n, i) => "<button data-g='" + n + "' class='" + (S.groups[i] ? "on" : "") + "'>" + n + "</button>").join("");
  const srcs = ["all", "radio", "corescope"].map((s) => "<button data-src='" + s + "' class='" + (rawSrc === s ? "on" : "") + "'>" + (s === "all" ? "All sources" : s) + "</button>").join("") +
    "<button data-radius='1' class='" + (rawInRadius ? "on" : "") + "'>In Radius</button>";
  const follow = listFollow("feedlist", sortPref("feed") === "asc", "feed");
  const q = (rawQuery || "").trim().toLowerCase();
  const matched = timeSort((S.feed || []).filter((r) => {
    const idx = names.indexOf(r.group);
    if (!(idx < 0 || S.groups[idx])) return false;
    if (rawSrc !== "all" && r.src && r.src !== rawSrc) return false;
    if (q && [r.who, r.txt, r.group, r.label, r.obs].join(" ").toLowerCase().indexOf(q) < 0) return false;
    return true;
  }), (r) => r.ts, "feed");
  const rows = matched.map(feedRow).join("") || "<div class='pad muted'>" +
    ((S.feed || []).length ? "No packets in the selected groups." : "Nothing in the feed yet.") + "</div>";
  $("#view").innerHTML = "<div class='pad'><div class='row'><button type='button' class='btn' id='actback'>Tools</button><h2>Activity</h2></div>" + activityBar() + noiseHead("radio RSSI") + "<div class='row'><div class='chips row' id='filters'>" + srcs + chips + "</div>" + sortButton("feed") +
    "<label class='raw-search'>Search<input id='rawq' type='search' value='" + esc(rawQuery) + "' placeholder='Name, channel, text' autocomplete='off'></label></div></div><div class='list' id='feedlist'>" + rows + "</div>";
  follow();
  wireActivityBar();
  wirePacketSearch();
  wireSort("feed", renderFeed);
  $("#view").querySelectorAll(".chips button").forEach((b) => b.onclick = () => {
    if (b.dataset.src) { rawSrc = b.dataset.src; renderFeed(); return; }
    if (b.dataset.radius) { rawInRadius = !rawInRadius; renderFeed(); return; }
    const i = names.indexOf(b.dataset.g);
    if (i < 0) return;
    S.groups[i] = !S.groups[i];
    if (b.dataset.g === "CONTROL" && S.settings) S.settings.showControl = S.groups[i];
    send({ op: "filter", group: b.dataset.g, on: !!S.groups[i] });
    renderFeed();
  });
}

function chatterScope() {
  return (S.settings && S.settings.chatterScope) || "all";
}
function senderInArea(name) {
  if (!name || !S.center) return true;
  const want = name.trim().toLowerCase();
  if (want.length < 2) return true;
  let known = false, near = false;
  const rad = S.radiusMi || 60;
  for (const n of nodes) {
    const nm = (n[1] || "").trim().toLowerCase();
    if (!nm) continue;
    const hit = nm === want || (nm.length >= 4 && (want.includes(nm) || nm.includes(want)));
    if (!hit || n[3] == null || n[4] == null) continue;
    known = true;
    if (miles(S.center, [n[3], n[4]]) <= rad) near = true;
  }
  return !known || near;
}
function heardOnRadio(channel, text) {
  const want = (channel || "").replace(/^#/, "").toLowerCase();
  for (const cv of ((S.radio && S.radio.convs) || [])) {
    if (!cv.channel) continue;
    const title = (cv.title || "").replace(/^#/, "").toLowerCase();
    if (want && title && title !== want) continue;
    for (const m of cv.msgs || []) if ((m.text || "") === text) return true;
  }
  return false;
}
function visibleChat(channel, msgs) {
  const scope = chatterScope();
  if (scope === "radio" && (S.source === "radio")) return msgs;
  return msgs.filter((m) => {
    if (scope === "radio") return heardOnRadio(channel, m.text);
    if (scope === "area") return senderInArea(m.who);
    return true;
  });
}
const MSG_MONTHS = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
let msgAct = null;
let meshShown = [];
let chatterCut = {};
function msgWhen(ts) {
  const d = piParts(ts);
  if (!d) return "";
  const p = (x) => String(x).padStart(2, "0");
  return p(d.D) + "/" + MSG_MONTHS[d.M] + " " + p(d.h) + ":" + p(d.m);
}
function senderBlocked(who) {
  const w = (who || "").trim().toLowerCase();
  if (!w) return false;
  return ((S.settings && S.settings.blockedSenders) || "").split(",").some((s) => s.trim().toLowerCase() === w);
}
function msgHashBytes(m) {
  const n = Number(m && m.hashBytes) || 0;
  if (n) return n;
  const p = m && m.paths && m.paths[0];
  return p && Number(p.hashBytes) || 0;
}
function msgClock(ts) {
  const d = piParts(ts);
  if (!d) return "";
  const p = (x) => String(x).padStart(2, "0");
  return p(d.h) + ":" + p(d.m);
}
function formatRtt(ms) {
  const n = Number(ms) || 0;
  if (n <= 0) return "";
  if (n < 1000) return n + " ms";
  return (Math.round(n / 100) / 10) + " s";
}
function msgClockSec(ts) {
  const d = piParts(ts);
  if (!d) return "";
  const p = (x) => String(x).padStart(2, "0");
  return p(d.h) + ":" + p(d.m) + ":" + p(d.s);
}
function statusIcon(kind) {
  if (kind === "sending") return "<span class='st-ico wait' title='sending'>&#9719;</span>";
  if (kind === "sent") return "<span class='st-ico sent' title='sent'>&#10003;</span>";
  if (kind === "delivered") return "<span class='st-ico ok' title='delivered'>&#10003;&#10003;</span>";
  if (kind === "failed") return "<span class='st-ico bad' title='failed'>!</span>";
  return "";
}
function mineKind(m, channel) {
  const st = Number(m.status) || 0;
  if (st === 4) return "failed";
  if (channel) return st === 1 || st === 0 ? "sending" : "sent";
  if (st === 3) return "delivered";
  return "sending";
}
function dmRouteWord(flood) { return flood ? "flood" : "path"; }
function dmMeta(m) {
  const clock = msgClock(m.ts || m.sentTs);
  const n = Number(m.tries) || ((m.attempts && m.attempts.length) || 0);
  const max = Number(m.tryMax) || Number(S.settings && S.settings.dmTries) || 3;
  const cur = (m.attempts && m.attempts[m.attempts.length - 1]) || {};
  const word = dmRouteWord(!!cur.flood);
  const st = Number(m.status);
  if (st === 1 || st === 2) {
    if (n <= 1) return [clock, cur.flood ? "sending · flood" : "sending"].filter(Boolean).join(" · ");
    return [clock, "retry " + n + "/" + max + " · " + word].filter(Boolean).join(" · ");
  }
  if (st === 3) {
    const bits = [clock, "delivered"];
    if (n > 1) bits.push(n + " tries");
    bits.push(word);
    const rtt = formatRtt(m.rttMs);
    if (rtt) bits.push(rtt);
    return bits.filter(Boolean).join(" · ");
  }
  if (st === 4) {
    const used = n > 0 ? n : 1;
    return [clock, "failed after " + used + (used === 1 ? " try" : " tries")].filter(Boolean).join(" · ");
  }
  return [clock, "sending"].filter(Boolean).join(" · ");
}
function chanMeta(m) {
  const clock = msgClock(m.ts || m.sentTs);
  const heard = Number(m.heard) || 0;
  const st = Number(m.status) || 0;
  if (st === 4) return [clock, "failed"].filter(Boolean).join(" · ");
  if (st === 1 || st === 0) return [clock, "sending…"].filter(Boolean).join(" · ");
  if (heard > 0) return [clock, "heard " + heard + (heard === 1 ? " repeat" : " repeats")].filter(Boolean).join(" · ");
  return [clock, "sent"].filter(Boolean).join(" · ");
}
function msgMeta(m) {
  const hops = Number(m.hops);
  const hopLabel = hops === 0 ? "Direct" : (hops > 0 ? hops + (hops === 1 ? " Hop" : " Hops") : "");
  const bytes = msgHashBytes(m);
  return [msgClock(m.ts || m.sentTs), hopLabel, bytes ? bytes + "-byte" : ""].filter(Boolean).join(" · ");
}
function mentionHtml(text) {
  const s = String(text || "");
  let out = "", last = 0, m;
  const re = /@[^\s@]{1,32}/g;
  while ((m = re.exec(s))) {
    out += esc(s.slice(last, m.index));
    out += "<span class='at'>" + esc(m[0]) + "</span>";
    last = m.index + m[0].length;
  }
  return out + esc(s.slice(last));
}
function bubbleHtml(m, channel) {
  const who = m.who || "";
  const color = nameColor(who || "?");
  const av = "<button type='button' class='avatar who-open' data-who='" + esc(who) + "' style='background:" + color + "'>" + esc(initials(who)) + "</button>";
  const meta = (m.mine ? (channel ? chanMeta(m) : dmMeta(m)) : msgMeta(m)) + (m.copies > 1 ? " · " + m.copies + " paths" : "");
  const bars = m.snr != null ? sigBars(m.snr, m.rssi, m.noise, m.noise != null) : "";
  const ico = m.mine ? statusIcon(mineKind(m, channel)) : "";
  const retry = m.mine && Number(m.status) === 4 ? " <button type='button' class='btn act dmretry'>Retry</button>" : "";
  return "<div class='bubble" + (m.mine ? " mine" : "") + "' data-msg='1' data-chan='" + (channel ? "1" : "0") + "'><div class='msg-row'>" + av +
    "<div class='tx'><button type='button' class='who who-open' data-who='" + esc(who) + "' style='color:" + color + "'>" + esc(who || "—") + "</button>" +
    "<div>" + mentionHtml(m.text) + "</div><div class='small msg-meta'>" + ico + bars + esc(meta) + retry + "</div></div></div></div>";
}
function mergeMsgs(list) {
  const out = [];
  for (const m of list || []) {
    if (!m || senderBlocked(m.who)) continue;
    const key = (m.who || "") + "\n" + (m.text || "") + "\n" + (m.sentTs || "");
    const prev = out[out.length - 1];
    if (prev && (prev.who || "") + "\n" + (prev.text || "") + "\n" + (prev.sentTs || "") === key) {
      prev.paths = (prev.paths || []).concat(m.paths || []);
      prev.copies = (prev.copies || 1) + 1;
      continue;
    }
    out.push(Object.assign({ copies: (m.paths && m.paths.length) || m.rep || 1, paths: (m.paths || []).slice() }, m));
  }
  return out;
}
function readMark(name) {
  try { return Number(localStorage.getItem("meshtop-read-" + String(name || "").toLowerCase())) || 0; } catch (e) { return 0; }
}
function setReadMark(name, ts) {
  try { localStorage.setItem("meshtop-read-" + String(name || "").toLowerCase(), String(ts || 0)); } catch (e) {}
}
function unreadCut(name, msgs) {
  const key = String(name || "").toLowerCase();
  if (chatterCut[key] == null) {
    chatterCut[key] = readMark(name);
    let max = chatterCut[key];
    for (const m of msgs || []) if (Number(m.ts) > max) max = Number(m.ts);
    setReadMark(name, max);
  }
  return chatterCut[key];
}
function unreadCount(name, msgs) {
  const cut = readMark(name);
  let n = 0;
  for (const m of msgs || []) if (!m.mine && Number(m.ts) > cut) n++;
  return n;
}
function hopName(prefix) {
  const p = String(prefix || "").toLowerCase();
  if (!p) return "";
  const hits = [];
  for (const c of (S.radio && S.radio.contacts) || []) {
    if (String(c.key || "").toLowerCase().indexOf(p) === 0) hits.push(c.name || c.key.slice(0, 8));
  }
  if (hits.length === 1) return hits[0];
  return "";
}
function pathLines(m) {
  const paths = (m && m.paths) || [];
  if (!paths.length) return "<p class='small'>No extra copies recorded.</p>";
  return paths.map((p, i) => {
    const hops = (p.hops || []).map((h) => {
      const name = hopName(h);
      return esc(name ? name + " (" + h + ")" : h);
    }).join(" → ");
    return "<div class='small'>Path " + (i + 1) + (p.direct ? " · direct" : "") +
      (p.hashBytes ? " · " + p.hashBytes + "-byte" : "") +
      "<div>" + (hops || "Direct") + "</div></div>";
  }).join("");
}
let pathView = null;
let hopBook = [];
function radioPoint() {
  const radio = (S && S.radio) || {};
  if (radio.hasLoc && finiteLL([radio.lat, radio.lon])) return [Number(radio.lat), Number(radio.lon)];
  if (S && S.center && finiteLL(S.center)) return [Number(S.center[0]), Number(S.center[1])];
  return null;
}
function repeaterPool() {
  const out = [];
  const seen = {};
  const add = (key, name, lat, lon) => {
    if (!finiteLL([lat, lon])) return;
    const id = String(key || "").toLowerCase();
    if (!id || seen[id]) return;
    seen[id] = 1;
    out.push({ key: id, name: name || id.slice(0, 8), lat: Number(lat), lon: Number(lon) });
  };
  (nodes || []).forEach((n) => {
    const kind = stationKind(n[2]);
    if (kind === "repeater" || kind === "room") add(n[0], n[1], n[3], n[4]);
  });
  ((S.radio && S.radio.contacts) || []).forEach((c) => {
    if (c.type === 2 || c.type === 3) add(c.key, c.name, c.lat, c.lon);
  });
  return out;
}
function hopCandidates() {
  const out = [];
  const seen = {};
  const roles = { 1: "companion", 2: "repeater", 3: "room", 4: "sensor" };
  const add = (key, name, lat, lon, role, radioAt, dirSeen) => {
    const id = String(key || "").toLowerCase();
    if (id.length < 2) return;
    const loc = finiteLL([lat, lon]);
    const prev = seen[id];
    if (prev) {
      if (!prev.role && role) prev.role = role;
      if (!prev.radioAt && Number(radioAt) > 0) prev.radioAt = Number(radioAt);
      if (!prev.dirSeen && Number(dirSeen) > 0) prev.dirSeen = Number(dirSeen);
      if (!prev.hasLoc && loc) { prev.lat = Number(lat); prev.lon = Number(lon); prev.hasLoc = true; }
      return;
    }
    const row = { key: id, name: name || id.slice(0, 8), lat: loc ? Number(lat) : null, lon: loc ? Number(lon) : null, hasLoc: !!loc, role: role || "", radioAt: Number(radioAt) || 0, dirSeen: Number(dirSeen) || 0 };
    seen[id] = row;
    out.push(row);
  };
  (hopBook || []).forEach((n) => add(n[0], n[1], n[2], n[3], n[4], n[5], n[6]));
  (nodes || []).forEach((n) => {
    const kind = stationKind(n[2]);
    if (kind === "repeater" || kind === "room") {
      const src = n[6];
      const radioAt = (src === "radio" || src === "both") ? n[5] : 0;
      add(n[0], n[1], n[3], n[4], kind, radioAt, 0);
    }
  });
  ((S.radio && S.radio.contacts) || []).forEach((c) => {
    if (c.type === 2 || c.type === 3) add(c.key, c.name, c.hasLoc ? c.lat : null, c.hasLoc ? c.lon : null, roles[c.type] || "", c.heard, 0);
  });
  return out;
}
function prefixMatch(key, pref) {
  const k = String(key || "").toLowerCase();
  const p = String(pref || "").toLowerCase();
  if (!p || p.length % 2 !== 0) return false;
  return k.slice(0, p.length) === p;
}
function hopKm(a, b) {
  if (!a || !b) return Infinity;
  return miles(a, b) * 1.609344;
}
function slotFrom(n, pref, from) {
  const at = [Number(n.lat), Number(n.lon)];
  return {
    pref: pref, name: n.name, dash: false, at: at, km: from ? hopKm(from, at) : null, key: n.key, names: [],
    role: n.role || "", radioAt: n.radioAt || 0, dirSeen: n.dirSeen || 0
  };
}
function blankHop(pref, names) {
  return { pref: pref, name: "", dash: true, at: null, km: null, ambiguous: !!(names && names.length), names: names || [] };
}
function outAndBack(prev, cand, next) {
  const ab = hopKm(prev, next);
  if (ab > 4) return false;
  return hopKm(prev, cand) > 25 && hopKm(cand, next) > 25;
}
function resolveOrdered(prefixes, inbound) {
  const pool = hopCandidates();
  const list = (prefixes || []).map((p) => String(p || "").toLowerCase()).filter(Boolean);
  const slots = list.map((p) => blankHop(p));
  const used = new Set();
  let at = radioPoint();
  let anchorOk = !!at;
  const order = [];
  for (let i = 0; i < list.length; i++) order.push(inbound ? list.length - 1 - i : i);
  order.forEach((i) => {
    const p = list[i];
    const all = pool.filter((n) => prefixMatch(n.key, p));
    const located = anchorOk && at ? all.filter((n) => n.hasLoc && hopKm(at, [n.lat, n.lon]) <= 50) : [];
    const fresh = located.filter((n) => !used.has(n.key));
    if (fresh.length === 1) {
      slots[i] = slotFrom(fresh[0], p, at);
      used.add(fresh[0].key);
      at = slots[i].at.slice();
      anchorOk = true;
      return;
    }
    if (located.length && !fresh.length) {
      slots[i] = blankHop(p, located.slice(0, 3).map((n) => n.name).filter(Boolean));
      return;
    }
    const names = (located.length > 1 ? located : all).slice(0, 3).map((n) => n.name).filter(Boolean);
    if (located.length > 1 || all.length > 1) {
      slots[i] = blankHop(p, names);
      anchorOk = false;
      return;
    }
    if (all.length === 1 && !all[0].hasLoc && !used.has(all[0].key)) {
      slots[i] = { pref: p, name: all[0].name, dash: true, at: null, km: null, noLoc: true, names: [], key: all[0].key, role: all[0].role || "", radioAt: all[0].radioAt || 0, dirSeen: all[0].dirSeen || 0 };
      used.add(all[0].key);
      anchorOk = false;
      return;
    }
    slots[i] = blankHop(p);
    anchorOk = false;
  });
  const you = radioPoint();
  const before = inbound ? null : you;
  const after = inbound ? you : null;
  const side = (i, dir, endPt) => {
    for (let j = i + dir; j >= 0 && j < slots.length; j += dir) {
      if (slots[j].at && !slots[j].dash && slots[j].key) return slots[j].at;
    }
    return endPt;
  };
  for (let i = 0; i < slots.length; i++) {
    const prev = side(i, -1, before);
    const next = side(i, 1, after);
    if (!prev || !next) continue;
    const opts = pool.filter((n) => {
      if (!n.hasLoc || !prefixMatch(n.key, slots[i].pref)) return false;
      const pt = [n.lat, n.lon];
      if (hopKm(pt, prev) > 50 || hopKm(pt, next) > 50) return false;
      if (outAndBack(prev, pt, next)) return false;
      const owner = slots.findIndex((s) => s.key === n.key && !s.dash);
      return owner < 0 || owner === i;
    });
    const cur = slots[i];
    const curOk = cur.at && cur.key && !cur.dash && opts.some((n) => n.key === cur.key);
    if (curOk) continue;
    if (opts.length === 1) {
      if (cur.key && cur.key !== opts[0].key) used.delete(cur.key);
      slots[i] = slotFrom(opts[0], slots[i].pref, prev);
      used.add(opts[0].key);
    } else if (cur.at) {
      if (cur.key) used.delete(cur.key);
      const names = opts.slice(0, 3).map((n) => n.name).filter(Boolean);
      slots[i] = blankHop(slots[i].pref, names);
    }
  }
  return slots;
}
function hopRow(h) {
  if (h.names && h.names.length) return h.pref + " · ambiguous: " + h.names.join(" / ");
  if (h.name && h.km != null) return h.name + " (" + h.pref + ") · " + Math.round(h.km) + " km";
  if (h.name && h.noLoc) return h.name + " (" + h.pref + ") · no location";
  if (h.name) return h.name + " (" + h.pref + ")";
  return (h.pref || "??") + " · dashed";
}
function senderPoint(who, key) {
  const n = String(who || "").trim().toLowerCase();
  const k = String(key || "").toLowerCase();
  const hit = (lat, lon) => finiteLL([lat, lon]) ? [Number(lat), Number(lon)] : null;
  for (const c of (S.radio && S.radio.contacts) || []) {
    const ck = String(c.key || "").toLowerCase();
    const cn = String(c.name || "").trim().toLowerCase();
    if ((k && ck.indexOf(k) === 0) || (n && cn === n)) {
      const at = c.hasLoc ? hit(c.lat, c.lon) : null;
      if (at) return at;
    }
  }
  for (const node of nodes || []) {
    const nk = String(node[0] || "").toLowerCase();
    const nn = String(node[1] || "").trim().toLowerCase();
    if ((k && nk.indexOf(k) === 0) || (n && nn === n)) {
      const at = hit(node[3], node[4]);
      if (at) return at;
    }
  }
  return null;
}
function fillGapPoints(items) {
  for (let i = 0; i < items.length; i++) {
    if (items[i].at) continue;
    let prev = i - 1, next = i + 1;
    while (prev >= 0 && !items[prev].at) prev--;
    while (next < items.length && !items[next].at) next++;
    if (prev < 0 || next >= items.length) continue;
    const t = (i - prev) / (next - prev);
    const a = items[prev].at, b = items[next].at;
    items[i].at = [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t];
    items[i].gap = true;
  }
}
function bearingDeg(a, b) {
  const r = Math.PI / 180;
  const y = Math.sin((b[1] - a[1]) * r) * Math.cos(b[0] * r);
  const x = Math.cos(a[0] * r) * Math.sin(b[0] * r) - Math.sin(a[0] * r) * Math.cos(b[0] * r) * Math.cos((b[1] - a[1]) * r);
  return Math.atan2(y, x) / r;
}
function clearPathLayer() {
  if (window.pathFocus && map) { map.removeLayer(window.pathFocus); window.pathFocus = null; }
}
function exitPathView(goBack) {
  const pv = pathView;
  pathView = null;
  clearPathLayer();
  document.body.classList.remove("path-view");
  const banner = document.getElementById("pathbanner");
  if (banner) banner.remove();
  if (pv && pv.saved) {
    setLiveMenu(pv.saved.liveMenu);
    livePanelOpen = pv.saved.livePanel;
    try { localStorage.setItem("meshtop-live-panel", livePanelOpen ? "1" : "0"); } catch (e) {}
    if (map && pv.saved.center) map.setView(pv.saved.center, pv.saved.zoom, { animate: false });
    if (screen === "map") refreshMapLive();
  }
  if (goBack && pv) {
    if (pv.backScreen) show(pv.backScreen);
    if (pv.reopen) pv.reopen();
  }
}
function enterPathView(spec) {
  spec = spec || {};
  closeMsgAct();
  if (typeof senderSheet !== "undefined" && senderSheet) { senderSheet = null; paintSender(); }
  pathDialog = false;
  const hops = spec.hops || [];
  const inbound = spec.inbound !== false;
  const resolved = resolveOrdered(hops, inbound);
  const you = radioPoint();
  const who = spec.who || "Sender";
  const senderAt = spec.senderAt || senderPoint(who, spec.senderKey);
  const items = [];
  if (inbound) {
    items.push({ kind: "end", label: who, at: senderAt, dash: !senderAt });
    resolved.forEach((h, i) => items.push({ kind: "hop", n: i + 1, label: h.dash ? "??" : (h.name || h.pref), at: h.at, dash: h.dash, pref: h.pref }));
    items.push({ kind: "you", label: "You", at: you, dash: !you });
  } else {
    items.push({ kind: "you", label: "You", at: you, dash: !you });
    resolved.forEach((h, i) => items.push({ kind: "hop", n: i + 1, label: h.dash ? "??" : (h.name || h.pref), at: h.at, dash: h.dash, pref: h.pref }));
    items.push({ kind: "end", label: who, at: senderAt, dash: !senderAt });
  }
  const bytes = spec.hashBytes || (hops[0] ? Math.round(String(hops[0]).length / 2) : 0);
  const chain = items.map((it) => it.kind === "hop" ? (it.n + " " + it.label) : it.label).join(" → ");
  const bannerText = (spec.kind || "Message path") + ": " + chain + " · " + resolved.length + " hop" + (resolved.length === 1 ? "" : "s") + (bytes ? " · " + bytes + "-byte" : "");
  if (!pathView) {
    const c = map && map.getCenter();
    pathView = {
      saved: {
        liveMenu: liveMenuOpen,
        livePanel: livePanelOpen,
        center: c ? [c.lat, c.lng] : null,
        zoom: map ? map.getZoom() : null
      }
    };
  }
  pathView.kind = spec.kind || "";
  pathView.backScreen = spec.backScreen || screen;
  pathView.reopen = spec.reopen || null;
  pathView.banner = bannerText;
  setLiveMenu(false);
  if (narrowMap()) livePanelOpen = false;
  show("map");
  document.body.classList.add("path-view");
  const wrap = document.getElementById("mapwrap") || document.body;
  let banner = document.getElementById("pathbanner");
  if (!banner) { banner = document.createElement("div"); banner.id = "pathbanner"; banner.className = "path-banner"; wrap.appendChild(banner); }
  banner.innerHTML = "<div class='path-banner-text' id='pathbannertext'></div>" +
    "<button type='button' class='btn' id='pathback'>Back to message</button><button type='button' class='btn' id='pathexit'>Exit path view</button>";
  document.getElementById("pathbannertext").textContent = bannerText;
  document.getElementById("pathback").onclick = () => exitPathView(true);
  document.getElementById("pathexit").onclick = () => exitPathView(false);
  if (map) {
    if (!map.getPane("pathfocus")) {
      const pane = map.createPane("pathfocus");
      pane.style.zIndex = "670";
      pane.style.pointerEvents = "none";
    }
    clearPathLayer();
    const group = L.layerGroup();
    const known = [];
    let run = 0;
    const flushRun = (nextAt) => {
      const prev = known.length ? known[known.length - 1] : null;
      if (run && prev && prev.at && nextAt) {
        const mid = [prev.at[0] + (nextAt[0] - prev.at[0]) * 0.5, prev.at[1] + (nextAt[1] - prev.at[1]) * 0.5];
        L.polyline([prev.at, nextAt], { color: "#ffb020", weight: 1.5, opacity: 0.55, dashArray: "5 6", pane: "pathfocus", interactive: false, className: "path-focus-line gap" }).addTo(group);
        const deg = bearingDeg(prev.at, nextAt);
        L.marker(mid, { pane: "pathfocus", interactive: false, icon: L.divIcon({ className: "path-arrow-wrap", html: "<div class='path-arrow' style='transform:rotate(" + deg.toFixed(0) + "deg)'>▲</div>", iconSize: [12, 12], iconAnchor: [6, 6] }) }).addTo(group);
        L.marker(mid, { pane: "pathfocus", interactive: false, icon: L.divIcon({ className: "hop-badge-wrap", html: "<div class='hop-badge gap'>" + run + " unknown hop" + (run === 1 ? "" : "s") + "</div>", iconSize: [8, 8], iconAnchor: [4, 16] }) }).addTo(group);
      }
      run = 0;
    };
    items.forEach((it) => {
      const knownHop = it.kind === "hop" && it.at && !it.dash;
      const knownEnd = it.kind !== "hop" && it.at;
      if (knownHop || knownEnd) {
        const hadRun = run > 0;
        flushRun(it.at);
        const prev = known.length ? known[known.length - 1] : null;
        if (!hadRun && prev && prev.at && hopKm(prev.at, it.at) >= 0.05) {
          L.polyline([prev.at, it.at], { color: "#ffb020", weight: 2.5, opacity: 0.8, pane: "pathfocus", interactive: false, className: "path-focus-line" }).addTo(group);
          const mid = [prev.at[0] + (it.at[0] - prev.at[0]) * 0.62, prev.at[1] + (it.at[1] - prev.at[1]) * 0.62];
          const deg = bearingDeg(prev.at, it.at);
          L.marker(mid, { pane: "pathfocus", interactive: false, icon: L.divIcon({ className: "path-arrow-wrap", html: "<div class='path-arrow' style='transform:rotate(" + deg.toFixed(0) + "deg)'>▲</div>", iconSize: [12, 12], iconAnchor: [6, 6] }) }).addTo(group);
        }
        known.push(it);
        return;
      }
      if (it.kind === "hop") run++;
    });
    flushRun(null);
    known.forEach((it) => {
      if (it.kind === "hop") {
        L.marker(it.at, { pane: "pathfocus", interactive: false, icon: L.divIcon({ className: "hop-badge-wrap", html: "<div class='hop-badge'>" + it.n + " " + esc(it.label) + "</div>", iconSize: [8, 8], iconAnchor: [4, 14] }) }).addTo(group);
      } else {
        const cls = it.kind === "you" ? "path-end you" : "path-end";
        L.marker(it.at, { pane: "pathfocus", interactive: false, icon: L.divIcon({ className: "path-end-wrap", html: "<div class='" + cls + "'>" + esc(it.label) + "</div>", iconSize: [8, 8], iconAnchor: [4, 14] }) }).addTo(group);
      }
    });
    group.addTo(map);
    window.pathFocus = group;
    const pts = items.filter((it) => it.at).map((it) => it.at);
    if (pts.length >= 2) {
      const phone = narrowMap();
      map.fitBounds(L.latLngBounds(pts), {
        paddingTopLeft: phone ? [28, 96] : [380, 96],
        paddingBottomRight: phone ? [28, 36] : [48, 36],
        maxZoom: 12,
        animate: false
      });
    } else if (pts.length === 1) map.setView(pts[0], 11, { animate: false });
    refreshMapLive();
  }
}
function drawMsgPath(m) {
  const p = (m && m.paths && m.paths[0]) || {};
  enterPathView({
    kind: "Message path",
    who: (m && m.who) || "Sender",
    hops: p.hops || [],
    inbound: true,
    hashBytes: p.hashBytes || 0,
    backScreen: screen,
    reopen: null
  });
}
function closeMsgAct() {
  msgAct = null;
  const box = document.getElementById("msgact");
  if (box) box.hidden = true;
}
function hopTitle(h) {
  if (h.names && h.names.length) return (h.pref || "??") + " · ambiguous: " + h.names.join(" / ");
  if (h.name) return h.name + " (" + h.pref + ")";
  return h.pref || "??";
}
function hopHeardBits(h) {
  const scope = (S && S.scope) || {};
  const now = Number(S && S.now) || Date.now();
  let at = 0, via = "";
  if (scope.reachable && Number(h.dirSeen) > 0) { at = Number(h.dirSeen); via = "CoreScope"; }
  else if (Number(h.radioAt) > 0) { at = Number(h.radioAt); via = "radio"; }
  if (!at) return { text: "never heard", quiet: false, at: 0 };
  return { text: via + " · " + piAgo(at), quiet: now - at > 6 * 3600 * 1000, at: at, via: via };
}
function hopDetailHtml(h) {
  if (h.names && h.names.length) return "<div class='hop-detail'>" + esc(hopTitle(h)) + "</div>";
  const heard = hopHeardBits(h);
  const bits = [];
  if (h.role) bits.push(h.role);
  if (h.km != null) bits.push(Math.round(h.km) + " km from previous");
  else if (h.noLoc) bits.push("no location");
  bits.push(heard.text);
  const quiet = heard.quiet ? " <span class='quiet-note'>quiet since " + esc(piWhen(heard.at)) + "</span>" : "";
  return "<div class='hop-detail'><b>" + esc(hopTitle(h)) + "</b><div class='small'>" + esc(bits.join(" · ")) + quiet + "</div></div>";
}
function deliveryHtml(m) {
  const rows = (m.attempts || []).map((a) => {
    const walked = a.flood ? [] : resolveOrdered(a.hops || [], false);
    const route = a.flood ? "flood" : (walked.map(hopTitle).join(" → ") || "path");
    const timeout = Number(a.timeoutMs) > 0 ? formatRtt(a.timeoutMs) : "—";
    return "<div class='small deliv-row'>" + esc(msgClockSec(a.at) || "—") + " · " + esc(route) + " · timeout " + esc(timeout) + " · " + esc(a.result || "sending") +
      walked.map(hopDetailHtml).join("") + "</div>";
  }).join("");
  return "<div class='card' id='deliv'><b>Delivery</b>" + (rows || "<p class='small'>No attempts yet.</p>") + "</div>";
}
function openMsgAct(m, channel) {
  msgAct = m;
  let box = document.getElementById("msgact");
  if (!box) {
    box = document.createElement("div");
    box.id = "msgact";
    document.body.appendChild(box);
  }
  box.hidden = false;
  box.className = "msg-sheet";
  const bytes = msgHashBytes(m);
  const hops = (m.paths && m.paths[0] && m.paths[0].hops) || [];
  const walked = resolveHopWalk(hops);
  const via = walked.map((h) => h.dash && h.label === "?? (ambiguous)" ? h.label : (h.label || h.pref)).join(" → ");
  box.innerHTML = "<div class='msg-sheet-card' role='dialog'>" +
    "<div class='msg-act-bar'><button type='button' id='msgactx'>×</button><b>Message actions</b></div>" +
    "<div class='bubble'><div class='tx'><b>" + esc(m.who || "") + "</b><div>" + mentionHtml(m.text) + "</div></div></div>" +
    "<button type='button' class='set-row'>Sent <span>" + esc(m.sentTs ? msgWhen(m.sentTs) : "—") + "</span></button>" +
    "<button type='button' class='set-row'>Received <span>" + esc(msgWhen(m.ts) || "—") + "</span></button>" +
    "<button type='button' class='set-row'>Path hash size <span>" + (bytes ? bytes + "-byte" : "—") + "</span></button>" +
    "<button type='button' class='set-row'>SNR <span>" + (m.snr != null ? sigBars(m.snr, m.rssi, m.noise, m.noise != null) + Number(m.snr).toFixed(1) + " dB" : "—") + "</span></button>" +
    "<button type='button' class='set-row'>RSSI <span>" + (function () {
      const paths = (m.paths || []);
      let rssi = m.rssi, noise = m.noise;
      for (const p of paths) {
        if (rssi == null && p.rssi != null) rssi = p.rssi;
        if (noise == null && p.noise != null) noise = p.noise;
      }
      if (rssi == null) return "—";
      return esc(rssiLine(rssi, noise, noise != null));
    })() + "</span></button>" +
    "<button type='button' class='set-row'>Hops <span>" + (Number(m.hops) === 0 ? "Direct" : (m.hops > 0 ? m.hops : "—")) + "</span></button>" +
    (m.mine && !channel ? deliveryHtml(m) : "") +
    (m.mine && !channel && Number(m.status) === 4 ? "<button type='button' class='set-row' data-act='retry'>Retry</button>" : "") +
    "<button type='button' class='set-row' data-act='copy'>Copy text</button>" +
    "<button type='button' class='set-row' data-act='reply'>Reply</button>" +
    "<button type='button' class='set-row' data-act='paths'>View message paths</button>" +
    "<div id='msgpaths' hidden></div>" +
    "<button type='button' class='set-row' data-act='block'>Block sender</button>" +
    "<button type='button' class='set-row danger' data-act='delete'>Delete</button></div>";
  box.dataset.via = via;
  box.querySelector("#msgactx").onclick = closeMsgAct;
  const retry = box.querySelector("[data-act=retry]");
  if (retry) retry.onclick = () => {
    send({ op: "send", conv: openConv, text: m.text || "" });
    closeMsgAct();
  };
  box.querySelector("[data-act=copy]").onclick = () => {
    const text = m.text || "";
    if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(text).catch(() => {});
    toast("Copied", text);
  };
  box.querySelector("[data-act=reply]").onclick = () => {
    const input = document.querySelector("#chatsay input, #say input");
    if (input) {
      input.value = "@" + (m.who || "") + " ";
      input.focus();
    }
    closeMsgAct();
  };
  box.querySelector("[data-act=paths]").onclick = () => {
    const slot = document.getElementById("msgpaths");
    if (!slot) return;
    slot.hidden = false;
    const walked = resolveOrdered((m.paths && m.paths[0] && m.paths[0].hops) || [], true);
    slot.innerHTML = "<ol class='trace-ol' id='msgpathlist'>" + walked.map((h) => "<li>" + esc(hopRow(h)) + "</li>").join("") + "</ol>" +
      "<button type='button' class='set-row' id='msgdraw'>Show on map</button>";
    const draw = document.getElementById("msgdraw");
    if (draw) draw.onclick = () => enterPathView({
      kind: "Message path", who: m.who || "Sender", hops: (m.paths && m.paths[0] && m.paths[0].hops) || [],
      inbound: true, hashBytes: (m.paths && m.paths[0] && m.paths[0].hashBytes) || 0, backScreen: screen,
      senderKey: m.key || "",
      reopen: () => openMsgAct(m, channel)
    });
  };
  box.querySelector("[data-act=block]").onclick = () => {
    if (!m.who) return;
    const cur = ((S.settings && S.settings.blockedSenders) || "").split(",").map((s) => s.trim()).filter(Boolean);
    if (!cur.some((s) => s.toLowerCase() === m.who.toLowerCase())) cur.push(m.who);
    if (!S.settings) S.settings = {};
    S.settings.blockedSenders = cur.join(", ");
    send({ op: "block", name: m.who, on: true });
    closeMsgAct();
    if (screen === "chatter") renderChatter();
    else renderMesh();
  };
  box.querySelector("[data-act=delete]").onclick = () => {
    if (!confirm("Remove this message from MESHtop on this Pi? The radio keeps its own copy.")) return;
    send({ op: "dropMsg", who: m.who || "", text: m.text || "", ts: m.ts || 0 });
    closeMsgAct();
  };
}
function wireMsgRows(root) {
  if (!root) return;
  root.querySelectorAll("[data-msg]").forEach((el) => {
    const open = () => {
      const m = el._msg;
      if (m) openMsgAct(m, el.dataset.chan === "1");
    };
    el.querySelectorAll(".dmretry").forEach((b) => {
      b.onpointerdown = (ev) => ev.stopPropagation();
      b.onclick = (ev) => {
        ev.stopPropagation();
        const m = el._msg;
        if (m) send({ op: "send", conv: openConv, text: m.text || "" });
      };
    });
    el.onclick = open;
    let hold = 0;
    el.onpointerdown = () => { hold = setTimeout(open, 450); };
    el.onpointerup = () => clearTimeout(hold);
    el.onpointerleave = () => clearTimeout(hold);
  });
}
function renderChatter() {
  const followChan = listFollow("chanlist", sortPref("chatter-channels") === "asc", "chatter-channels");
  const followMsg = listFollow("chatlist", true, "chatter-msgs");
  const chans = timeSort(S.channels || [], (c) => c.ts, "chatter-channels");
  if (!openChan && chans[0]) openChan = chans[0].name;
  const side = chans.map((c) => {
    const key = (c.name || "").replace(/^#/, "").toLowerCase();
    const hist = (S.histories && (S.histories[key] || S.histories[c.name])) || [];
    const n = unreadCount(c.name, hist);
    return "<div class='chan" + (c.name === openChan ? " on" : "") + "' data-n='" + esc(c.name) + "' data-h='" + esc(c.hash) + "'><b>" +
      esc(c.name) + "</b>" + (n ? " <span class='tag'>" + n + "</span>" : "") + "<div class='small'>" + esc(c.who) + ": " + esc(c.last) + "</div></div>";
  }).join("") || "<div class='pad muted'>No channels yet.</div>";
  const key = (openChan || "").replace(/^#/, "").toLowerCase();
  const hist = (S.histories && (S.histories[key] || S.histories[openChan] || S.histories[(openChan || "").toLowerCase()])) || [];
  const shown = mergeMsgs(chrono(visibleChat(openChan, hist), (m) => m.ts));
  const cut = unreadCut(openChan, shown);
  let divided = false;
  const scope = chatterScope();
  const msgs = shown.map((m) => {
    let div = "";
    if (!divided && !m.mine && Number(m.ts) > cut) { divided = true; div = "<div class='new-msgs'>New Messages</div>"; }
    const copies = m.copies > 1 ? " · " + m.copies + " paths" : "";
    return div + (m.mine ? bubbleHtml(m, true) : "<div class='bubble' data-msg='1'><div class='tx'><b>" + esc(m.who) + "</b><div>" + esc(m.text) + "</div>" +
      "<div class='small msg-meta'>" + esc(msgMeta(m) + copies) + "</div></div></div>");
  }).join("") ||
    "<div class='pad muted'>" + (hist.length && !shown.length ? "Nothing in this view. Try All messages." : "Open a channel to load its recent messages.") + "</div>";
  const radioCh = ((S.radio && S.radio.channels) || []).find((c) => (c.name || "").replace(/^#/, "").toLowerCase() === key);
  const radioConv = radioCh && ((S.radio.convs) || []).find((c) => c.channel && c.id === "c:" + radioCh.idx);
  const mine = ((radioConv && radioConv.msgs) || []).filter((m) => m.mine).slice(-6).map((m) => bubbleHtml(m, true)).join("");
  const composer = "<div class='chat-foot'>" + (radioCh
    ? "<form class='composer' id='chatsay'>" + composerFields(textMaxFor(radioCh.name, true), "Send on " + esc(radioCh.name)) + "<button>Send</button></form>" +
      (mine ? "<div class='pad chat-note'>" + mine + "</div>" : "")
    : "<div class='pad small chat-note'>This channel is not on the radio, so a message from here would not go out. Add it under Settings → Radio, or send a direct message from Mesh → Chats.</div>") + "</div>";
  const muted = ((S.settings && S.settings.mutedChannels) || "").toLowerCase().includes((openChan || "").toLowerCase());
  const scopeSel = ["all", "radio", "area"].map((v) => "<option value='" + v + "'" + (scope === v ? " selected" : "") + ">" +
    (v === "all" ? "All messages" : v === "radio" ? "Heard by my radio" : "Senders in my area") + "</option>").join("");
  const shell = document.getElementById("chatlist");
  const act = document.getElementById("msgact");
  if (shell && act && !act.hidden && document.getElementById("chanlist")) {
    const sideEl = document.getElementById("chanlist");
    const head = sideEl.querySelector(".pad");
    sideEl.innerHTML = (head ? head.outerHTML : "") + side;
    shell.innerHTML = msgs;
    wireChatter(shown);
    return;
  }
  $("#view").innerHTML = "<div class='split'><div class='side' id='chanlist'><div class='pad row'>" + sortButton("chatter-channels") + "</div>" + side + "</div><div class='chat-pane'><div class='row pad chat-head'><h2 style='margin:0'>" +
    esc(openChan || "Chatter") + "</h2><select id='chatterScope'>" + scopeSel + "</select><button class='btn' id='mute'>" + (muted ? "Unmute" : "Mute alerts") + "</button>" + sortButton("chatter-msgs") + "</div><div class='list chat-log' id='chatlist'>" + msgs + "</div>" + composer +
    "<div class='msg-act' id='msgact' hidden></div></div></div>";
  followChan();
  followMsg();
  wireSort("chatter-channels", renderChatter);
  wireSort("chatter-msgs", renderChatter);
  wireChatter(shown);
}
function wireChatter(shown) {
  const list = document.getElementById("chatlist");
  if (list) {
    const rows = list.querySelectorAll("[data-msg]");
    rows.forEach((el, i) => { el._msg = shown[i]; });
    wireMsgRows(list);
  }
  document.querySelectorAll("#chanlist .chan").forEach((el) => el.onclick = () => {
    openChan = el.dataset.n;
    delete chatterCut[String(openChan || "").toLowerCase()];
    send({ op: "history", channel: el.dataset.n, hash: el.dataset.h });
    renderChatter();
  });
  const mute = $("#mute");
  if (mute) mute.onclick = () => {
    const name = openChan || "";
    const mutedNow = ((S.settings && S.settings.mutedChannels) || "").toLowerCase().includes(name.toLowerCase());
    const cur = ((S.settings && S.settings.mutedChannels) || "").split(",").map((s) => s.trim()).filter(Boolean);
    const next = mutedNow ? cur.filter((s) => s.toLowerCase() !== name.toLowerCase()) : cur.concat([name]);
    if (!S.settings) S.settings = {};
    S.settings.mutedChannels = next.join(", ");
    send({ op: "mute", channel: name, on: !mutedNow });
    renderChatter();
  };
  const sel = $("#chatterScope");
  if (sel) sel.onchange = () => {
    if (!S.settings) S.settings = {};
    S.settings.chatterScope = sel.value;
    send({ op: "chatterScope", scope: sel.value });
    renderChatter();
  };
  const say = document.getElementById("chatsay");
  wireComposer(say);
  if (say) say.onsubmit = (ev) => {
    ev.preventDefault();
    const text = new FormData(say).get("text");
    const ch = ((S.radio && S.radio.channels) || []).find((c) => (c.name || "").replace(/^#/, "").toLowerCase() === (openChan || "").replace(/^#/, "").toLowerCase());
    if (text && ch) send({ op: "send", conv: "c:" + ch.idx, text });
    say.reset();
    toast("Sending", "");
  };
}

function renderNodes() {
  const cards = timeSort(S.myNodes || [], (c) => c.last, "nodes").map((c) => {
    const st = c.status === 0 ? "ok" : c.status === 1 ? "warn" : "bad";
    const label = c.status === 0 ? "active" : c.status === 1 ? "quiet" : "silent";
    return "<div class='card'><div><span class='dot " + st + "'></span><b>" + esc(c.name) + "</b></div>" +
      "<div class='small'>" + esc(c.role) + " · " + label + " · " + ago(c.last) + "</div>" +
      "<div class='small'>" + (c.today >= 0 ? c.today + " today" : "—") + " · " + (c.observers >= 0 ? c.observers + " observers" : "") +
      (c.snr != null ? " · " + Number(c.snr).toFixed(1) + " dB" : "") + "</div>" +
      "<div class='row' style='margin-top:8px'><button class='btn' data-k='" + esc(c.key) + "'>Remove</button></div></div>";
  }).join("");
  $("#view").innerHTML = "<div class='pad'><h2>My Nodes</h2><div class='row'><p class='muted'>Saved nodes, and a note when one goes quiet. Save one from the map, or list names below.</p>" + sortButton("nodes") + "</div>" +
    "<div class='grid cards'>" + (cards || "<div class='card muted'>None yet. Tap a node on the map.</div>") + "</div>" +
    "<form id='addnode' class='row' style='margin-top:14px'><input name='name' placeholder='Name or key prefix'><button>Add</button></form></div>";
  $("#view").querySelectorAll(".card button").forEach((b) => b.onclick = () => {
    S.myNodes = (S.myNodes || []).filter((c) => c.key !== b.dataset.k);
    send({ op: "mynode", key: b.dataset.k, name: "", on: false });
    renderNodes();
  });
  wireSort("nodes", renderNodes);
  $("#addnode").onsubmit = (ev) => {
    ev.preventDefault();
    const name = new FormData(ev.target).get("name");
    send({ op: "settings", myNodesText: ((S.settings.myNodesText || "") + ", " + name).replace(/^, /, "") });
  };
}

function renderMesh() {
  const followMsgs = listFollow("msgs", true, "mesh-msgs");
  const followSide = listFollow("meshside", sortPref("mesh-convs") === "asc", "mesh-convs");
  const followContacts = listFollow("meshcontacts", sortPref("mesh-contacts") === "asc", "mesh-contacts");
  const r = S.radio || {};
  if (meshTab === "radio") meshTab = "chats";
  const bare = screen === "chats" || screen === "channels" || screen === "contacts" || screen === "chatter" || screen === "nodes";
  const tabs = bare ? "" : ["chats", "contacts", "repeaters"].map((t) =>
    "<button data-t='" + t + "' class='" + (meshTab === t ? "on" : "") + "'>" + t[0].toUpperCase() + t.slice(1) + "</button>").join("");
  let body = "";
  if (meshTab === "chats" || meshTab === "channels") {
    body = meshChats(r);
    if (body == null) { wireMesh(r); return; }
  } else if (meshTab === "contacts") body = meshContacts(r);
  else if (meshTab === "repeaters") body = meshRepeaters(r);
  else {
    try { body = meshRadio(r); }
    catch (e) { body = "<pre id='radiodesk'>" + esc(e && e.stack || e) + "</pre>"; }
  }
  const savedShare = (meshTab !== "chats" && meshTab !== "contacts" && meshTab !== "repeaters") ? takeShareNode(r) : null;
  $("#view").innerHTML = (tabs ? "<div class='tabs'>" + tabs + "</div>" : "") + body;
  putShareNode(savedShare);
  if (meshTab === "chats" || meshTab === "channels") {
    const rows = document.querySelectorAll("#msgs [data-msg]");
    rows.forEach((el, i) => { el._msg = meshShown[i]; });
    wireMsgRows(document.getElementById("msgs"));
  }
  followMsgs();
  followSide();
  followContacts();
  $("#view").querySelectorAll(".tabs button").forEach((b) => b.onclick = () => { meshTab = b.dataset.t; renderMesh(); });
  wireSort("mesh-convs", renderMesh);
  wireSort("mesh-msgs", renderMesh);
  wireSort("mesh-contacts", renderMesh);
  wireSort("mesh-repeaters", renderMesh);
  wireSort("neighbours", renderMesh);
  wireSort("repeater-log", renderMesh);
  wireMesh(r);
}
function parseContactInput(raw) {
  const s = String(raw || "").trim();
  if (!s) return null;
  if (/^meshcore:\/\//i.test(s)) {
    try {
      const p = new URL(s).searchParams;
      const key = (p.get("public_key") || "").toLowerCase();
      if (/^[0-9a-f]{64}$/.test(key)) {
        const t = parseInt(p.get("type") || "1", 10);
        return { key: key, name: (p.get("name") || "").slice(0, 32), type: t >= 1 && t <= 4 ? t : 1 };
      }
    } catch (e) { /* fall through to the bare-hex scan */ }
  }
  const hex = s.match(/[0-9a-fA-F]{64}/);
  if (hex) return { key: hex[0].toLowerCase(), name: "", type: 1 };
  return null;
}
function addContactForm() {
  return "<div class='manage-pop' id='addpop'" + (addOpen ? "" : " hidden") + "><form class='row' id='addcontact'><input name='k' placeholder='Paste a public key or a meshcore://contact/add link' autocomplete='off'><button>Add</button></form>" +
    "<button type='button' class='btn' id='qrscan'>Scan QR code</button></div>";
}
function scanContactQR() {
  if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) { toast("This browser can't open the camera", ""); return; }
  const box = document.createElement("div");
  box.style.cssText = "position:fixed;inset:0;background:rgba(0,0,0,.85);z-index:99;display:flex;align-items:center;justify-content:center;flex-direction:column;gap:10px";
  box.innerHTML = "<video id='qrvid' playsinline muted style='max-width:90vw;max-height:70vh'></video><div class='small' id='qrstat'>Point at a MeshCore contact QR code</div><button class='btn' id='qrclose'>Close</button>";
  document.body.appendChild(box);
  let stream = null, timer = 0;
  const close = () => { if (timer) clearInterval(timer); if (stream) stream.getTracks().forEach((t) => t.stop()); box.remove(); };
  box.querySelector("#qrclose").onclick = close;
  navigator.mediaDevices.getUserMedia({ video: { facingMode: "environment" } }).then((s) => {
    stream = s;
    const vid = box.querySelector("#qrvid");
    vid.srcObject = s;
    vid.play();
    if (!("BarcodeDetector" in window)) { box.querySelector("#qrstat").textContent = "This browser has no QR scanner (BarcodeDetector). Paste the meshcore:// link instead."; return; }
    const det = new BarcodeDetector({ formats: ["qr_code"] });
    timer = setInterval(async () => {
      try {
        const codes = await det.detect(vid);
        if (!codes.length) return;
        const txt = codes[0].rawValue || "";
        const parsed = parseContactInput(txt);
        if (parsed && parsed.key) {
          close();
          send({ op: "contactAddKey", key: parsed.key, name: parsed.name, type: parsed.type });
          toast("Adding contact" + (parsed.name ? ": " + parsed.name : ""), "");
        } else if (/meshcore:\/\//i.test(txt)) {
          close();
          toast("That QR code isn't a MeshCore contact link", "");
        }
      } catch (e) { /* keep scanning */ }
    }, 400);
  }).catch(() => { box.querySelector("#qrstat").textContent = "Camera blocked - allow camera access for this page."; });
}

const RETAIN_MS = { "1h": 3600000, "12h": 12 * 3600000, "24h": 86400000, "7d": 7 * 86400000, "0": 0 };
function retainChoice(name) {
  try { return localStorage.getItem("meshtop-retain-" + String(name || "").toLowerCase()) || "12h"; } catch (e) { return "12h"; }
}
function retainLabel(name) {
  return { "1h": "1 Hour", "12h": "12 Hours", "24h": "24 Hours", "7d": "7 Days", "0": "Forever" }[retainChoice(name)] || "12 Hours";
}
function retainOk(name, ts) {
  const c = retainChoice(name);
  if (c === "0") return true;
  const now = (S && S.now) ? Number(S.now) : Date.now();
  return !ts || now - Number(ts) <= (RETAIN_MS[c] || RETAIN_MS["12h"]);
}
function heardLabel(c) {
  if (c && Number(c.heard) > 0) return piAgo(c.heard);
  if (c && Number(c.advert) > 0) return "advert " + piAgo(c.advert) + " (sender clock)";
  return "never heard";
}
function piWhen(ts) {
  const d = piParts(ts);
  if (!d) return "";
  const p = (x) => String(x).padStart(2, "0");
  const hm = p(d.h) + ":" + p(d.m);
  const now = piParts((S && S.now) || Date.now());
  if (now && d.Y === now.Y && d.M === now.M && d.D === now.D) return hm;
  return MSG_MONTHS[d.M] + " " + d.D + " " + hm;
}
function piAgo(ts) {
  if (!ts) return "never";
  const now = (S && S.now) ? Number(S.now) : Date.now();
  const s = Math.max(0, Math.round((now - Number(ts)) / 1000));
  if (s < 60) return s + "s ago";
  if (s < 3600) return Math.round(s / 60) + "m ago";
  if (s < 86400) return Math.round(s / 3600) + "h ago";
  return Math.round(s / 86400) + "d ago";
}
function notifyMode(name) {
  const key = String(name || "").toLowerCase();
  const list = ((S.settings && S.settings.mutedChannels) || "").split(",").map((s) => s.trim()).filter(Boolean);
  if (list.some((s) => s.toLowerCase() === "m:" + key)) return "mentions";
  if (list.some((s) => s.toLowerCase() === key)) return "off";
  return "all";
}
function setNotify(name, mode) {
  const key = String(name || "").toLowerCase();
  let cur = ((S.settings && S.settings.mutedChannels) || "").split(",").map((s) => s.trim()).filter(Boolean);
  cur = cur.filter((s) => { const x = s.toLowerCase(); return x !== key && x !== "m:" + key; });
  if (mode === "off") cur.push(name);
  if (mode === "mentions") cur.push("m:" + name);
  if (!S.settings) S.settings = {};
  S.settings.mutedChannels = cur.join(", ");
  send({ op: "mute", channel: name, on: mode === "off" });
  send({ op: "mute", channel: "m:" + name, on: mode === "mentions" });
}
function contactByWho(who) {
  const w = String(who || "").trim().toLowerCase();
  if (!w) return null;
  return ((S.radio && S.radio.contacts) || []).find((c) => String(c.name || "").toLowerCase() === w) || null;
}
function openPerson(who, msg) {
  const c = contactByWho(who);
  if (c) { detailKey = c.key; pathDialog = false; show("contacts"); return; }
  senderSheet = { who: who || "", msg: msg || null };
  paintSender();
}
function channelKindLabel(name) {
  const ch = ((S.radio && S.radio.channels) || []).find((c) => String(c.name || "").toLowerCase() === String(name || "").toLowerCase());
  if (!ch) return "Channel";
  return ["Public Channel", "Hashtag channel", "Private channel"][ch.kind] || "Channel";
}
function channelSettingsHtml(r, conv) {
  const name = (conv && conv.title) || "";
  const msgs = (conv && conv.msgs) || [];
  const people = [];
  const seen = {};
  msgs.forEach((m) => {
    const w = String(m.who || "").trim();
    if (!w || seen[w.toLowerCase()]) return;
    seen[w.toLowerCase()] = 1;
    people.push(w);
  });
  const back = "<button type='button' class='btn' id='chanback'>Back</button>";
  if (chanPage === "notify") {
    const mode = notifyMode(name);
    return "<div class='pad detail'>" + back + "<h2>Notifications</h2>" +
      ["all", "mentions", "off"].map((v) => "<button type='button' class='set-row' data-note='" + v + "'>" +
        (v === "all" ? "All" : v === "mentions" ? "Mentions only" : "Off") + (mode === v ? " <b>✓</b>" : "") + "</button>").join("") + "</div>";
  }
  if (chanPage === "retain") {
    const cur = retainChoice(name);
    return "<div class='pad detail'>" + back + "<h2>Message retention</h2><p class='small'>This browser hides older messages. The radio keeps its own copy.</p>" +
      [["1h", "1 Hour"], ["12h", "12 Hours"], ["24h", "24 Hours"], ["7d", "7 Days"], ["0", "Forever"]].map(([v, lab]) =>
        "<button type='button' class='set-row' data-keep='" + v + "'>" + lab + (cur === v ? " <b>✓</b>" : "") + "</button>").join("") + "</div>";
  }
  if (chanPage === "people") {
    return "<div class='pad detail'>" + back + "<h2>Participants</h2>" +
      (people.map((w) => "<button type='button' class='set-row who-open' data-who='" + esc(w) + "'>" + esc(w) + " <span>›</span></button>").join("") || "<p class='small'>No senders in this history yet.</p>") +
      "</div>";
  }
  if (chanPage === "blocked") {
    const list = ((S.settings && S.settings.blockedSenders) || "").split(",").map((s) => s.trim()).filter(Boolean);
    return "<div class='pad detail'>" + back + "<h2>Blocked senders</h2>" +
      (list.map((w) => "<div class='set-row'><b>" + esc(w) + "</b><button type='button' class='btn' data-unblock='" + esc(w) + "'>Unblock</button></div>").join("") || "<p class='small'>Nobody is blocked.</p>") +
      "</div>";
  }
  const ch = ((S.radio && S.radio.channels) || []).find((c) => String(c.name || "").toLowerCase() === name.toLowerCase());
  return "<div class='pad detail'><button type='button' class='btn' id='chanback'>Back</button>" +
    "<div class='chan-hero'><span class='chan-ico lg' style='background:" + nameColor(name || "#") + "'>" + esc((name || "#").replace(/^#/, "").slice(0, 1).toUpperCase()) + "</span>" +
    "<h2>" + esc(name || "Channel") + "</h2><p class='small'>" + esc(channelKindLabel(name)) + "</p>" +
    "<div class='row'><span class='pill'>" + people.length + " participants</span><span class='pill'>" + msgs.length + " messages</span></div></div>" +
    "<button type='button' class='set-row' data-pg='notify'>Notifications <span>" + ({ all: "All", mentions: "Mentions only", off: "Off" }[notifyMode(name)]) + " ›</span></button>" +
    "<button type='button' class='set-row' data-pg='retain'>Message retention <span>" + esc(retainLabel(name)) + " ›</span></button>" +
    "<button type='button' class='set-row' data-pg='people'>Participants <span>" + people.length + " ›</span></button>" +
    "<button type='button' class='set-row' data-pg='blocked'>Blocked senders <span>›</span></button>" +
    "<button type='button' class='set-row' id='chanrename'>Rename channel <span>›</span></button>" +
    "<button type='button' class='set-row' id='chanshare'>Channel setup on this radio <span>›</span></button>" +
    (ch ? "<p class='small'>Slot " + ch.idx + ". Secrets stay under Settings → Radio → Channels.</p>" : "") +
    "<button type='button' class='set-row danger' id='chandrop'>Delete message history</button></div>";
}
function regionCodes() {
  const raw = S && S.settings ? S.settings.regionCodes : "*";
  const list = String(raw == null ? "*" : raw).split(",").map((s) => s.trim().toLowerCase()).filter(Boolean);
  if (list.indexOf("*") < 0) list.unshift("*");
  return list;
}
function regionSuggestions() {
  const sc = (S && S.scope) || {};
  if (!sc.reachable || sc.state === "off" || sc.state === "offline") return [];
  const have = {};
  regionCodes().forEach((c) => { have[c] = 1; });
  return (S.regionSuggest || []).filter((c) => c && c !== "*" && !have[c]);
}
function regionSupported() {
  const r = (S && S.radio) || {};
  return radioLinked(r) && (Number(r.fwCode) || 0) >= 8;
}
function channelScopeSetting(name) {
  const raw = (S && S.settings && S.settings.regionChannels) || "";
  const want = String(name || "").toLowerCase();
  let found = null;
  String(raw).split("|").forEach((part) => {
    const i = part.indexOf("=");
    if (i <= 0) return;
    if (part.slice(0, i).toLowerCase() === want) found = part.slice(i + 1).toLowerCase();
  });
  return found;
}
function effectiveScope(name) {
  const set = channelScopeSetting(name);
  if (set === "*") return "";
  if (set) return set;
  const d = (S && S.settings && S.settings.regionDefault) || "";
  if (!d || d === "*") return "";
  return String(d).toLowerCase();
}
function textMaxFor(name, channel) {
  if (channel) return effectiveScope(name) ? 140 : 150;
  const d = (S && S.settings && S.settings.regionDefault) || "";
  return d && d !== "*" ? 140 : 150;
}
function composerFields(max, placeholder) {
  return "<input name='text' maxlength='" + max + "' placeholder='" + placeholder + "' autocomplete='off' data-max='" + max + "'>" +
    "<span class='say-count' data-saycount>0/" + max + "</span>";
}
function wireComposer(form) {
  if (!form) return;
  const input = form.querySelector("input[name=text]");
  const count = form.querySelector("[data-saycount]");
  if (!input || input.dataset.counted) return;
  input.dataset.counted = "1";
  const paint = () => {
    const max = Number(input.getAttribute("maxlength")) || 150;
    if (input.value.length > max) input.value = input.value.slice(0, max);
    if (count) count.textContent = input.value.length + "/" + max;
  };
  input.addEventListener("input", paint);
  paint();
}
function regionNote() {
  const r = (S && S.radio) || {};
  const fw = Number(r.fwCode) || 0;
  if (!radioLinked(r)) return "Connect the radio to change this.";
  if (fw > 0 && fw < 8) return "This firmware does not support region scopes.";
  if (fw >= 11) return "Default is stored on the radio.";
  return "Kept on the Pi and applied to each flood.";
}
function scopeChoices(current, includeFollow) {
  const codes = regionCodes().filter((c) => c !== "*");
  const rows = [];
  if (includeFollow) rows.push(["", "Follow default"]);
  rows.push(["*", "Unscoped"]);
  codes.forEach((c) => rows.push([c, c]));
  return rows.map((row) => {
    const on = (current || "") === row[0] || (!current && row[0] === "" && includeFollow);
    return "<button type='button' class='menu-item" + (on ? " on" : "") + "' data-scope='" + esc(row[0]) + "'>" + esc(row[1]) + "</button>";
  }).join("");
}
function regionSettingsCard() {
  const ok = regionSupported();
  const cur = (S.settings && S.settings.regionDefault) || "";
  const codes = regionCodes();
  const opts = "<option value=''" + (cur ? "" : " selected") + ">None</option><option value='*'" + (cur === "*" ? " selected" : "") + ">Unscoped</option>" +
    codes.filter((c) => c !== "*").map((c) => "<option value='" + esc(c) + "'" + (cur === c ? " selected" : "") + ">" + esc(c) + "</option>").join("");
  const chips = codes.map((c) => "<span class='region-pill'>" + esc(c) +
    (ok && c !== "*" ? "<button type='button' class='x' data-rmregion='" + esc(c) + "' aria-label='Remove " + esc(c) + "'>×</button>" : "") +
    "</span>").join("");
  const sug = regionSuggestions();
  const sugHtml = sug.length ? "<div class='region-suggest'><span class='small'>Suggested nearby</span>" +
    sug.map((c) => "<button type='button' class='region-pill suggest' data-addregion='" + esc(c) + "'>" + esc(c) + "</button>").join("") +
    "</div>" : "";
  return "<section class='card set-sec' id='sec-region'><h2>Region scope</h2>" +
    "<p class='small'>Flood region for channels without their own scope, and the first direct message.</p>" +
    "<p class='small'>" + esc(regionNote()) + "</p>" +
    "<label>Default<select id='regiondefault'" + (ok ? "" : " disabled") + ">" + opts + "</select></label>" +
    "<div class='region-codes'>" + chips + "</div>" +
    "<form id='regionadd' class='row region-add'><input name='code' placeholder='Add a code' maxlength='30'" + (ok ? "" : " disabled") + ">" +
    "<button type='submit' class='btn act'" + (ok ? "" : " disabled") + ">Add</button></form>" + sugHtml + "</section>";
}
function meshChats(r) {
  const wantCh = meshTab === "channels" || screen === "channels";
  const convs = timeSort(r.convs || [], (c) => c.last, "mesh-convs").filter((c) => !!c.channel === wantCh);
  if (!convs.some((c) => c.id === openConv)) openConv = convs[0] ? convs[0].id : "";
  const side = convs.map((c) => "<div class='conv" + (c.id === openConv ? " on" : "") + "' data-id='" + esc(c.id) + "'><b>" + esc(c.title) +
    "</b> <span class='small route-lab'>" + esc(c.channel ? "channel" : routeLabel(contactForConv(c))) + "</span>" +
    (c.unread ? " <span class='tag'>" + c.unread + "</span>" : "") + "</div>").join("") || "<div class='pad muted'>No conversations yet.</div>";
  const conv = (r.convs || []).find((c) => c.id === openConv);
  let raw = mergeMsgs(chrono((conv && conv.msgs) || [], (m) => m.ts));
  if (publicStream && conv && conv.channel) {
    const key = String(conv.title || "").replace(/^#/, "").toLowerCase();
    const hist = (S.histories && (S.histories[key] || S.histories[conv.title])) || [];
    const have = {};
    raw.forEach((m) => { if (m.text) have[m.text] = 1; });
    const extra = hist.filter((m) => m && m.text && !have[m.text]);
    if (extra.length) raw = mergeMsgs(chrono(raw.concat(extra), (m) => m.ts));
  }
  if (wantCh) raw = raw.filter((m) => retainOk((conv && conv.title) || "", m.ts));
  meshShown = raw;
  const cut = unreadCut(openConv || "", raw);
  let divided = false;
  const msgs = raw.map((m) => {
    let div = "";
    if (!divided && !m.mine && Number(m.ts) > cut) { divided = true; div = "<div class='new-msgs'>New Messages</div>"; }
    return div + bubbleHtml(m, wantCh);
  }).join("");
  const shell = document.getElementById("msgs");
  const act = document.getElementById("msgact");
  if (shell && act && msgAct && !act.hidden && (meshTab === "chats" || meshTab === "channels")) {
    shell.innerHTML = msgs || "<div class='muted'>Pick a chat.</div>";
    const rows = shell.querySelectorAll("[data-msg]");
    rows.forEach((el, i) => { el._msg = raw[i]; });
    wireMsgRows(shell);
    if (msgAct) {
      const live = raw.find((x) => x && x.ts === msgAct.ts && x.text === msgAct.text && !!x.mine === !!msgAct.mine);
      if (live && (live.status !== msgAct.status || (live.attempts || []).length !== (msgAct.attempts || []).length || live.rttMs !== msgAct.rttMs))
        openMsgAct(live, wantCh);
    }
    return null;
  }
  const openTitle = (conv && conv.title) || "";
  if (wantCh && chanPage) return channelSettingsHtml(r, conv);
  const sideTools = "<div class='pad row tight'>" + sortButton("mesh-convs") +
    (wantCh ? "<label class='row'><input type='checkbox' id='pubstream'" + (publicStream ? " checked" : "") + "> Public stream</label>" : "") + "</div>";
  const unreadOthers = convs.reduce((n, c) => n + (c.id === openConv ? 0 : (c.unread || 0)), 0);
  const scopeCode = wantCh ? effectiveScope(openTitle) : "";
  const sayMax = textMaxFor(openTitle, wantCh);
  const scopeMenu = chanMenuOpen && wantCh
    ? "<div class='chan-pop' id='chanpop'><button type='button' class='menu-item' id='chanpages'>Channel settings</button>" +
      "<button type='button' class='menu-item' id='chanscope'" + (regionSupported() ? "" : " disabled") + ">Set Region Scope</button>" +
      (regionSupported() ? "" : "<p class='small scope-note'>" + esc(regionNote()) + "</p>") +
      (scopePickOpen && regionSupported()
        ? "<div class='scope-pick'>" + scopeChoices(channelScopeSetting(openTitle) || "", true) + "</div>"
        : "") + "</div>"
    : "";
  const head = wantCh
    ? "<div class='chan-head'><button type='button' class='btn chat-back' id='chatback'>‹" + (unreadOthers ? "<span class='tag'>" + unreadOthers + "</span>" : "") + "</button>" +
      "<span class='chan-ico' style='background:" + nameColor(openTitle || "#") + "'>" + esc((openTitle || "#").replace(/^#/, "").slice(0, 1).toUpperCase()) + "</span>" +
      "<div class='chan-titles'><b class='who-open' data-who=''>" + esc(openTitle || "Channel") + "</b>" +
      (scopeCode ? "<div class='small' id='chanregion'>Region: " + esc(scopeCode) + "</div>" : "") + "</div>" +
      "<button type='button' class='btn icon' id='chanmenu' title='Channel settings'>⋮</button>" + scopeMenu + "</div>" +
      "<div class='retain-row'><span class='pill'>" + esc(retainLabel(openTitle)) + "</span></div>"
    : "<div class='chan-head'><button type='button' class='btn chat-back' id='chatback'>‹" + (unreadOthers ? "<span class='tag'>" + unreadOthers + "</span>" : "") + "</button>" +
      "<button type='button' class='avatar who-open' data-who='" + esc(openTitle) + "' style='background:" + nameColor(openTitle || "?") + "'>" + esc(initials(openTitle)) + "</button>" +
      "<div class='chan-titles'><b class='who-open' data-who='" + esc(openTitle) + "'>" + esc(openTitle || "Chat") + "</b>" +
      "<div class='small route-lab' id='chatroute'>" + esc(routeLabel(contactForConv(conv))) + "</div></div>" +
      "<button type='button' class='btn icon' id='chatinfo' title='Contact details'>i</button></div>";
  return "<div class='split" + (chatFocus ? " chat-open" : "") + "'><div class='side' id='meshside'>" + sideTools + side +
    "</div><div class='thread'>" + head + "<div class='msgs' id='msgs'>" + (msgs || "<div class='muted'>Pick a chat.</div>") +
    "</div><form class='composer' id='say'>" + composerFields(sayMax, "Message") + "<button>Send</button></form>" +
    "<div class='msg-act' id='msgact' hidden></div></div></div>";
}
function contactDetailHtml(r, c) {
  const types = ["", "companion", "repeater", "room", "sensor"];
  const walked = c.pathLen < 0 ? [] : resolveHopWalk(c.route || []);
  const radio = r || {};
  let dist = "";
  if (c.hasLoc && radio.hasLoc) dist = miles([Number(radio.lat), Number(radio.lon)], [Number(c.lat), Number(c.lon)]).toFixed(1) + " mi";
  const conv = (radio.convs || []).find((x) => x.id === "d:" + String(c.key).slice(0, 12));
  let snr = null, rssi = null, noise = null;
  ((conv && conv.msgs) || []).forEach((m) => {
    if (m.snr != null) snr = m.snr;
    if (m.rssi != null) rssi = m.rssi;
    if (m.noise != null) noise = m.noise;
    (m.paths || []).forEach((p) => {
      if (p.rssi != null) rssi = p.rssi;
      if (p.noise != null) noise = p.noise;
      if (p.snr != null) snr = p.snr;
    });
  });
  const link = meshContactLink(c.name || "", c.key);
  const rep = c.type === 2 || c.type === 3;
  const tools = rep ? "<div class='card'><h2>Repeater</h2><div class='row'><input id='rpw' type='password' placeholder='Repeater password'><button class='btn' id='login'>Log in</button>" +
    "<button class='btn' id='rstat'>Status</button><button class='btn' id='rneigh'>Neighbours</button><button class='btn' id='trace'>Trace</button></div>" +
    "<form class='row' id='cli'><input name='cmd' placeholder='ver, clock, …'><button>Send</button></form></div>" : "";
  return "<div class='pad detail'><button type='button' class='btn' id='detailback'>Back</button>" +
    "<div class='chan-hero'><span class='chan-ico lg' style='background:" + nameColor(c.name || "?") + "'>" + esc(initials(c.name)) + "</span>" +
    "<h2>" + esc(c.name || "Contact") + "</h2><p class='small'>" + esc(types[c.type] || "contact") + " · " + esc(heardLabel(c)) + "</p></div>" +
    "<div class='card'><div class='small'>Public key</div><div class='share-text' id='detailkey'>" + esc(c.key) + "</div><button type='button' class='btn' id='copykey'>Copy</button></div>" +
    "<div class='card'><div class='small'>Share link</div><div class='share-text'>" + esc(link) + "</div>" +
    "<button type='button' class='btn' data-act='qr' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "'>QR</button></div>" +
    "<div class='card'><div class='small'>Location</div><p>" + (c.hasLoc ? esc(Number(c.lat).toFixed(5) + ", " + Number(c.lon).toFixed(5)) : "No position") +
    (dist ? " · " + dist + " from this radio" : "") + "</p>" +
    (c.hasLoc ? "<button type='button' class='btn' id='showmap'>Show on map</button>" : "") +
    (snr != null || rssi != null ? "<p class='small'>" + (snr != null ? sigBars(snr, rssi, noise, noise != null) + Number(snr).toFixed(1) + " dB" : "") + (rssi != null ? " · " + rssiLine(rssi, noise, noise != null) : "") + "</p>" : "") +
    "<div class='sig-head'><span class='small'>" + (sigFor(c.key).some((s) => String(s.key || "").length) && sigFor(c.key) !== (S.sig || []) ? "This contact, as this radio heard it" : "Recent RSSI this radio heard") + "</span>" +
    sparkSvg(sigFor(c.key), noise != null ? noise : noiseNow()) + "</div></div>" +
    (function () {
      const id = "d:" + String(c.key || "").slice(0, 12);
      const conv = (r.convs || []).find((x) => x.id === id);
      const msgs = ((conv && conv.msgs) || []).slice(-4);
      if (!msgs.length) return "";
      return "<div class='card'><h2>Messages</h2>" + msgs.map((m) => bubbleHtml(m, false)).join("") + "</div>";
    })() +
    outPathCard(c, rep) +
    "<div class='row'>" +
    "<button class='btn primary' data-act='dm' data-k='" + esc(c.key) + "'>Chat</button>" +
    "<button class='btn' data-act='fav' data-k='" + esc(c.key) + "' data-on='" + (c.fav ? "0" : "1") + "'>" + (c.fav ? "Unfavourite" : "Favourite") + "</button>" +
    "<button class='btn' data-act='watch' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "' data-on='" + ((S.myNodes || []).some((n) => n.key === c.key) ? "0" : "1") + "'>" + ((S.myNodes || []).some((n) => n.key === c.key) ? "Unwatch" : "Watch") + "</button>" +
    "<button class='btn' data-act='rename' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "'>Rename</button>" +
    "<button class='btn' data-act='share' data-k='" + esc(c.key) + "'>Share nearby</button>" +
    "<button class='btn' data-act='drop' data-k='" + esc(c.key) + "'>Remove</button></div>" + tools +
    (pathDialog ? pathDialogHtml(c) : "") + "</div>";
}
function contactForConv(conv) {
  if (!conv || conv.channel) return null;
  const pref = String(conv.id || "").replace(/^d:/i, "").toLowerCase();
  if (pref.length < 4) return null;
  return ((S.radio && S.radio.contacts) || []).find((c) => String(c.key || "").toLowerCase().indexOf(pref) === 0) || null;
}
function contactByName(name) {
  const n = String(name || "").trim().toLowerCase();
  if (!n) return null;
  return ((S.radio && S.radio.contacts) || []).find((c) => String(c.name || "").trim().toLowerCase() === n) || null;
}
// out_path_len is already decoded: -1 flood (0xFF), 0 direct, N hops (low 6 bits only).
// An empty hop list is not a hop count. Missing pathLen stays flood, never direct.
function routeLabel(c) {
  if (!c || c.pathLen == null || Number(c.pathLen) < 0) return "flood";
  const n = Number(c.pathLen);
  if (!n) return "direct";
  let s = n + (n === 1 ? " hop" : " hops");
  const first = (c.route || [])[0];
  if (first) {
    const w = resolveOrdered([first], false);
    if (w[0] && w[0].name) s += " · " + w[0].name;
  }
  return s;
}
function hopList(hops) {
  const walked = resolveOrdered(hops || [], false);
  if (!walked.length) return "<p class='small'>No hops</p>";
  return "<div class='hop-list' id='outlist'>" + walked.map(hopDetailHtml).join("") + "</div>";
}
function drawHopPath(hops) {
  if (!map) show("map");
  const radio = (S.radio && S.radio.hasLoc) ? [Number(S.radio.lat), Number(S.radio.lon)] : (S.center || null);
  if (!radio || !map) return;
  if (window.msgPathLayer) { map.removeLayer(window.msgPathLayer); window.msgPathLayer = null; }
  const group = L.layerGroup();
  let at = radio.slice();
  const walked = resolveHopWalk(hops || []);
  walked.forEach((h) => {
    if (!h.at) return;
    L.polyline([at, h.at], { color: "#e0a04a", weight: 3, dashArray: h.dash ? "7 5" : null, pane: "paths", interactive: false }).addTo(group);
    at = h.at.slice();
  });
  group.addTo(map);
  window.msgPathLayer = group;
  show("map");
}
function outPathCard(c, rep) {
  const pd = (S.radio && S.radio.path) || {};
  const mine = String(pd.key || "").toLowerCase().slice(0, 12) === String(c.key || "").toLowerCase().slice(0, 12);
  const waiting = !!(mine && pd.waiting);
  let body = "";
  if (waiting) body = "<p id='pathstate'><span class='spin'></span> Discovering route…</p>";
  else if (mine && pd.done && (pd.failed || !(pd.out || []).length)) body = "<p id='pathstate'>No route found, still using flood</p>";
  else if (mine && pd.done && (pd.out || []).length) {
    body = "<p id='pathstate'>" + pd.out.length + " hop" + (pd.out.length === 1 ? "" : "s") +
      (pd.foundAt ? " · found " + piAgo(pd.foundAt) : "") + "</p>" +
      "<div class='small'>Out</div>" + hopList(pd.out) +
      ((pd.back || []).length ? "<div class='small'>Return</div>" + hopList(pd.back) : "") +
      "<button type='button' class='btn' id='pathmap'>Show on map</button>";
  } else if (c.pathLen == null || Number(c.pathLen) < 0) body = "<p id='pathstate' class='route-lab'>flood</p>";
  else if (Number(c.pathLen) === 0) body = "<p id='pathstate' class='route-lab'>direct</p>";
  else body = "<p id='pathstate' class='route-lab'>" + esc(routeLabel(c)) + "</p>" + hopList(c.route || []);
  const label = waiting ? "Discovering…" : (mine && pd.done && pd.failed ? "Try again" : "Discover path");
  return "<div class='card' id='outpath'><h2>Out path</h2><p class='small'>" + (c.routeHash ? c.routeHash + "-byte hashes" : "Path hash size follows the radio") + "</p>" +
    body +
    "<div class='row'><button class='btn' id='resetpath'>Reset path</button><button class='btn' id='setpath'>Set path</button>" +
    "<button class='btn' id='discoverpath'" + (waiting ? " disabled" : "") + ">" + label + "</button>" +
    (rep ? "<button class='btn' id='trace2'>Trace</button>" : "") + "</div></div>";
}
function pathDialogHtml(c) {
  const reps = ((S.radio && S.radio.contacts) || []).filter((x) => (x.type === 2 || x.type === 3) && x.key !== c.key);
  return "<div class='msg-sheet' id='pathdialog'><div class='msg-sheet-card'><div class='msg-act-bar'><b>Set path</b><button type='button' id='pathx'>×</button></div>" +
    "<p class='small'>Hop prefixes must be " + hopBytes() + " bytes, in order from this radio.</p>" +
    "<input id='pathhex' placeholder='Hex prefixes, comma-separated'>" +
    "<div id='pathreps'>" + reps.slice(0, 20).map((x) => "<button type='button' class='btn' data-hop='" + esc(hopPrefix(x.key)) + "'>" + esc(x.name || x.key.slice(0, 8)) + "</button>").join(" ") + "</div>" +
    "<div class='row'><button type='button' class='btn primary' id='pathsave'>Save path</button></div></div></div>";
}
function paintSender() {
  let box = document.getElementById("sendersheet");
  if (!senderSheet) { if (box) box.remove(); return; }
  if (!box) { box = document.createElement("div"); box.id = "sendersheet"; box.className = "msg-sheet"; document.body.appendChild(box); }
  const m = senderSheet.msg || {};
  const hops = (m.paths && m.paths[0] && m.paths[0].hops) || [];
  const walked = resolveHopWalk(hops);
  const ct = contactByName(senderSheet.who);
  box.innerHTML = "<div class='msg-sheet-card'><div class='msg-act-bar'><b>Sender</b><button type='button' id='senderx'>×</button></div>" +
    "<h2>" + esc(senderSheet.who || "Unknown") + "</h2><p class='small route-lab' id='senderroute'>" + esc(routeLabel(ct)) + "</p>" +
    (ct ? "" : "<p class='small'>Not in contacts" + (hops[0] ? " · " + esc(hops[0]) : "") + " · " + esc(piAgo(m.ts)) + "</p>") +
    "<p class='small'>" + (m.mine ? statusIcon(mineKind(m, false)) + esc(dmMeta(m)) + " · " : "") + (m.snr != null ? sigBars(m.snr, m.rssi, m.noise, m.noise != null) + Number(m.snr).toFixed(1) + " dB · " : "") + (Number(m.hops) > 0 ? m.hops + " hops" : "") + "</p>" +
    "<ol class='trace-ol'>" + walked.map((h) => "<li>" + esc(h.label) + " <span class='small'>" + esc(h.pref) + "</span></li>").join("") + "</ol>" +
    "<div class='row'><button type='button' class='btn' id='senderdraw'>Show on map</button><button type='button' class='btn' id='senderadd'>Add contact</button></div></div>";
  box.querySelector("#senderx").onclick = () => { senderSheet = null; paintSender(); };
  box.querySelector("#senderdraw").onclick = () => {
    const who = senderSheet.who;
    senderSheet = null; paintSender();
    enterPathView({ kind: "Message path", who: who || "Sender", hops: hops, inbound: true, backScreen: screen });
  };
  box.querySelector("#senderadd").onclick = () => { senderSheet = null; paintSender(); addOpen = true; show("contacts"); };
}
function meshContacts(r) {
  if (detailKey) {
    const c = (r.contacts || []).find((x) => x.key === detailKey);
    if (c) { pickedRepeater = c.key; return contactDetailHtml(r, c); }
    detailKey = "";
  }
  const now = (S && S.now) ? Number(S.now) : Date.now();
  const day = 86400000;
  const heardOk = (c) => {
    const heard = Number(c.heard) || 0;
    const age = heard ? now - heard : Infinity;
    if (meshCHeard === "1d") return age <= day;
    if (meshCHeard === "7d") return age <= 7 * day;
    if (meshCHeard === "30d") return age <= 30 * day;
    if (meshCHeard === "older") return !heard || age > 30 * day;
    return true;
  };
  const q = meshCQuery.trim().toLowerCase();
  const queryOk = (c) => !q || String(c.name || "").toLowerCase().indexOf(q) >= 0 || String(c.key || "").toLowerCase().indexOf(q) >= 0;
  const watched = (key) => (S.myNodes || []).some((n) => n.key === key);
  const tabOk = (c) => {
    if (contactTab === "fav") return !!c.fav;
    if (contactTab === "rep") return c.type === 2 || c.type === 3;
    if (contactTab === "watch") return watched(c.key);
    return true;
  };
  const rows = timeSort(r.contacts || [], (c) => Number(c.heard) || 0, "mesh-contacts").filter((c) => heardOk(c) && queryOk(c) && tabOk(c)).map((c) => {
    const open = rowMenuKey === c.key;
    const rep = c.type === 2 || c.type === 3;
    return "<div class='contact' data-key='" + esc(c.key) + "'><div class='row'>" +
      (manageOpen ? "<label class='row'><input type='checkbox' class='csel' data-k='" + esc(c.key) + "'></label>" : "") +
      "<button class='btn primary' data-act='dm' data-k='" + esc(c.key) + "'>Chat</button><b>" + esc(c.name) +
      "</b> <span class='small'>" + ["", "companion", "repeater", "room", "sensor"][c.type] + (c.fav ? " · favourite" : "") +
      (watched(c.key) ? " · watched" : "") + " · <span class='route-lab'>" + esc(routeLabel(c)) + "</span>" +
      (function () { const s = latestSig(c.key); return s && s.snr != null ? " · " + sigBars(s.snr, s.rssi, s.noise, true) + Number(s.snr).toFixed(1) + " dB" : ""; })() +
      " · " + heardLabel(c) + "</span>" +
      "<button type='button' class='btn' data-act='more' data-k='" + esc(c.key) + "'>More</button></div>" +
      "<div class='row row-menu'" + (open ? "" : " hidden") + ">" +
      "<button class='btn' data-act='rename' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "'>Rename</button>" +
      "<button class='btn' data-act='fav' data-k='" + esc(c.key) + "' data-on='" + (c.fav ? "0" : "1") + "'>" + (c.fav ? "Unfavourite" : "Favourite") + "</button>" +
      "<button class='btn' data-act='watch' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "' data-on='" + (watched(c.key) ? "0" : "1") + "'>" + (watched(c.key) ? "Unwatch" : "Watch") + "</button>" +
      "<button class='btn' data-act='qr' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "'>QR</button>" +
      "<button class='btn' data-act='share' data-k='" + esc(c.key) + "'>Share nearby</button>" +
      "<button class='btn' data-act='reset' data-k='" + esc(c.key) + "'>Reset path</button>" +
      (rep ? "<button class='btn' data-act='tools' data-k='" + esc(c.key) + "'>Repeater tools</button>" : "") +
      "<button class='btn' data-act='drop' data-k='" + esc(c.key) + "'>Remove</button></div></div>";
  }).join("");
  const found = (r.discovered || []).map((d) => "<div class='contact'><b>" + esc(d.name || d.key.slice(0, 8)) + "</b> <span class='small'>" +
    (["", "companion", "repeater", "room", "sensor"][d.type] || "node") + "</span>" +
    "<div class='row' style='margin-top:6px'><button class='btn' data-act='add' data-k='" + esc(d.key) + "'>Add to contacts</button></div></div>").join("");
  const types = [["all", "All types"], ["1", "Companions"], ["2", "Repeaters"], ["3", "Rooms"], ["4", "Sensors"]];
  const heard = [["all", "Any time"], ["1d", "Heard in 1 day"], ["7d", "Heard in 7 days"], ["30d", "Heard in 30 days"], ["older", "Not heard in 30 days"]];
  const tabs = [["all", "All"], ["fav", "Favourites"], ["rep", "Repeaters"], ["watch", "Watched"]].map(([v, lab]) =>
    "<button type='button' data-ctab='" + v + "'" + (contactTab === v ? " class='on'" : "") + ">" + lab + "</button>").join("");
  const quietOn = !!(S.settings && S.settings.alertMyNodes);
  const watchAlert = contactTab === "watch"
    ? "<div class='contact-bar'><label class='row'><input type='checkbox' id='mcquiet'" + (quietOn ? " checked" : "") + "> Alert when watched contacts go quiet</label>" +
      "<label class='row'>Quiet after <input id='mcquietmin' type='number' value='" + esc((S.settings && S.settings.quietMin) || 60) + "' style='width:5em'> minutes</label></div>"
    : "";
  return "<div class='contact-bar'>" +
    "<div class='tabs' id='ctabs'>" + tabs + "</div>" +
    "<input id='mcsearch' type='search' placeholder='Search name or key' value='" + esc(meshCQuery) + "'>" +
    sortButton("mesh-contacts") +
    "<label class='row'>Last heard<select id='mcheard'>" + heard.map(([v, lab]) => "<option value='" + v + "'" + (meshCHeard === v ? " selected" : "") + ">" + lab + "</option>").join("") + "</select></label>" +
    "<span class='grow'></span>" +
    "<div class='pop-anchor'><button type='button' class='btn' id='mcmanage'>Manage</button>" +
    "<div class='manage-pop' id='mcmanagebox'" + (manageOpen ? "" : " hidden") + "><button type='button' class='btn' id='mcbulk'>Delete selected</button>" +
    "<label class='row'>Not heard in <input id='mcdays' type='number' min='1' value='30' style='width:4em'> days <button type='button' class='btn' id='mcstale'>Delete non-favourites</button></label>" +
    "<button type='button' class='btn' id='mcwipe'>Remove all non-favourite contacts</button></div></div>" +
    "<div class='pop-anchor'><button type='button' class='btn' id='addtoggle'>Add contact</button>" + addContactForm() + "</div></div>" +
    watchAlert +
    "<div class='list' id='meshcontacts'>" + (rows || "<div class='pad muted'>No contacts match.</div>") + "</div>" +
    "<div class='pad'><h2>Recently heard, not in contacts</h2><p class='small'>Adverts this radio heard that are not in its contact table.</p></div>" +
    "<div class='list' id='mcfound'>" + (found || "<div class='pad muted'>None right now.</div>") + "</div>";
}
function meshRepeaters(r) {
  const reps = timeSort((r.contacts || []).filter((c) => c.type === 2 || c.type === 3), (c) => c.last, "mesh-repeaters");
  if (!pickedRepeater && reps[0]) pickedRepeater = reps[0].key;
  const rep = reps.find((c) => c.key === pickedRepeater);
  const prefix = (pickedRepeater || "").slice(0, 12);
  const remote = (r.remote && r.remote[prefix]) || {};
  const opts = reps.map((c) => "<option value='" + esc(c.key) + "'" + (c.key === pickedRepeater ? " selected" : "") + ">" + esc(c.name) + "</option>").join("");
  const neigh = timeSort(remote.neigh || [], (n) => -(Number(n.ago) || 0), "neighbours").map((n) => "<div class='feed-item'>" + sigBars(n.snr, null, null, false) + esc(n.name || n.prefix) + " <span class='small'>" +
    Number(n.snr).toFixed(1) + " dB · " + n.ago + "s ago</span></div>").join("");
  const cliLines = (remote.cli || []).map((l, i) => ({ l, i }));
  const cli = timeSort(cliLines, (x) => x.i, "repeater-log").map((x) => esc(x.l)).join("\n");
  return "<div class='pad grid'><div class='row'><select id='rep'>" + opts + "</select>" +
    "<button class='btn' id='trace'>Trace</button><button class='btn' id='path'>Find route</button><button class='btn' id='who'>Who can hear me?</button>" + sortButton("mesh-repeaters") + "</div>" +
    "<div class='card'><div class='row'><input id='rpw' type='password' placeholder='Repeater password'><button class='btn' id='login'>Log in</button>" +
    "<button class='btn' id='rstat'>Status</button><button class='btn' id='rneigh'>Neighbours</button></div>" +
    "<p class='small'>" + (remote.loggedIn ? (remote.admin ? "Logged in as admin" : "Logged in as guest") : "Not logged in") +
    (remote.hasStats ? " · " + (remote.battMv / 1000).toFixed(2) + " V · up " + Math.round((remote.uptime || 0) / 3600) + " h · noise " + (remote.noise <= -50 && remote.noise >= -140 ? remote.noise + " dBm" : "unavailable") : "") +
    (remote.lastSnr != null ? " · " + sigBars(remote.lastSnr, remote.lastRssi, null, false) + Number(remote.lastSnr).toFixed(1) + " dB" : "") + "</p>" +
    (remote.note ? "" : "") + "</div>" +
    "<div class='card'><h2>Neighbours</h2><div class='row'>" + sortButton("neighbours") + "</div>" + (neigh || "<div class='muted'>Ask for neighbours after a login.</div>") + "</div>" +
    "<form class='card' id='cli'><div class='row'><input name='cmd' placeholder='ver, clock, …'><button>Send</button>" + sortButton("repeater-log") + "</div><pre class='mono'>" + cli + "</pre></form>" +
    "<div class='card'><h2>Trace</h2><p>" + esc((r.trace && r.trace.note) || (r.trace && r.trace.waiting ? "Tracing…" : "No trace yet.")) + "</p>" +
    "<p class='small'>" + esc(((r.trace && r.trace.route) || []).join(" → ")) + "</p>" +
    "<p class='small'>Path discovery: " + esc((r.path && r.path.note) || "") + " " + esc(((r.path && r.path.out) || []).join(" ")) + "</p></div></div>";
}
const RADIO_PRESETS = [
  ["USA / Canada", 910.525, 62.5, 7, 5],
  ["EU / UK (Narrow)", 869.618, 62.5, 8, 5],
  ["Australia (Narrow)", 916.575, 62.5, 7, 5],
  ["New Zealand (Narrow)", 917.375, 62.5, 7, 5],
  ["Australia", 915.8, 250, 10, 5],
  ["EU / UK (Long Range)", 869.525, 250, 11, 5]
];
function meshNameParam(name) {
  return encodeURIComponent(name || "").replace(/%20/g, "+");
}
function meshContactLink(name, key) {
  return "meshcore://contact/add?name=" + meshNameParam(name) + "&public_key=" + key + "&type=1";
}
function shareSig(r) {
  const key = (r && r.selfKey) || "";
  if (!key) return "";
  return key + "|" + encodeURIComponent((r && r.selfName) || "");
}
function copyText(text) {
  const exec = () => {
    const ta = document.createElement("textarea");
    ta.value = text;
    ta.setAttribute("readonly", "");
    ta.style.position = "fixed";
    ta.style.top = "0";
    ta.style.left = "0";
    ta.style.opacity = "0";
    document.body.appendChild(ta);
    ta.focus();
    ta.select();
    let ok = false;
    try { ok = document.execCommand("copy"); } catch (e) { ok = false; }
    ta.remove();
    return ok;
  };
  if (navigator.clipboard && navigator.clipboard.writeText) {
    return navigator.clipboard.writeText(text).then(() => true, () => exec());
  }
  return Promise.resolve(exec());
}
function myShareHtml(r) {
  const key = (r && r.selfKey) || "";
  const name = (r && r.selfName) || "";
  if (!key) {
    return "<div class='my-share' id='myshare' data-sig=''><h3>Share my contact</h3><p class='muted'>Waiting for radio</p></div>";
  }
  const link = meshContactLink(name, key);
  let qr = "";
  try {
    if (typeof qrcode === "function") {
      const q = qrcode(0, "M");
      q.addData(link);
      q.make();
      qr = "<img alt='QR code of the share link' src='" + q.createDataURL(6, 2) + "'>";
    }
  } catch (e) {
    qr = "<p class='small'>QR code could not be drawn.</p>";
  }
  return "<div class='my-share' id='myshare' data-sig='" + esc(shareSig(r)) + "'><h3>Share my contact</h3>" +
    "<div class='share-k'>Public key</div>" +
    "<div class='share-line'><div class='share-text' id='mysharekey'>" + esc(key) + "</div>" +
    "<button type='button' class='btn' data-copy='key'>Copy</button></div>" +
    "<div class='share-k'>Share link</div>" +
    "<div class='share-line'><div class='share-text' id='mysharelink'>" + esc(link) + "</div>" +
    "<button type='button' class='btn' data-copy='link'>Copy</button></div>" +
    qr + "</div>";
}
function takeShareNode(r) {
  const node = document.getElementById("myshare");
  if (!node || (node.dataset.sig || "") !== shareSig(r)) return null;
  const sel = window.getSelection && window.getSelection();
  let mark = null;
  if (sel && sel.rangeCount && node.contains(sel.anchorNode)) {
    const box = sel.getRangeAt(0);
    // Offsets stay on these text nodes. A cloned Range is rewritten when the node leaves the document.
    mark = { startNode: box.startContainer, start: box.startOffset, endNode: box.endContainer, end: box.endOffset };
  }
  node.remove();
  return { node: node, mark: mark };
}
function putShareNode(saved) {
  if (!saved) return;
  const slot = document.getElementById("myshare");
  if (!slot) { saved.node.remove(); return; }
  slot.replaceWith(saved.node);
  if (!saved.mark) return;
  const sel = window.getSelection();
  if (!sel) return;
  const range = document.createRange();
  try {
    range.setStart(saved.mark.startNode, saved.mark.start);
    range.setEnd(saved.mark.endNode, saved.mark.end);
    sel.removeAllRanges();
    sel.addRange(range);
  } catch (e) {}
}
function presetIndex(r) {
  return RADIO_PRESETS.findIndex((p) => Math.abs(p[1] - (r.freq || 0)) < 0.002 && Math.abs(p[2] - (r.bw || 0)) < 0.1 && p[3] === r.sf);
}
function radioDesk(r) {
  r = r || {};
  const pct = r.battMv > 3000 ? Math.round(Math.max(0, Math.min(100, (r.battMv - 3300) / 9))) : null;
  const kinds = ["public", "hashtag", "private"];
  const cur = presetIndex(r);
  const presets = RADIO_PRESETS.map((p, i) => "<button type='button' class='btn" + (i === cur ? " primary" : "") + "' data-preset='" + i + "'>" +
    esc(p[0]) + (i === cur ? " · current" : "") + "</button>").join("");
  const chans = timeSort(r.channels || [], (c) => {
    const cv = (r.convs || []).find((x) => x.id === "c:" + c.idx);
    return cv ? cv.last : 0;
  }, "radio-channels").map((c) => "<div class='feed-item'><b>" + esc(c.name) + "</b> <span class='small'>slot " + c.idx + " · " +
    esc(kinds[c.kind] || "channel") + "</span>" +
    (c.share ? "<div class='row secret-row' data-secret='" + esc(c.share) + "'><span class='small'>Channel link hidden</span><button type='button' class='btn act' data-act='reveal'>Reveal</button><button type='button' class='btn act' data-act='copysec'>Copy</button><span class='small mono secret' hidden></span></div>" : "") +
    "<form class='row rdrename' data-idx='" + c.idx + "'><input name='name' value='" + esc(c.name) + "'>" +
    "<input name='secret' placeholder='new secret hex, optional'><button>Save</button></form>" +
    "<button class='btn' data-act='chremove' data-idx='" + c.idx + "' data-name='" + esc(c.name) + "'>Remove</button></div>").join("") ||
    "<div class='muted'>No channels on the radio yet.</div>";
  const people = timeSort(r.contacts || [], (c) => c.last, "radio-contacts").map((c) => "<div class='contact'><b>" + esc(c.name) + "</b> <span class='small'>" +
    ["", "companion", "repeater", "room", "sensor"][c.type] + " · <span class='route-lab'>" + esc(routeLabel(c)) + "</span></span>" +
    "<div class='row' style='margin-top:6px'>" +
    "<button class='btn' data-act='dm' data-k='" + esc(c.key) + "'>Chat</button>" +
    "<button class='btn' data-act='rename' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "'>Rename</button>" +
    "<button class='btn' data-act='qr' data-k='" + esc(c.key) + "' data-name='" + esc(c.name || "") + "'>QR</button>" +
    "<button class='btn' data-act='share' data-k='" + esc(c.key) + "'>Share nearby</button>" +
    "<button class='btn' data-act='reset' data-k='" + esc(c.key) + "'>Reset path</button>" +
    "<button class='btn' data-act='drop' data-k='" + esc(c.key) + "'>Remove</button></div></div>").join("") ||
    "<div class='muted'>No contacts yet.</div>";
  const st = r.stats || {};
  return "<div class='grid' id='radiodesk'>" +
    "<div class='card'><h2>This radio</h2><b>" + esc(r.selfName || "No name yet") + "</b>" +
    "<div class='small' title='" + esc(radioLinkView(r).title) + "'>" + esc(radioLinkView(r).text) + "</div>" +
    "<div class='small'>" + esc(r.model || "") + " " + esc(r.fw || "") + (r.fwCode ? " · firmware code " + r.fwCode : "") + "</div>" +
    "<div class='small'>" + (r.battMv > 0 ? (r.battMv / 1000).toFixed(2) + " V" + (pct != null ? " · ~" + pct + "%" : "") : "Battery not reported yet") + "</div>" +
    "<div class='small mono'>" + esc(r.selfKey || "") + "</div>" +
    "<div class='small'>Noise " + esc(noiseFloorText()) + " · RSSI " + (st.lastRssi != null ? st.lastRssi : "—") +
    " · SNR " + (st.lastSnr != null ? sigBars(st.lastSnr, st.lastRssi, st.noise, !!st.noiseKnown) + st.lastSnr : "—") + " · up " + (st.uptime ? Math.round(st.uptime / 3600) + " h" : "—") +
    "<br>Heard " + (st.recv != null ? st.recv : "—") + " · sent " + (st.sent != null ? st.sent : "—") + "</div>" +
    "<div class='row'><button class='btn' id='rdstats'>Refresh stats</button><button class='btn' id='rdclock'>Set clock from the Pi</button>" +
    "<button class='btn' id='rdreboot'>Reboot radio</button></div>" +
    myShareHtml(r) + "</div>" +
    pathHashCard(r) +
    "<div class='card'><h2>Name and hello</h2><p class='small'>The name is what other radios see. Say hello after you change it or the location.</p>" +
    "<form id='rdname' class='row'><input name='name' maxlength='31' value='" + esc(r.selfName || "") + "'><button>Save name</button></form>" +
    "<div class='row'><button class='btn' id='rdnear'>Hello nearby (zero hop)</button><button class='btn primary' id='rdflood'>Hello everywhere (flood)</button></div></div>" +
    "<div class='card'><h2>Location</h2><p class='small'>" + (r.locPolicy ? "Location is included when you say hello." : "Location is not included in hellos.") + "</p>" +
    "<form id='rdloc' class='grid'><div class='row'><input name='lat' type='number' step='0.000001' value='" + (r.hasLoc ? r.lat : "") + "' placeholder='Latitude'>" +
    "<input name='lon' type='number' step='0.000001' value='" + (r.hasLoc ? r.lon : "") + "' placeholder='Longitude'></div>" +
    "<label class='row'><input type='checkbox' name='share'" + (r.locPolicy ? " checked" : "") + "> Include location in adverts</label>" +
    "<div class='row'><button type='button' class='btn' id='rdarea'>Use area location</button><button type='submit'>Save location</button></div></form>" +
    "<p class='small'>" + (r.manualAdd ? "New radios are not added automatically." : "New radios you hear are added to contacts automatically.") + "</p>" +
    "<button class='btn' id='rdauto'>" + (r.manualAdd ? "Add them automatically" : "Stop auto-adding") + "</button></div>" +
    "<div class='card'><h2>Region</h2><p class='small'>Now " + (r.freq ? Number(r.freq).toFixed(3) + " MHz, BW " + r.bw + " kHz, SF" + r.sf + ", CR" + r.cr : "not reported yet") +
    ". Everyone nearby has to use the same settings, or you will not hear each other. If a local group gave you different numbers, use theirs.</p>" +
    "<div class='row' id='rdpresets'>" + presets + "</div>" +
    "<form id='rdcustom' class='row'><input name='freq' type='number' step='0.001' value='" + (r.freq || "") + "' placeholder='MHz'>" +
    "<input name='bw' type='number' step='0.1' value='" + (r.bw || "") + "' placeholder='BW kHz'>" +
    "<input name='sf' type='number' value='" + (r.sf || "") + "' placeholder='SF'>" +
    "<input name='cr' type='number' value='" + (r.cr || "") + "' placeholder='CR'><button>Save custom</button></form>" +
    "<p class='small'>Transmit power is " + (r.txPower || 0) + " dBm (max " + (r.maxTx || 22) + "). Higher reaches further and uses more battery.</p>" +
    "<div class='row'><button class='btn' data-dbm='10'>Low 10 dBm</button><button class='btn' data-dbm='17'>Normal 17 dBm</button>" +
    "<button class='btn' data-dbm='" + (r.maxTx || 22) + "'>Max " + (r.maxTx || 22) + " dBm</button></div></div>" +
    "<div class='card'><h2>Channels</h2><div class='row'>" + sortButton("radio-channels") + "</div><p class='small'>Public, a #hashtag, or a private channel with a secret. A meshcore:// link from someone else pastes in here.</p>" +
    "<form id='rdjoin' class='row'><input name='link' placeholder='#hashtag or meshcore://channel/add?…'><button>Add</button></form>" +
    "<div class='row'><form id='rdpriv' class='row'><input name='name' placeholder='New private channel'><button>Create</button></form>" +
    "<button class='btn' id='rdpub'>Add Public</button></div>" + chans + "</div>" +
    "<div class='card'><h2>Contacts on the radio</h2><div class='row'>" + sortButton("radio-contacts") + "</div><div class='list' id='rdcontacts'>" + people + "</div></div>" +
    "<div class='card'><h2>Bluetooth PIN on the radio</h2><p class='small'>This changes the PIN stored on the Heltec. The next Bluetooth connection has to use it. USB does not use this PIN. Also put the new PIN in Settings so the Pi can answer it.</p>" +
    "<form id='rdpin' class='row'><input name='pin' inputmode='numeric' maxlength='6' placeholder='6 digits'><button>Change radio PIN</button></form></div>" +
    "</div>";
}
function pathHashCard(r) {
  const src = (S && S.settings && S.settings.source) || "";
  const linked = radioLinked(r);
  const corescopeOnly = src === "corescope";
  const supported = linked && !corescopeOnly && !!r.pathHashKnown && Number(r.fwCode) >= 10;
  const bytes = supported ? (Number(r.pathHashBytes) || 1) : 1;
  let note;
  if (corescopeOnly) note = "CoreScope only: no companion radio is in use, so path hash size stays unset here.";
  else if (!linked) note = "Connect the companion radio to read path hash size.";
  else if (!supported) note = "This radio's firmware is older than 1.14, or it did not report path hash size. The control stays off, and 1-byte hashes stay in use.";
  else note = "This is the size just read from the radio. 1-byte is the default, and the size to keep unless every repeater you use is on firmware 1.14 or newer. Older repeaters drop 2-byte and 3-byte messages.";
  const opts = [1, 2, 3].map((n) => "<option value='" + n + "'" + (bytes === n ? " selected" : "") + ">" + n + " byte" + (n === 1 ? " (recommended)" : "s") + "</option>").join("");
  return "<div class='card' id='pathhash'><h2>Path hash size</h2><p class='small'>" + note + "</p>" +
    "<label>Bytes per hop<select id='rdhash'" + (supported ? "" : " disabled") + ">" + opts + "</select></label></div>";
}
function wireRadioDesk() {
  const again = () => { if (screen === "settings") renderSettings(); else renderMesh(); };
  wireSort("radio-channels", again);
  wireSort("radio-contacts", again);
  const root = document.getElementById("radiodesk");
  if (!root) return;
  const click = (id, fn) => { const el = document.getElementById(id); if (el) el.onclick = fn; };
  const name = document.getElementById("rdname");
  if (name) name.onsubmit = (ev) => {
    ev.preventDefault();
    const n = new FormData(name).get("name");
    if (!n) return;
    send({ op: "setname", name: n });
    toast("Saving name", "Say hello so other radios see it.");
  };
  click("rdnear", () => { send({ op: "advert", flood: false }); toast("Hello sent nearby", ""); });
  click("rdflood", () => { send({ op: "advert", flood: true }); toast("Hello sent across the mesh", ""); });
  click("rdstats", () => { send({ op: "stats" }); toast("Asked the radio for stats", ""); });
  click("rdclock", () => { send({ op: "clock" }); toast("Setting the radio clock", ""); });
  click("rdreboot", () => { if (confirm("Reboot the companion radio? It will drop off for a few seconds.")) send({ op: "reboot" }); });
  root.querySelectorAll("#myshare [data-copy]").forEach((b) => {
    b.onclick = () => {
      const id = b.dataset.copy === "key" ? "mysharekey" : "mysharelink";
      const el = document.getElementById(id);
      const text = el ? el.textContent : "";
      copyText(text).then((ok) => {
        const was = b.textContent;
        b.textContent = ok ? "Copied" : "Copy failed";
        setTimeout(() => { if (b.isConnected) b.textContent = was; }, 1200);
      });
    };
  });
  const hash = document.getElementById("rdhash");
  if (hash && !hash.disabled) hash.onchange = () => {
    const bytes = Number(hash.value);
    if (S && S.radio) {
      S.radio.pathHashBytes = bytes;
      S.radio.pathHashMode = bytes - 1;
      S.radio.pathHashKnown = true;
    }
    hash.blur();
    send({ op: "pathhash", bytes: bytes });
    toast("Saving path hash size", "The radio is read back to confirm.");
  };
  click("rdarea", () => {
    const c = (S && S.center) || [0, 0];
    const lat = root.querySelector("input[name=lat]");
    const lon = root.querySelector("input[name=lon]");
    if (lat) lat.value = (Math.round(c[0] * 100) / 100).toFixed(2);
    if (lon) lon.value = (Math.round(c[1] * 100) / 100).toFixed(2);
    const share = root.querySelector("input[name=share]");
    if (share) share.checked = true;
  });
  const loc = document.getElementById("rdloc");
  if (loc) loc.onsubmit = (ev) => {
    ev.preventDefault();
    const fd = new FormData(loc);
    send({ op: "location", share: fd.get("share") === "on", lat: Number(fd.get("lat")), lon: Number(fd.get("lon")) });
    toast("Saving location", "");
  };
  click("rdauto", () => {
    const manual = S && S.radio && S.radio.manualAdd;
    send({ op: "autoadd", on: !!manual });
    toast(manual ? "New radios will be added" : "Auto-add turned off", "");
  });
  root.querySelectorAll("#rdpresets button").forEach((b) => b.onclick = () => {
    const p = RADIO_PRESETS[Number(b.dataset.preset)];
    if (!p) return;
    if (!confirm("Switch the radio to " + p[0] + " (" + p[1] + " MHz, BW " + p[2] + ", SF" + p[3] + ", CR" + p[4] + ")?\n\nEveryone near you has to use the same settings, or you will not hear each other.")) return;
    send({ op: "setradio", freq: p[1], bw: p[2], sf: p[3], cr: p[4] });
    toast("Saving " + p[0], "");
  });
  const custom = document.getElementById("rdcustom");
  if (custom) custom.onsubmit = (ev) => {
    ev.preventDefault();
    const fd = new FormData(custom);
    const freq = Number(fd.get("freq")), bw = Number(fd.get("bw")), sf = Number(fd.get("sf")), cr = Number(fd.get("cr"));
    if (!confirm("Save custom radio settings (" + freq + " MHz, BW " + bw + ", SF" + sf + ", CR" + cr + ")?\n\nA mismatch with the rest of your area means you will stop hearing them.")) return;
    send({ op: "setradio", freq, bw, sf, cr });
  };
  root.querySelectorAll("[data-dbm]").forEach((b) => b.onclick = () => send({ op: "txpower", dbm: Number(b.dataset.dbm) }));
  const join = document.getElementById("rdjoin");
  if (join) join.onsubmit = (ev) => {
    ev.preventDefault();
    const raw = String(new FormData(join).get("link") || "").trim();
    if (!raw) return;
    if (raw.startsWith("meshcore://")) {
      let name = "", secret = "";
      try {
        const u = new URL(raw);
        name = u.searchParams.get("name") || "";
        secret = u.searchParams.get("secret") || "";
      } catch (e) { toast("That link could not be read", ""); return; }
      if (secret) send({ op: "channel", action: "private", name, secret });
      else send({ op: "channel", action: "hashtag", name });
    } else send({ op: "channel", action: "hashtag", name: raw });
    join.reset();
  };
  const priv = document.getElementById("rdpriv");
  if (priv) priv.onsubmit = (ev) => {
    ev.preventDefault();
    send({ op: "channel", action: "private", name: new FormData(priv).get("name") });
    priv.reset();
  };
  click("rdpub", () => send({ op: "channel", action: "public" }));
  root.querySelectorAll(".rdrename").forEach((form) => form.onsubmit = (ev) => {
    ev.preventDefault();
    const fd = new FormData(form);
    const secret = String(fd.get("secret") || "").trim();
    if (secret) send({ op: "channel", action: "update", idx: Number(form.dataset.idx), name: fd.get("name"), secret });
    else send({ op: "channel", action: "rename", idx: Number(form.dataset.idx), name: fd.get("name") });
  });
  root.querySelectorAll("[data-act=chremove]").forEach((b) => b.onclick = () => {
    if (!confirm("Remove " + (b.dataset.name || "this channel") + " from the radio?")) return;
    send({ op: "channel", action: "remove", idx: Number(b.dataset.idx) });
  });
  root.querySelectorAll("#rdcontacts button").forEach((b) => b.onclick = () => {
    const k = b.dataset.k;
    if (b.dataset.act === "dm") {
      meshTab = "chats";
      openConv = "d:" + k.slice(0, 12);
      send({ op: "opendm", key: k });
      show("chats");
    } else if (b.dataset.act === "share") {
      send({ op: "share", key: k });
      toast("Sharing with radios in range", "");
    } else if (b.dataset.act === "reset") {
      if (!confirm("Forget the saved route to this contact? The next message searches the mesh.")) return;
      send({ op: "resetpath", key: k });
    } else if (b.dataset.act === "drop") {
      if (!confirm("Remove this contact from the radio?")) return;
      send({ op: "remove", key: k });
    }
  });
  const pin = document.getElementById("rdpin");
  if (pin) pin.onsubmit = (ev) => {
    ev.preventDefault();
    const p = String(new FormData(pin).get("pin") || "");
    if (!/^\d{6}$/.test(p)) { toast("The PIN must be 6 digits", ""); return; }
    if (!confirm("Change the Bluetooth PIN stored on the radio? USB keeps working. The next Bluetooth connection needs this PIN.")) return;
    send({ op: "pin", pin: Number(p) });
    pin.reset();
  };
}
function meshRadio(r) { return radioDesk(r); }
function wireMesh(r) {
  $("#view").querySelectorAll(".conv").forEach((el) => el.onclick = () => {
    openConv = el.dataset.id;
    chatFocus = true;
    send({ op: "markread", conv: openConv });
    renderMesh();
  });
  const chatBack = document.getElementById("chatback");
  if (chatBack) chatBack.onclick = () => { chatFocus = false; renderMesh(); };
  const qrbtn = document.getElementById("qrscan");
  if (qrbtn) qrbtn.onclick = scanContactQR;
  const addf = document.getElementById("addcontact");
  if (addf) addf.onsubmit = (ev) => {
    ev.preventDefault();
    const parsed = parseContactInput(new FormData(addf).get("k"));
    if (!parsed) { toast("Couldn't add contact", "Paste a 64-hex public key or a meshcore://contact/add link"); return; }
    send({ op: "contactAddKey", key: parsed.key, name: parsed.name, type: parsed.type });
    addf.reset();
  };
  const say = $("#say");
  if (say) say.onsubmit = (ev) => {
    ev.preventDefault();
    const text = new FormData(say).get("text");
    if (!text) return;
    if (!openConv) { toast("Couldn't send that", "No conversation is open"); return; }
    send({ op: "send", conv: openConv, text });
    say.reset();
  };
  const pub = document.getElementById("pubstream");
  if (pub) pub.onchange = () => { publicStream = pub.checked; renderMesh(); };
  const mute = document.getElementById("mutechan");
  if (mute) mute.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    const name = (conv && conv.title) || "";
    if (!name) return;
    const mutedNow = ((S.settings && S.settings.mutedChannels) || "").toLowerCase().includes(name.toLowerCase());
    const cur = ((S.settings && S.settings.mutedChannels) || "").split(",").map((s) => s.trim()).filter(Boolean);
    const next = mutedNow ? cur.filter((s) => s.toLowerCase() !== name.toLowerCase()) : cur.concat([name]);
    if (!S.settings) S.settings = {};
    S.settings.mutedChannels = next.join(", ");
    send({ op: "mute", channel: name, on: !mutedNow });
    renderMesh();
  };
  const blocked = document.getElementById("blockedbtn");
  if (blocked) blocked.onclick = () => show("settings");
  const menu = document.getElementById("chanmenu");
  if (menu) menu.onclick = (ev) => {
    ev.stopPropagation();
    chanMenuOpen = !chanMenuOpen;
    if (!chanMenuOpen) scopePickOpen = false;
    renderMesh();
  };
  const pages = document.getElementById("chanpages");
  if (pages) pages.onclick = () => { chanMenuOpen = false; scopePickOpen = false; chanPage = "settings"; renderMesh(); };
  const scopeBtn = document.getElementById("chanscope");
  if (scopeBtn) scopeBtn.onclick = () => {
    if (!regionSupported()) return;
    scopePickOpen = !scopePickOpen;
    renderMesh();
  };
  document.querySelectorAll("#chanpop [data-scope]").forEach((b) => b.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    const name = (conv && conv.title) || "";
    if (!name) return;
    const code = b.dataset.scope || "";
    const parts = String((S.settings && S.settings.regionChannels) || "").split("|").filter((p) => p && p.slice(0, p.indexOf("=")).toLowerCase() !== name.toLowerCase());
    if (code) parts.push(name + "=" + code);
    if (!S.settings) S.settings = {};
    S.settings.regionChannels = parts.join("|");
    send({ op: "region", action: "channel", name: name, code: code });
    chanMenuOpen = false;
    scopePickOpen = false;
    renderMesh();
  });
  wireComposer(document.getElementById("say"));
  const info = document.getElementById("chatinfo");
  if (info) info.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    if (conv && conv.key) { detailKey = conv.key; show("contacts"); }
    else openPerson((conv && conv.title) || "");
  };
  document.querySelectorAll(".who-open").forEach((b) => b.onclick = (ev) => {
    ev.stopPropagation();
    const who = b.dataset.who || b.textContent || "";
    if (!who || who === "Channel") return;
    const row = b.closest("[data-msg]");
    openPerson(who, row && row._msg);
  });
  const cback = document.getElementById("chanback");
  if (cback) cback.onclick = () => { chanPage = chanPage === "settings" ? "" : "settings"; renderMesh(); };
  document.querySelectorAll("[data-pg]").forEach((b) => b.onclick = () => { chanPage = b.dataset.pg; renderMesh(); });
  document.querySelectorAll("[data-note]").forEach((b) => b.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    setNotify((conv && conv.title) || "", b.dataset.note);
    renderMesh();
  });
  document.querySelectorAll("[data-keep]").forEach((b) => b.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    try { localStorage.setItem("meshtop-retain-" + String((conv && conv.title) || "").toLowerCase(), b.dataset.keep); } catch (e) {}
    renderMesh();
  });
  document.querySelectorAll("[data-unblock]").forEach((b) => b.onclick = () => {
    const name = b.dataset.unblock;
    const cur = ((S.settings && S.settings.blockedSenders) || "").split(",").map((s) => s.trim()).filter((s) => s && s.toLowerCase() !== name.toLowerCase());
    if (!S.settings) S.settings = {};
    S.settings.blockedSenders = cur.join(", ");
    send({ op: "block", name: name, on: false });
    renderMesh();
  });
  const rename = document.getElementById("chanrename");
  if (rename) rename.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    const ch = ((S.radio && S.radio.channels) || []).find((c) => String(c.name || "").toLowerCase() === String((conv && conv.title) || "").toLowerCase());
    const nm = (prompt("Channel name", (conv && conv.title) || "") || "").trim();
    if (nm && ch) send({ op: "channel", action: "rename", idx: ch.idx, name: nm });
  };
  const share = document.getElementById("chanshare");
  if (share) share.onclick = () => show("settings");
  const drop = document.getElementById("chandrop");
  if (drop) drop.onclick = () => {
    const conv = ((r && r.convs) || []).find((c) => c.id === openConv);
    if (!conv || !confirm("Delete this channel's message history on this Pi? The radio keeps its own copy.")) return;
    send({ op: "dropChan", conv: conv.id, name: conv.title || "" });
    chanPage = "";
  };
  document.querySelectorAll("#ctabs button").forEach((b) => b.onclick = () => { contactTab = b.dataset.ctab; renderMesh(); });
  const manage = document.getElementById("mcmanage");
  if (manage) manage.onclick = () => { manageOpen = !manageOpen; if (manageOpen) addOpen = false; renderMesh(); };
  const addBtn = document.getElementById("addtoggle");
  if (addBtn) addBtn.onclick = () => { addOpen = !addOpen; if (addOpen) manageOpen = false; renderMesh(); };
  const quiet = document.getElementById("mcquiet");
  if (quiet) quiet.onchange = () => {
    if (!S.settings) S.settings = {};
    S.settings.alertMyNodes = quiet.checked;
    send({ op: "settings", alertMyNodes: quiet.checked });
  };
  const qmin = document.getElementById("mcquietmin");
  if (qmin) qmin.onchange = () => send({ op: "settings", quietMin: Number(qmin.value) || 60 });
  document.querySelectorAll("#meshcontacts .contact").forEach((row) => row.onclick = (ev) => {
    if (ev.target.closest("button, input, a, label")) return;
    detailKey = row.dataset.key;
    renderMesh();
  });
  document.querySelectorAll("#meshcontacts button, .detail button[data-act]").forEach((b) => b.onclick = () => {
    const k = b.dataset.k;
    if (b.dataset.act === "dm") {
      openConv = "d:" + k.slice(0, 12);
      chatFocus = true;
      send({ op: "opendm", key: k });
      show("chats");
    } else if (b.dataset.act === "more") {
      rowMenuKey = rowMenuKey === k ? "" : k;
      renderMesh();
    } else if (b.dataset.act === "watch") {
      const on = b.dataset.on === "1";
      send({ op: "mynode", key: k, name: b.dataset.name || "", on: on });
      toast(on ? "Watching " + (b.dataset.name || "contact") : "Stopped watching", "");
    } else if (b.dataset.act === "tools") {
      detailKey = k;
      pickedRepeater = k;
      renderMesh();
    } else if (b.dataset.act === "rename") {
      const nm = (prompt("Name for this contact:", b.dataset.name || "") || "").trim();
      if (nm) send({ op: "rename", key: b.dataset.k, name: nm });
    } else if (b.dataset.act === "fav") {
      const c = (r.contacts || []).find((x) => x.key === k);
      if (c) c.fav = b.dataset.on === "1";
      send({ op: "fav", key: k, on: b.dataset.on === "1" });
      renderMesh();
    } else if (b.dataset.act === "share") {
      send({ op: "share", key: k });
      toast("Sharing with radios in range", "");
    } else if (b.dataset.act === "reset") {
      if (!confirm("Forget the saved route to this contact? The next message searches the mesh.")) return;
      send({ op: "resetpath", key: k });
    } else if (b.dataset.act === "drop") {
      if (!confirm("Remove this contact from the radio?")) return;
      if (r.contacts) r.contacts = r.contacts.filter((x) => x.key !== k);
      send({ op: "remove", key: k });
      renderMesh();
    } else if (b.dataset.act === "add") {
      send({ op: "contactAdd", key: k });
      if (r.discovered) r.discovered = r.discovered.filter((x) => x.key !== k);
      toast("Adding to contacts", "");
      renderMesh();
    }
  });
  const back = document.getElementById("detailback");
  if (back) back.onclick = () => { detailKey = ""; pathDialog = false; renderMesh(); };
  const copyk = document.getElementById("copykey");
  if (copyk) copyk.onclick = () => {
    const t = (document.getElementById("detailkey") || {}).textContent || "";
    copyText(t).then(() => toast("Copied", ""));
  };
  const showm = document.getElementById("showmap");
  if (showm) showm.onclick = () => {
    const c = ((S.radio && S.radio.contacts) || []).find((x) => x.key === detailKey);
    show("map");
    if (c && c.hasLoc && map) {
      map.setView([Number(c.lat), Number(c.lon)], Math.max(map.getZoom(), 12));
      const m = nodeMarkers.get(c.key);
      if (m && m.openPopup) m.openPopup();
    }
  };
  const reset = document.getElementById("resetpath");
  if (reset) reset.onclick = () => {
    if (!confirm("Forget the saved route to this contact?")) return;
    send({ op: "resetpath", key: detailKey });
  };
  const setp = document.getElementById("setpath");
  if (setp) setp.onclick = () => { pathDialog = true; renderMesh(); };
  const disc = document.getElementById("discoverpath");
  if (disc) disc.onclick = () => { if (disc.disabled) return; send({ op: "path", key: detailKey }); };
  const pathmap = document.getElementById("pathmap");
  if (pathmap) pathmap.onclick = () => {
    const pd = (S.radio && S.radio.path) || {};
    const c = ((S.radio && S.radio.contacts) || []).find((x) => x.key === detailKey);
    enterPathView({ kind: "Out path", who: (c && c.name) || "Contact", hops: pd.out || [], inbound: false, hashBytes: c && c.routeHash, senderAt: c && c.hasLoc ? [Number(c.lat), Number(c.lon)] : null, backScreen: "contacts" });
  };
  const tr2 = document.getElementById("trace2");
  if (tr2) tr2.onclick = () => { pickedRepeater = detailKey; send({ op: "trace", key: detailKey }); toast("Tracing", ""); };
  const pathx = document.getElementById("pathx");
  if (pathx) pathx.onclick = () => { pathDialog = false; renderMesh(); };
  const pathsave = document.getElementById("pathsave");
  if (pathsave) pathsave.onclick = () => {
    const hops = (document.getElementById("pathhex").value || "").split(/[\s,]+/).filter(Boolean);
    send({ op: "setpath", key: detailKey, hops: hops });
    pathDialog = false;
    renderMesh();
  };
  document.querySelectorAll("#pathreps [data-hop]").forEach((b) => b.onclick = () => {
    const box = document.getElementById("pathhex");
    if (!box) return;
    box.value = (box.value ? box.value.replace(/\s+$/, "") + ", " : "") + b.dataset.hop;
  });
  const mctype = document.getElementById("mctype");
  if (mctype) mctype.onchange = () => { meshCType = mctype.value; renderMesh(); };
  const mcheard = document.getElementById("mcheard");
  if (mcheard) mcheard.onchange = () => { meshCHeard = mcheard.value; renderMesh(); };
  const mcsearch = document.getElementById("mcsearch");
  if (mcsearch) mcsearch.oninput = () => {
    clearTimeout(meshQueryTimer);
    meshQueryTimer = setTimeout(() => {
      meshCQuery = mcsearch.value;
      renderMesh();
      const el = document.getElementById("mcsearch");
      if (el) { el.focus(); try { el.setSelectionRange(el.value.length, el.value.length); } catch (e) {} }
    }, 200);
  };
  const mcfavonly = document.getElementById("mcfavonly");
  if (mcfavonly) mcfavonly.onchange = () => { meshCFav = mcfavonly.checked; renderMesh(); };
  const selectedKeys = () => [...document.querySelectorAll("#meshcontacts .csel:checked")].map((el) => el.dataset.k);
  const dropKeys = (keys, label) => {
    if (!keys.length) { toast("No contacts selected", ""); return; }
    if (!confirm(label)) return;
    if (r.contacts) r.contacts = r.contacts.filter((x) => keys.indexOf(x.key) < 0);
    send({ op: "contactsRemove", keys: keys });
    renderMesh();
  };
  const bulk = document.getElementById("mcbulk");
  if (bulk) bulk.onclick = () => dropKeys(selectedKeys(), "Remove the selected contacts from the radio?");
  const stale = document.getElementById("mcstale");
  if (stale) stale.onclick = () => {
    const days = Math.max(1, Number(document.getElementById("mcdays").value) || 30);
    const cut = ((S && S.now) ? Number(S.now) : Date.now()) - days * 86400000;
    const keys = (r.contacts || []).filter((c) => !c.fav && (!c.last || Number(c.last) < cut)).map((c) => c.key);
    dropKeys(keys, "Delete " + keys.length + " non-favourite contacts not heard in " + days + " days?");
  };
  const wipe = document.getElementById("mcwipe");
  if (wipe) wipe.onclick = () => {
    const keys = (r.contacts || []).filter((c) => !c.fav).map((c) => c.key);
    dropKeys(keys, "Remove all " + keys.length + " non-favourite contacts from the radio? Favourites stay. This cannot be undone.");
  };
  const rep = $("#rep");
  if (rep) rep.onchange = () => { pickedRepeater = rep.value; renderMesh(); };
  const key = pickedRepeater;
  const click = (id, fn) => { const el = $(id); if (el) el.onclick = fn; };
  click("#trace", () => { send({ op: "trace", key }); toast("Tracing", ""); });
  click("#path", () => { send({ op: "path", key }); toast("Finding a route", ""); });
  click("#who", () => { send({ op: "discover" }); toast("Asking who can hear this radio", ""); });
  click("#login", () => send({ op: "login", key, password: $("#rpw").value }));
  click("#rstat", () => send({ op: "statusreq", key }));
  click("#rneigh", () => send({ op: "neigh", key }));
  const cli = $("#cli");
  if (cli) cli.onsubmit = (ev) => { ev.preventDefault(); send({ op: "cli", key, cmd: new FormData(cli).get("cmd") }); };
  click("#sync", () => { send({ op: "sync" }); toast("Fetching the next message", ""); });
  wireRadioDesk();
}

function renderStatus() {
  const r = S.radio || {};
  const rows = [
    ["Connection", S.connMsg],
    ["Data source", S.source],
    ["Packets / min", S.ppm],
    ["Nodes known", S.nodesKnown],
    ["Area", (S.area || "") + " · " + (S.radiusMi || 0) + " mi"],
    ["Radio", (r.selfName || "—") + " · " + radioLinkView(r).text],
    ["Transport", radioLinkView(r).title || (r.transport || "—")],
    ["Battery", r.battMv > 0 ? (r.battMv / 1000).toFixed(2) + " V" : "—"],
    ["Listen", S.settings && S.settings.runningListen],
    ["Map packs", (S.maps || []).join(", ") || "none (online tiles)"],
    ["Version", S.v],
    ["WebSocket", "this tab " + ((typeof ws !== "undefined" && ws && (ws.readyState === 0 || ws.readyState === 1)) ? 1 : 0) + " socket · server sockets " + (S.wsClients != null ? S.wsClients : 0)],
    ["Noise floor", noiseFloorText()]
  ];
  const w = S.weather || {};
  const wxRows = w.ok ? [["Temperature", w.temp], ["Humidity", w.rh], ["Barometer", w.baro], ["Wind", w.wind], ["Rain today", w.rain], ["Beacon", w.line], ["Status", (w.stale ? "stale — " : "") + (w.status || "")]] :
    [["Status", w.status || "off"]];
  $("#view").innerHTML = "<div class='pad'><h2>Status</h2><div class='card'><dl>" +
    rows.map((x) => "<dt>" + esc(x[0]) + "</dt><dd>" + esc(x[1]) + "</dd>").join("") + "</dl>" + noiseHead("radio RSSI") + "</div>" +
    "<h2>Weather</h2><div class='card'><dl>" +
    wxRows.map((x) => "<dt>" + esc(x[0]) + "</dt><dd>" + esc(x[1]) + "</dd>").join("") +
    "</dl><p><button class='btn' id='wxnow2'>Send now</button></p></div>" +
    "<p><button class='btn' id='test'>Test alert</button></p></div>";
  $("#test").onclick = () => {
    send({ op: "testalert" });
    toast("Test alert", "If the stream is up, the server confirms it here too.");
  };
  const wx2 = document.getElementById("wxnow2");
  if (wx2) wx2.onclick = () => { send({ op: "wxNow" }); toast("Checking the weather beacon", ""); };
}

function secretBits(share) {
  if (!share) return "";
  return "<div class='row secret-row'><span class='small'>Channel link hidden</span>" +
    "<button type='button' class='btn act' data-act='reveal'>Reveal</button>" +
    "<button type='button' class='btn act' data-act='copysec'>Copy</button>" +
    "<span class='small mono secret' hidden></span></div>";
}
function wireSecrets(root) {
  if (!root) return;
  root.querySelectorAll(".secret-row").forEach((row) => {
    const share = row.dataset.secret || "";
    const reveal = row.querySelector("[data-act=reveal]");
    const copy = row.querySelector("[data-act=copysec]");
    const shown = row.querySelector(".secret");
    if (reveal) reveal.onclick = () => {
      if (!shown) return;
      const open = shown.hidden;
      shown.hidden = !open;
      shown.textContent = open ? share : "";
      reveal.textContent = open ? "Hide" : "Reveal";
    };
    if (copy) copy.onclick = () => {
      copyText(share).then((ok) => { copy.textContent = ok ? "Copied" : "Copy failed"; setTimeout(() => { if (copy.isConnected) copy.textContent = "Copy"; }, 1200); });
    };
  });
}
function field(name, label, value, type) {
  return "<label>" + esc(label) + "<input name='" + name + "' type='" + (type || "text") + "' value='" + esc(value ?? "") + "'></label>";
}
function blank(v) { return v == null || String(v).trim() === ""; }
function radioHandshake(r) {
  return !!(r && (r.fw || r.selfKey || Number(r.fwCode) > 0));
}
function radioLinked(r) {
  r = r || (S && S.radio) || {};
  if (r.state === "Connected" || r.state === "Syncing") return true;
  // Device info already arrived. A stale Connecting must not lock the controls.
  return radioHandshake(r) && r.state !== "Off";
}
function radioLinkView(r) {
  r = r || {};
  const status = r.status || "";
  const link = r.link || "";
  const down = /^(Waiting for |Serial closed|Serial read failed|Serial radio off|Radio off|Radio disconnected|Bluetooth isn't|No Bluetooth|Couldn't |No MeshCore|No radio|Forgot )/;
  let phase = "Offline";
  if (r.state === "Off" || down.test(link) || (down.test(status) && r.state !== "Connected" && r.state !== "Syncing"))
    phase = (down.test(link) ? link : status || "Offline").replace(/\.\.\.$/, "…");
  else if (r.state === "Syncing") phase = "Syncing";
  else if (r.state === "Connected" || radioHandshake(r)) phase = "Connected";
  else if (/^Opening /.test(status) || r.state === "Connecting") phase = "Opening…";
  else if (/^(Looking for |Connecting to |Pairing )/.test(status) || /^(Looking for |Connecting to |Pairing )/.test(link))
    phase = (status || link).replace(/\.\.\.$/, "…");
  else if (r.state) phase = r.state;
  const transport = r.transport === "serial" ? "USB serial" : r.transport === "ble" ? "Bluetooth" : r.transport === "fake" ? "Demo" : (r.transport || "");
  const shortName = r.deviceShort || "";
  const parts = [phase];
  if (transport) parts.push(transport);
  if (shortName) parts.push(shortName);
  const title = r.device || link || status;
  return { text: parts.filter(Boolean).join(" · "), title: title };
}
function settingsDraft() {
  const s = Object.assign({}, (S && S.settings) || {});
  const r = Object.assign({}, (S && S.radio) || {});
  document.querySelectorAll(".set-sec [name]").forEach((el) => {
    if (!el.name) return;
    const v = el.type === "checkbox" ? (el.checked ? "1" : "") : el.value;
    if (el.name === "selfName") r.selfName = v;
    else if (el.name === "pathHash") r.pathHashBytes = Number(v);
    else if (el.name === "lat") { r.lat = v; r.hasLoc = !blank(v) && !blank(r.lon); }
    else if (el.name === "lon") { r.lon = v; r.hasLoc = !blank(r.lat) && !blank(v); }
    else if (el.name === "share") r.locPolicy = v === "1" ? 1 : 0;
    else if (el.name === "freq") r.freq = Number(v);
    else if (el.name === "autoadd") r.manualAdd = v === "1" ? 0 : 1;
    else s[el.name] = el.type === "checkbox" ? el.checked : v;
  });
  return { s, r };
}
function settingsGaps(draft) {
  const s = (draft && draft.s) || (S && S.settings) || {};
  const r = (draft && draft.r) || (S && S.radio) || {};
  const source = s.source || "both";
  const radioOn = source !== "corescope";
  const scopeOn = source !== "radio";
  const transport = s.transport || "auto";
  const linked = radioLinked(r);
  const gaps = [];
  const add = (field, sec, label) => gaps.push({ field, sec, label });
  if (radioOn && transport === "ble" && blank(s.radioName)) add("radioName", "link", "Bluetooth name");
  if (radioOn && transport === "serial" && blank(s.serialDevice)) add("serialDevice", "link", "USB serial device");
  if (radioOn && linked && blank(r.selfName)) add("selfName", "identity", "Radio name");
  if (radioOn && linked && !(Number(r.freq) > 0)) add("freq", "lora", "LoRa frequency");
  if (blank(s.area)) add("area", "map", "Area");
  if (!(Number(s.radiusMi) > 0)) add("radiusMi", "map", "Radius");
  if (radioOn && linked && !r.hasLoc && (blank(r.lat) || blank(r.lon))) add("lat", "identity", "Radio position");
  if (scopeOn && blank(s.server)) add("server", "scope", "CoreScope server");
  if (s.wxOn) {
    const src = s.wxSource || "http";
    if ((src === "http" || src === "file") && blank(s.wxLocation)) add("wxLocation", "weather", "Weather location");
    if (src === "mqtt" && blank(s.wxMqtt)) add("wxMqtt", "weather", "MQTT URL");
    if (src === "sqlite" && blank(s.wxDb)) add("wxDb", "weather", "Weather database");
    if (blank(s.wxCall)) add("wxCall", "weather", "Callsign");
    if (blank(s.wxChannel)) add("wxChannel", "weather", "Weather channel");
  }
  return gaps;
}
function paintNeedDot() {
  const dot = document.getElementById("setdot");
  if (!dot) return;
  dot.hidden = settingsGaps(document.querySelector(".set-sec") ? settingsDraft() : null).length === 0;
}
function applyRequirements() {
  const gaps = settingsGaps(settingsDraft());
  const byField = {};
  gaps.forEach((g) => { byField[g.field] = g; });
  document.querySelectorAll(".set-sec [data-req]").forEach((el) => {
    const on = !!byField[el.dataset.req];
    el.classList.toggle("missing", on);
    const hint = el.querySelector(".need-hint");
    if (hint) hint.hidden = !on;
  });
  document.querySelectorAll(".set-sec").forEach((sec) => {
    const id = sec.dataset.sec;
    const tag = sec.querySelector(".need-tag");
    if (tag) tag.hidden = !gaps.some((g) => g.sec === id);
  });
  const banner = document.getElementById("needbanner");
  if (banner) {
    if (!gaps.length) banner.hidden = true;
    else {
      banner.hidden = false;
      banner.innerHTML = "<b>Still needs setting</b>" + gaps.map((g) =>
        "<button type='button' data-goto='f-" + g.field + "'>" + esc(g.label) + "</button>").join("");
      banner.querySelectorAll("[data-goto]").forEach((b) => b.onclick = () => {
        const el = document.getElementById(b.dataset.goto);
        if (!el) return;
        el.scrollIntoView({ block: "center" });
        const focus = el.querySelector("input, select, textarea") || el;
        if (focus.focus) focus.focus();
      });
    }
  }
  paintNeedDot();
}
function formValues(form) {
  const o = {};
  form.querySelectorAll("input, select, textarea").forEach((el) => {
    if (!el.name || el.disabled) return;
    o[el.name] = el.type === "checkbox" ? (el.checked ? "1" : "") : String(el.value ?? "");
  });
  return o;
}
let sectionWait = null;
function noteSection(id, text, ok) {
  const sec = document.getElementById("sec-" + id);
  if (!sec) return;
  const n = sec.querySelector(".set-note");
  if (!n) return;
  n.textContent = text || "";
  n.className = "set-note small " + (ok ? "ok" : text ? "err" : "");
}
function refreshSection(form) {
  if (!form) return;
  const id = form.dataset.sec;
  const dirty = JSON.stringify(formValues(form)) !== form.dataset.base;
  form.classList.toggle("dirty", dirty);
  const sec = form.closest(".set-sec");
  if (sec) sec.classList.toggle("dirty", dirty);
  const unsaved = sec && sec.querySelector(".unsaved");
  if (unsaved) unsaved.hidden = !dirty;
  const btn = form.querySelector("button.save");
  if (btn) btn.disabled = !dirty;
  const bar = document.getElementById("savebar");
  if (bar) bar.hidden = !document.querySelector(".set-sec.dirty");
  applyRequirements();
}
function bindSection(form, onSave) {
  if (!form) return;
  form.dataset.base = JSON.stringify(formValues(form));
  const poke = () => refreshSection(form);
  form.addEventListener("input", poke);
  form.addEventListener("change", poke);
  form.onsubmit = (ev) => {
    ev.preventDefault();
    const btn = form.querySelector("button.save");
    if (btn && btn.disabled) return;
    sectionWait = form.dataset.sec;
    noteSection(form.dataset.sec, "Saving…", true);
    const ok = onSave(formValues(form));
    if (ok === false) {
      sectionWait = null;
      noteSection(form.dataset.sec, "Not sent", false);
      return;
    }
    form.dataset.base = JSON.stringify(formValues(form));
    refreshSection(form);
  };
  refreshSection(form);
}
function savePi(fields) {
  const body = Object.assign({ op: "settings" }, fields);
  send(body);
  if (!S.settings) S.settings = {};
  Object.keys(fields).forEach((k) => {
    if (k === "op") return;
    if (k === "wxOn" || k === "demo" || k === "phoneMode" || k === "chatsToSd" || k === "alertSound" ||
        k === "alertMyNodes" || k === "alertNewNodes" || k === "showControl" || k === "clearPassword") return;
    S.settings[k] = fields[k];
  });
  if (fields.traceMin != null) S.settings.traceMin = fields.traceMin;
  if (fields.mapStyle) S.settings.mapStyle = fields.mapStyle;
  if (fields.source) S.settings.source = fields.source;
  toast("Saving settings", "");
}
function chk(name, label, on) {
  return "<label class='row' id='f-" + name + "' data-req='" + name + "'><input type='checkbox' name='" + name + "'" +
    (on ? " checked" : "") + "> " + esc(label) + "</label>";
}
function reqField(name, label, inner) {
  return "<label id='f-" + name + "' data-req='" + name + "'>" + esc(label) +
    "<span class='need-hint'>Required</span>" + inner + "</label>";
}
function contactPolicy(r) {
  r = r || {};
  const cfg = Number(r.autoaddConfig) || 0;
  const manual = Number(r.manualAdd) || 0;
  if (!r.autoaddKnown) return { on: manual === 0, chat: true, repeater: true, room: true, sensor: true, overwrite: !!(cfg & 1), maxHops: Number(r.autoaddMaxHops) || 0 };
  if (manual === 0) return { on: true, chat: true, repeater: true, room: true, sensor: true, overwrite: !!(cfg & 1), maxHops: Number(r.autoaddMaxHops) || 0 };
  const bits = cfg & 0x1e;
  return {
    on: bits !== 0, chat: !!(cfg & 0x02), repeater: !!(cfg & 0x04), room: !!(cfg & 0x08), sensor: !!(cfg & 0x10),
    overwrite: !!(cfg & 1), maxHops: Number(r.autoaddMaxHops) || 0
  };
}
function contactCard(r, saveRow, head) {
  const linked = radioLinked(r);
  const pol = contactPolicy(r);
  const advanced = !!(r.autoaddKnown);
  const hopsOk = !!(r.autoaddHopsKnown);
  const off = linked ? "" : " disabled";
  const adv = linked && advanced ? "" : " disabled";
  const hop = linked && hopsOk ? "" : " disabled";
  const n = (r.contacts || []).length;
  const max = Number(r.maxContacts) || 0;
  const pct = max ? Math.min(100, Math.round((100 * n) / max)) : 0;
  const near = max && n * 10 >= max * 9;
  let note = "Auto-add uses the companion's contact table. Favourite contacts are never overwritten.";
  if (!linked) note = "Connect the companion radio to read the contact settings.";
  else if (r.autoaddUnsupported) note = "This radio's firmware does not support auto-add types, overwrite, or a hop limit. The on/off switch still works.";
  else if (!r.autoaddKnown) note = "Reading auto-add settings from the radio.";
  else if (!hopsOk) note += " This firmware does not report a hop limit.";
  const gauge = max
    ? "<div class='gauge' title='" + n + " of " + max + "'><span style='width:" + pct + "%'" + (near ? " class='warn'" : "") + "></span></div><p class='small" + (near ? " warn" : "") + "'>" + n + " / " + max + " contacts" + (near ? " · nearly full" : "") + "</p>"
    : "<p class='small'>" + n + " contacts</p>";
  return "<section class='card set-sec' id='sec-contacts' data-sec='contacts'>" + head("contacts", "Contacts") +
    "<p class='small'>" + note + "</p>" + gauge +
    "<form class='grid' id='form-contacts' data-sec='contacts'>" +
    "<label class='row'><input name='on' type='checkbox'" + (pol.on ? " checked" : "") + off + "> Auto-add contacts</label>" +
    "<label class='row'><input name='chat' type='checkbox'" + (pol.chat ? " checked" : "") + adv + "> Companions / chat</label>" +
    "<label class='row'><input name='repeater' type='checkbox'" + (pol.repeater ? " checked" : "") + adv + "> Repeaters</label>" +
    "<label class='row'><input name='room' type='checkbox'" + (pol.room ? " checked" : "") + adv + "> Room servers</label>" +
    "<label class='row'><input name='sensor' type='checkbox'" + (pol.sensor ? " checked" : "") + adv + "> Sensors</label>" +
    "<label class='row'><input name='overwrite' type='checkbox'" + (pol.overwrite ? " checked" : "") + adv + "> Overwrite oldest non-favourite when full</label>" +
    "<label>Max hops for auto-add<input name='maxHops' type='number' min='0' max='64' value='" + pol.maxHops + "'" + hop + "></label>" +
    "<p class='small'>0 means no hop limit. 1 is direct only (0 hops). 2 allows one hop.</p>" +
    saveRow + "</form></section>";
}
function renderSettings() {
  const s = S.settings || {};
  const r = S.radio || {};
  const pct = r.battMv > 3000 ? Math.round(Math.max(0, Math.min(100, (r.battMv - 3300) / 9))) : null;
  const linked = radioLinked(r);
  const corescopeOnly = s.source === "corescope";
  const hashOk = linked && !corescopeOnly && !!r.pathHashKnown && Number(r.fwCode) >= 10;
  const hashBytes = hashOk ? (Number(r.pathHashBytes) || 1) : 1;
  const hashOpts = [1, 2, 3].map((n) => "<option value='" + n + "'" + (hashBytes === n ? " selected" : "") + ">" +
    n + " byte" + (n === 1 ? " (recommended)" : "s") + "</option>").join("");
  let hashNote = "This is the size just read from the radio. 1-byte is the default, and the size to keep unless every repeater you use is on firmware 1.14 or newer. Older repeaters drop 2-byte and 3-byte messages.";
  if (corescopeOnly) hashNote = "CoreScope only: no companion radio is in use, so path hash size stays unset here.";
  else if (!linked) hashNote = "Connect the companion radio to read path hash size.";
  else if (!hashOk) hashNote = "This radio's firmware is older than 1.14, or it did not report path hash size. The control stays off, and 1-byte hashes stay in use.";
  const ports = s.serialPorts || [];
  const portOpts = "<option value=''>Auto (USB by-id)</option>" +
    (s.serialDevice && ports.indexOf(s.serialDevice) < 0 ? "<option selected>" + esc(s.serialDevice) + "</option>" : "") +
    ports.map((p) => "<option" + (s.serialDevice === p ? " selected" : "") + ">" + esc(p) + "</option>").join("");
  const kinds = ["public", "hashtag", "private"];
  const chans = timeSort(r.channels || [], (c) => c.idx, "radio-channels").map((c) =>
    "<div class='feed-item'><b>" + esc(c.name) + "</b> <span class='small'>slot " + c.idx + " · " + esc(kinds[c.kind] || "channel") + "</span>" +
    (c.share ? "<div class='row secret-row' data-secret='" + esc(c.share) + "'><span class='small'>Channel link hidden</span><button type='button' class='btn act' data-act='reveal'>Reveal</button><button type='button' class='btn act' data-act='copysec'>Copy</button><span class='small mono secret' hidden></span></div>" : "") +
    "<form class='row rdrename' data-idx='" + c.idx + "'><input name='name' value='" + esc(c.name) + "'>" +
    "<input name='secret' placeholder='new secret hex, optional'><button type='submit' class='btn act'>Rename</button></form>" +
    "<button type='button' class='btn act' data-act='chremove' data-idx='" + c.idx + "' data-name='" + esc(c.name) + "'>Remove</button></div>").join("") ||
    "<div class='muted'>No channels on the radio yet.</div>";
  const saveRow = "<div class='row set-actions'><button type='submit' class='btn save' disabled>Save</button><span class='set-note small'></span></div>";
  const head = (id, title) => "<h2>" + title + " <span class='unsaved' hidden>unsaved changes</span><span class='need-tag' hidden>needs setup</span></h2>";
  const statusRows = [
    ["Connection", S.connMsg], ["Data source", S.source], ["Packets / min", S.ppm], ["Nodes known", S.nodesKnown],
    ["Area", (S.area || "") + " · " + (S.radiusMi || 0) + " mi"],
    ["Radio", (r.selfName || "—") + " · " + radioLinkView(r).text],
    ["Version", S.v],
    ["WebSocket", "this tab " + ((typeof ws !== "undefined" && ws && (ws.readyState === 0 || ws.readyState === 1)) ? 1 : 0) + " socket · server sockets " + (S.wsClients != null ? S.wsClients : 0)],
    ["Noise floor", noiseFloorText()]
  ];
  $("#view").innerHTML = "<div class='pad grid' id='settings-root'><h2>Settings</h2>" +
    "<div class='need-banner' id='needbanner' hidden></div>" +
    "<h2 class='set-group'>Data sources</h2>" +
    "<section class='card set-sec' id='sec-source' data-sec='source'>" + head("source", "Data source") +
    "<form class='grid' id='form-source' data-sec='source'>" +
    "<label id='f-source' data-req='source'>Live data<select name='source'>" +
    ["both", "corescope", "radio"].map((m) => "<option value='" + m + "'" + (s.source === m ? " selected" : "") + ">" +
      (m === "both" ? "CoreScope and my radio" : m === "corescope" ? "CoreScope only (no radio)" : "My radio only (CoreScope off)") + "</option>").join("") +
    "</select></label>" + saveRow + "</form></section>" +
    "<section class='card set-sec' id='sec-link' data-sec='link'>" + head("link", "Radio link") +
    "<p class='small'>How this Pi reaches the companion. Auto uses a USB radio when one is plugged in.</p>" +
    "<form class='grid' id='form-link' data-sec='link'>" +
    "<label id='f-transport' data-req='transport'>Link<select name='transport'>" +
    ["auto", "serial", "ble"].map((m) => "<option value='" + m + "'" + ((s.transport || "auto") === m ? " selected" : "") + ">" +
      (m === "auto" ? "Auto (USB, then Bluetooth)" : m === "serial" ? "USB serial" : "Bluetooth") + "</option>").join("") +
    "</select></label>" +
    "<label id='f-serialDevice' data-req='serialDevice'>USB serial device<select name='serialDevice'>" + portOpts + "</select></label>" +
    "<label id='f-radioName' data-req='radioName'>Bluetooth name contains<input name='radioName' value='" + esc(s.radioName || "") + "'></label>" +
    saveRow + "</form></section>" +
    "<h2 class='set-group'>Radio</h2>" +
    "<section class='card set-sec' id='sec-identity' data-sec='identity'>" + head("identity", "This radio") +
    "<p class='small' title='" + esc(radioLinkView(r).title) + "'>" + esc(radioLinkView(r).text) + (r.model ? " · " + esc(r.model) : "") + (r.fw ? " " + esc(r.fw) : "") +
    (r.battMv > 0 ? " · " + (r.battMv / 1000).toFixed(2) + " V" + (pct != null ? " ~" + pct + "%" : "") : "") + "</p>" +
    "<form class='grid' id='form-identity' data-sec='identity'>" +
    "<label id='f-selfName' data-req='selfName'>Name other radios see<input name='selfName' maxlength='31' value='" + esc(r.selfName || "") + "'></label>" +
    "<div id='pathhash'><p class='small'>" + hashNote + "</p>" +
    "<label id='f-pathHash'>Bytes per hop<select id='rdhash' name='pathHash'" + (hashOk ? "" : " disabled") + ">" + hashOpts + "</select></label></div>" +
    "<div class='row'><label id='f-lat' data-req='lat'>Latitude<input name='lat' type='number' step='0.000001' value='" + (r.hasLoc ? r.lat : "") + "'></label>" +
    "<label id='f-lon' data-req='lon'>Longitude<input name='lon' type='number' step='0.000001' value='" + (r.hasLoc ? r.lon : "") + "'></label></div>" +
    chk("share", "Include this position when you say hello", !!r.locPolicy) +
    "<div class='row'><button type='button' class='btn act' id='rdarea'>Use area location</button></div>" +
    saveRow + "</form>" +
    "<div class='row'><button type='button' class='btn act' id='rdnear'>Hello nearby (zero hop)</button>" +
    "<button type='button' class='btn act' id='rdflood'>Hello everywhere (flood)</button></div>" +
    myShareHtml(r) + "</section>" +
    regionSettingsCard() +
    contactCard(r, saveRow, head) +
    "<section class='card set-sec' id='sec-lora' data-sec='lora'>" + head("lora", "LoRa") +
    "<p class='small'>Everyone nearby has to use the same region, or you will not hear each other. A preset fills the numbers. Save is what sends them to the radio.</p>" +
    "<form class='grid' id='form-lora' data-sec='lora'>" +
    "<div class='row' id='rdpresets'>" + RADIO_PRESETS.map((p, i) => "<button type='button' class='btn act' data-preset='" + i + "'>" + esc(p[0]) + "</button>").join("") + "</div>" +
    "<label id='f-freq' data-req='freq'>Frequency (MHz)<input name='freq' type='number' step='0.001' value='" + (r.freq || "") + "'></label>" +
    "<div class='row'><label>Bandwidth (kHz)<input name='bw' type='number' step='0.1' value='" + (r.bw || "") + "'></label>" +
    "<label>SF<input name='sf' type='number' value='" + (r.sf || "") + "'></label>" +
    "<label>CR<input name='cr' type='number' value='" + (r.cr || "") + "'></label>" +
    "<label>Power (dBm)<input name='txPower' type='number' value='" + (r.txPower || 0) + "'></label></div>" +
    saveRow + "</form></section>" +
    "<section class='card set-sec' id='sec-channels' data-sec='channels'>" + head("channels", "Channels") +
    "<p class='small'>Adding, renaming, and removing a channel happen right away. They are actions, not a section save.</p>" +
    "<form id='rdjoin' class='row'><input name='link' placeholder='#hashtag or meshcore://channel/add?…'><button type='submit' class='btn act'>Add</button></form>" +
    "<div class='row'><form id='rdpriv' class='row'><input name='name' placeholder='New private channel'><button type='submit' class='btn act'>Create</button></form>" +
    "<button type='button' class='btn act' id='rdpub'>Add Public</button></div>" + chans + "</section>" +
    "<h2 class='set-group'>Display and alerts</h2>" +
    "<section class='card set-sec' id='sec-map' data-sec='map'>" + head("map", "Map and display") +
    "<form class='grid' id='form-map' data-sec='map'>" +
    reqField("area", "Area (city, postcode, or lat, lon)", "<input name='area' value='" + esc(s.area || "") + "'>") +
    reqField("radiusMi", "Radius (miles)", "<input name='radiusMi' type='number' value='" + esc(s.radiusMi ?? "") + "'>") +
    "<label>Map<select name='mapStyle'><option value='dark'" + (s.mapStyle === "dark" ? " selected" : "") + ">dark</option><option value='light'" +
    (s.mapStyle === "light" ? " selected" : "") + ">light</option><option value='none'" + (s.mapStyle === "none" ? " selected" : "") + ">none</option></select></label>" +
    field("traceMin", "Map traces fade after (minutes, 0 keeps them)", s.traceMin != null ? s.traceMin : 10, "number") +
    field("tz", "Time zone (POSIX)", s.tz) +
    field("keywords", "Keyword alerts", s.keywords) +
    field("mentionNames", "Mention names", s.mentionNames) +
    field("myNodesText", "My Nodes names", s.myNodesText) +
    field("mutedChannels", "Muted channels", s.mutedChannels) +
    chk("showControl", "Show control packets", !!s.showControl) +
    chk("alertSound", "Sound on alerts", !!s.alertSound) +
    chk("alertMyNodes", "Alert when My Nodes go quiet", !!s.alertMyNodes) +
    chk("alertNewNodes", "Alert on new nodes", !!s.alertNewNodes) +
    field("quietMin", "Quiet after (minutes)", s.quietMin, "number") +
    field("dmTries", "Direct message attempts", s.dmTries != null ? s.dmTries : 3, "number") +
    "<p class='small'>Default 3, the same as the MeshCore phone app. Earlier tries use the saved path. The last try forgets that path and floods. 1 to 8.</p>" +
    field("silentHours", "Silent after (hours)", s.silentHours, "number") +
    saveRow + "</form></section>" +
    "<section class='card set-sec' id='sec-scope' data-sec='scope'>" + head("scope", "CoreScope") +
    "<p class='small'>Used only when Live data includes CoreScope. Radio only never contacts this server.</p>" +
    "<form class='grid' id='form-scope' data-sec='scope'>" +
    reqField("server", "CoreScope server", "<input name='server' value='" + esc(s.server || "") + "'>") +
    saveRow + "</form></section>" +
    "<h2 class='set-group'>System</h2>" +
    "<section class='card set-sec' id='sec-weather' data-sec='weather'>" + head("weather", "Weather beacon") +
    "<form class='grid' id='form-weather' data-sec='weather'>" +
    chk("wxOn", "Send a weather line on the radio", !!s.wxOn) +
    "<label>Source<select name='wxSource'>" +
    ["http", "file", "mqtt", "sqlite"].map((m) => "<option value='" + m + "'" + ((s.wxSource || "http") === m ? " selected" : "") + ">" +
      (m === "http" ? "weewx HTTP JSON" : m === "file" ? "JSON file" : m === "mqtt" ? "MQTT topic" : "weewx SQLite archive") + "</option>").join("") +
    "</select></label>" +
    reqField("wxLocation", "HTTP URL or JSON file", "<input name='wxLocation' value='" + esc(s.wxLocation || "") + "'>") +
    reqField("wxMqtt", "MQTT URL", "<input name='wxMqtt' value='" + esc(s.wxMqtt || "") + "'>") +
    reqField("wxDb", "weewx archive.sdb", "<input name='wxDb' value='" + esc(s.wxDb || "") + "'>") +
    reqField("wxCall", "Callsign", "<input name='wxCall' value='" + esc(s.wxCall || "") + "'>") +
    field("wxTemplate", "Line template", s.wxTemplate || "{call} WX {temp} {rh} {baro} {wind} R{rain}") +
    "<label>Units<select name='wxUnits'><option value='us'" + (s.wxUnits !== "metric" ? " selected" : "") + ">US</option><option value='metric'" +
    (s.wxUnits === "metric" ? " selected" : "") + ">Metric</option></select></label>" +
    reqField("wxChannel", "Channel", "<input name='wxChannel' value='" + esc(s.wxChannel || "") + "'>") +
    field("wxEvery", "Every (minutes, min 5)", s.wxEvery || 15, "number") +
    saveRow + "</form>" +
    "<div class='row'><button type='button' class='btn act' id='wxnow'>Send weather now</button></div></section>" +
    "<section class='card'><h2>Blocked senders</h2><p class='small'>Hidden in Chatter and Mesh on every browser. Unblock puts their messages back.</p><div id='blocked'>" +
    (((S.settings && S.settings.blockedSenders) || "").split(",").map((s) => s.trim()).filter(Boolean).map((n) =>
      "<div class='row'><span>" + esc(n) + "</span><button type='button' class='btn act' data-unblock='" + esc(n) + "'>Unblock</button></div>").join("") ||
      "<p class='small'>No blocked senders.</p>") + "</div></section>" +
    "<section class='card set-sec' id='sec-maint' data-sec='maint'>" + head("maint", "This Pi") +
    "<p class='small'>Listen address and port apply the next time the service starts. The page is on " +
    esc(s.runningListen || "this Pi") + ".</p>" +
    "<form class='grid' id='form-maint' data-sec='maint'>" +
    field("listen", "Listen address", s.listen) +
    field("port", "Port", s.port, "number") +
    "<label>Password (blank leaves it)<input name='password' type='password' placeholder='" + (s.passwordSet ? "password is set" : "no password") + "'></label>" +
    chk("clearPassword", "Clear the password", false) +
    chk("demo", "Demo mode", !!s.demo) +
    chk("phoneMode", "Leave messages for my phone", !!s.phoneMode) +
    chk("chatsToSd", "Keep chats on disk", !!s.chatsToSd) +
    saveRow + "</form>" +
    "<div class='row'><button type='button' class='btn act' id='rdstats'>Refresh stats</button>" +
    "<button type='button' class='btn act' id='rdclock'>Set clock from the Pi</button>" +
    "<button type='button' class='btn act' id='rdreboot'>Reboot radio</button>" +
    "<button type='button' class='btn act' id='forget'>Forget Bluetooth radio</button></div>" +
    "<form id='rdpin' class='row'><input name='pin' inputmode='numeric' maxlength='6' placeholder='New radio PIN (6 digits)'><button type='submit' class='btn act'>Change radio PIN</button></form>" +
    "</section>" +
    "<section class='card'><h2>Status</h2><dl>" +
    statusRows.map((x) => "<dt>" + esc(x[0]) + "</dt><dd>" + esc(x[1]) + "</dd>").join("") +
    "</dl>" + noiseHead("radio RSSI") + "<p><button type='button' class='btn act' id='test'>Test alert</button></p></section>" +
    "<div class='savebar' id='savebar' hidden><span>Unsaved changes</span><button type='button' class='btn' id='savediscard'>Discard</button><button type='button' class='btn primary' id='saveall'>Save</button></div></div>";
  document.querySelectorAll(".need-hint").forEach((el) => { el.hidden = true; });
  bindSection(document.getElementById("form-source"), (v) => { savePi({ source: v.source }); });
  bindSection(document.getElementById("form-link"), (v) => {
    savePi({ transport: v.transport, serialDevice: v.serialDevice, radioName: v.radioName });
  });
  const regionSel = document.getElementById("regiondefault");
  if (regionSel && !regionSel.disabled) regionSel.onchange = () => {
    if (!S.settings) S.settings = {};
    S.settings.regionDefault = regionSel.value;
    send({ op: "region", action: "default", code: regionSel.value });
  };
  document.querySelectorAll("[data-rmregion]").forEach((b) => b.onclick = () => {
    const code = b.dataset.rmregion;
    if (!code || code === "*") return;
    if (!S.settings) S.settings = {};
    S.settings.regionCodes = regionCodes().filter((c) => c !== code).join(",");
    if ((S.settings.regionDefault || "") === code) S.settings.regionDefault = "";
    send({ op: "region", action: "remove", code: code });
    renderSettings();
  });
  document.querySelectorAll("[data-addregion]").forEach((b) => b.onclick = () => {
    const code = b.dataset.addregion;
    if (!code || code === "*") return;
    if (!S.settings) S.settings = {};
    const have = regionCodes();
    if (have.indexOf(code) < 0) S.settings.regionCodes = have.concat([code]).join(",");
    send({ op: "region", action: "add", code: code });
    renderSettings();
  });
  const regionAdd = document.getElementById("regionadd");
  if (regionAdd) regionAdd.onsubmit = (ev) => {
    ev.preventDefault();
    const code = String(new FormData(regionAdd).get("code") || "").trim().toLowerCase().replace(/^#/, "");
    if (!code) return;
    send({ op: "region", action: "add", code: code });
    if (!S.settings) S.settings = {};
    const have = regionCodes();
    if (have.indexOf(code) < 0) S.settings.regionCodes = have.concat([code]).join(",");
    renderSettings();
  };
  bindSection(document.getElementById("form-identity"), (v) => {
    if (blank(v.selfName)) { noteSection("identity", "The radio needs a name", false); return false; }
    const cur = S.radio || {};
    if (v.selfName !== (cur.selfName || "")) send({ op: "setname", name: v.selfName });
    const hash = document.getElementById("rdhash");
    if (hash && !hash.disabled && Number(v.pathHash) !== Number(cur.pathHashBytes)) {
      if (S.radio) { S.radio.pathHashBytes = Number(v.pathHash); S.radio.pathHashMode = Number(v.pathHash) - 1; S.radio.pathHashKnown = true; }
      send({ op: "pathhash", bytes: Number(v.pathHash) });
    }
    send({ op: "location", share: v.share === "1", lat: Number(v.lat), lon: Number(v.lon) });
    if (S.radio) {
      S.radio.selfName = v.selfName;
      S.radio.locPolicy = v.share === "1" ? 1 : 0;
      if (v.lat !== "" && v.lon !== "") { S.radio.lat = Number(v.lat); S.radio.lon = Number(v.lon); S.radio.hasLoc = true; }
    }
    toast("Saving radio identity", "");
  });
  bindSection(document.getElementById("form-contacts"), (v) => {
    if (!radioLinked(S.radio || {})) { noteSection("contacts", "The radio is not connected", false); return false; }
    send({
      op: "autoaddconfig", on: v.on === "1", chat: v.chat === "1", repeater: v.repeater === "1",
      room: v.room === "1", sensor: v.sensor === "1", overwrite: v.overwrite === "1", maxHops: Number(v.maxHops) || 0
    });
    if (S.radio) {
      const on = v.on === "1";
      const types = (v.chat === "1" ? 0x02 : 0) | (v.repeater === "1" ? 0x04 : 0) | (v.room === "1" ? 0x08 : 0) | (v.sensor === "1" ? 0x10 : 0);
      S.radio.manualAdd = on && !S.radio.autoaddKnown ? 0 : 1;
      if (S.radio.autoaddKnown) S.radio.autoaddConfig = (v.overwrite === "1" ? 1 : 0) | (on ? types : 0);
      if (S.radio.autoaddHopsKnown) S.radio.autoaddMaxHops = Number(v.maxHops) || 0;
    }
    toast("Saving contact settings", "");
  });
  bindSection(document.getElementById("form-lora"), (v) => {
    const freq = Number(v.freq), bw = Number(v.bw), sf = Number(v.sf), cr = Number(v.cr), dbm = Number(v.txPower);
    if (!(freq > 0)) { noteSection("lora", "Frequency is required", false); return false; }
    if (!confirm("Send these LoRa settings to the radio (" + freq + " MHz, BW " + bw + ", SF" + sf + ", CR" + cr + ", " + dbm + " dBm)?\n\nA mismatch with the rest of your area means you will stop hearing them.")) return false;
    send({ op: "setradio", freq, bw, sf, cr });
    send({ op: "txpower", dbm });
    if (S.radio) { S.radio.freq = freq; S.radio.bw = bw; S.radio.sf = sf; S.radio.cr = cr; S.radio.txPower = dbm; }
    toast("Saving LoRa settings", "");
  });
  bindSection(document.getElementById("form-map"), (v) => {
    savePi({
      area: v.area, radiusMi: Number(v.radiusMi), mapStyle: v.mapStyle, traceMin: Number(v.traceMin), tz: v.tz,
      keywords: v.keywords, mentionNames: v.mentionNames, myNodesText: v.myNodesText, mutedChannels: v.mutedChannels,
      showControl: v.showControl === "1", alertSound: v.alertSound === "1", alertMyNodes: v.alertMyNodes === "1",
      alertNewNodes: v.alertNewNodes === "1", quietMin: Number(v.quietMin), silentHours: Number(v.silentHours),
      dmTries: Math.max(1, Math.min(8, Number(v.dmTries) || 3))
    });
  });
  bindSection(document.getElementById("form-scope"), (v) => { savePi({ server: v.server }); });
  bindSection(document.getElementById("form-weather"), (v) => {
    savePi({
      wxOn: v.wxOn === "1", wxSource: v.wxSource, wxLocation: v.wxLocation, wxMqtt: v.wxMqtt, wxDb: v.wxDb,
      wxCall: v.wxCall, wxTemplate: v.wxTemplate, wxUnits: v.wxUnits, wxChannel: v.wxChannel, wxEvery: Number(v.wxEvery)
    });
    if (S.settings) {
      S.settings.wxOn = v.wxOn === "1";
      S.settings.wxSource = v.wxSource;
    }
  });
  bindSection(document.getElementById("form-maint"), (v) => {
    const body = {
      listen: v.listen, port: Number(v.port), demo: v.demo === "1", phoneMode: v.phoneMode === "1", chatsToSd: v.chatsToSd === "1",
      clearPassword: v.clearPassword === "1"
    };
    if (v.password) body.password = v.password;
    savePi(body);
  });
  const click = (id, fn) => { const el = document.getElementById(id); if (el) el.onclick = fn; };
  click("rdarea", () => {
    const c = (S && S.center) || [0, 0];
    const lat = document.querySelector("#form-identity input[name=lat]");
    const lon = document.querySelector("#form-identity input[name=lon]");
    if (lat) lat.value = (Math.round(c[0] * 100) / 100).toFixed(2);
    if (lon) lon.value = (Math.round(c[1] * 100) / 100).toFixed(2);
    const share = document.querySelector("#form-identity input[name=share]");
    if (share) share.checked = true;
    refreshSection(document.getElementById("form-identity"));
  });
  click("rdnear", () => { send({ op: "advert", flood: false }); toast("Hello sent nearby", ""); });
  click("rdflood", () => { send({ op: "advert", flood: true }); toast("Hello sent across the mesh", ""); });
  click("rdstats", () => { send({ op: "stats" }); toast("Asked the radio for stats", ""); });
  click("rdclock", () => { send({ op: "clock" }); toast("Setting the radio clock", ""); });
  click("rdreboot", () => { if (confirm("Reboot the companion radio? It will drop off for a few seconds.")) send({ op: "reboot" }); });
  click("forget", () => { if (confirm("Forget the Bluetooth radio this Pi last paired with?")) send({ op: "forget" }); });
  click("wxnow", () => { send({ op: "wxNow" }); toast("Checking the weather beacon", ""); });
  click("test", () => { send({ op: "testalert" }); toast("Test alert", "If the stream is up, the server confirms it here too."); });
  click("saveall", () => { document.querySelectorAll(".set-sec.dirty button.save").forEach((b) => b.click()); });
  click("savediscard", () => renderSettings());
  wireSecrets(document.getElementById("sec-channels"));
  wireSecrets(document.getElementById("radiodesk"));
  click("rdpub", () => send({ op: "channel", action: "public" }));
  document.querySelectorAll("#rdpresets button").forEach((b) => b.onclick = () => {
    const p = RADIO_PRESETS[Number(b.dataset.preset)];
    const form = document.getElementById("form-lora");
    if (!p || !form) return;
    form.querySelector("[name=freq]").value = p[1];
    form.querySelector("[name=bw]").value = p[2];
    form.querySelector("[name=sf]").value = p[3];
    form.querySelector("[name=cr]").value = p[4];
    refreshSection(form);
  });
  const join = document.getElementById("rdjoin");
  if (join) join.onsubmit = (ev) => {
    ev.preventDefault();
    const raw = String(new FormData(join).get("link") || "").trim();
    if (!raw) return;
    if (raw.startsWith("meshcore://")) {
      let name = "", secret = "";
      try {
        const u = new URL(raw);
        name = u.searchParams.get("name") || "";
        secret = u.searchParams.get("secret") || "";
      } catch (e) { toast("That link could not be read", ""); return; }
      if (secret) send({ op: "channel", action: "private", name, secret });
      else send({ op: "channel", action: "hashtag", name });
    } else send({ op: "channel", action: "hashtag", name: raw });
    join.reset();
  };
  const priv = document.getElementById("rdpriv");
  if (priv) priv.onsubmit = (ev) => {
    ev.preventDefault();
    send({ op: "channel", action: "private", name: new FormData(priv).get("name") });
    priv.reset();
  };
  document.querySelectorAll(".rdrename").forEach((form) => form.onsubmit = (ev) => {
    ev.preventDefault();
    const fd = new FormData(form);
    const secret = String(fd.get("secret") || "").trim();
    if (secret) send({ op: "channel", action: "update", idx: Number(form.dataset.idx), name: fd.get("name"), secret });
    else send({ op: "channel", action: "rename", idx: Number(form.dataset.idx), name: fd.get("name") });
  });
  document.querySelectorAll("[data-act=chremove]").forEach((b) => b.onclick = () => {
    if (!confirm("Remove " + (b.dataset.name || "this channel") + " from the radio?")) return;
    send({ op: "channel", action: "remove", idx: Number(b.dataset.idx) });
  });
  const pin = document.getElementById("rdpin");
  if (pin) pin.onsubmit = (ev) => {
    ev.preventDefault();
    const p = String(new FormData(pin).get("pin") || "");
    if (!/^\d{6}$/.test(p)) { toast("The PIN must be 6 digits", ""); return; }
    if (!confirm("Change the Bluetooth PIN stored on the radio? USB keeps working. The next Bluetooth connection needs this PIN.")) return;
    send({ op: "pin", pin: Number(p) });
    pin.reset();
  };
  document.querySelectorAll("[data-unblock]").forEach((b) => b.onclick = () => {
    const name = b.dataset.unblock || "";
    const cur = ((S.settings && S.settings.blockedSenders) || "").split(",").map((s) => s.trim()).filter((s) => s && s.toLowerCase() !== name.toLowerCase());
    if (!S.settings) S.settings = {};
    S.settings.blockedSenders = cur.join(", ");
    send({ op: "block", name: name, on: false });
    renderSettings();
  });
  applyRequirements();
}

const HOP_MI = 50 / 1.609344;
function hopBytes() {
  const n = Number(S && S.radio && S.radio.pathHashBytes) || 1;
  return n < 1 ? 1 : n > 3 ? 3 : n;
}
function hopPrefix(key, bytes) {
  let n = bytes == null ? hopBytes() : Number(bytes);
  if (!(n >= 1)) n = 1;
  if (n > 3) n = 3;
  return String(key || "").slice(0, n * 2).toLowerCase();
}
function traceCandidates() {
  const out = [];
  const seen = {};
  const add = (key, name, lat, lon) => {
    const id = String(key || "").toLowerCase();
    if (!id || seen[id] || !finiteLL([lat, lon])) return;
    seen[id] = 1;
    out.push({ key: key, name: name || id.slice(0, 8), lat: Number(lat), lon: Number(lon) });
  };
  (nodes || []).forEach((n) => {
    const kind = stationKind(n[2]);
    if (kind === "repeater" || kind === "room") add(n[0], n[1], n[3], n[4]);
  });
  ((S.radio && S.radio.contacts) || []).forEach((c) => {
    if (c.type === 2 || c.type === 3) add(c.key, c.name, c.lat, c.lon);
  });
  return out;
}
function resolveTracePrefixes(prefs) {
  const radio = (S && S.radio) || {};
  let at = radio.hasLoc && finiteLL([radio.lat, radio.lon]) ? [Number(radio.lat), Number(radio.lon)]
    : (S && S.center && finiteLL(S.center) ? [Number(S.center[0]), Number(S.center[1])] : null);
  const known = traceCandidates();
  return (prefs || []).map((pref) => {
    const p = String(pref || "").toLowerCase();
    const miss = { pref: p, label: "?? " + p, dash: true, key: "", lat: null, lon: null };
    if (!at || !p) return miss;
    const hits = known.filter((n) => String(n.key).toLowerCase().indexOf(p) === 0 && miles(at, [n.lat, n.lon]) <= HOP_MI);
    if (hits.length !== 1) return miss;
    at = [hits[0].lat, hits[0].lon];
    return { pref: p, label: hits[0].name || p, dash: false, key: hits[0].key, lat: hits[0].lat, lon: hits[0].lon };
  });
}
function parseTracePaste(text, overrideBytes) {
  const raw = String(text || "").split(/[\s,]+/).map((s) => s.trim().toLowerCase()).filter(Boolean);
  if (!raw.length) return { hops: [], bytes: overrideBytes || 0, error: "" };
  let size = 0;
  for (let i = 0; i < raw.length; i++) {
    const t = raw[i];
    if (!/^[0-9a-f]+$/.test(t) || (t.length !== 2 && t.length !== 4 && t.length !== 6))
      return { hops: [], bytes: 0, error: "Each hop is 2, 4, or 6 hex characters (" + t + ")" };
    const b = t.length / 2;
    if (!size) size = b;
    else if (b !== size) return { hops: [], bytes: 0, error: "Mixed hash sizes. Use all 1-byte, all 2-byte, or all 3-byte." };
  }
  const force = Number(overrideBytes) || 0;
  if (force && force !== size)
    return { hops: [], bytes: size, error: "That paste is " + size + "-byte, but " + force + "-byte is selected." };
  return { hops: resolveTracePrefixes(raw), bytes: size, error: "" };
}
function resolveHopWalk(prefixes) {
  const radio = (S && S.radio) || {};
  let at = radio.hasLoc ? [Number(radio.lat), Number(radio.lon)] : ((S && S.center) || null);
  const nodes = ((radio.contacts) || []).filter((c) => c.hasLoc && c.key);
  return (prefixes || []).map((pref) => {
    const p = String(pref || "").toLowerCase();
    if (!at || !p) return { pref: p, label: p || "??", dash: true };
    const hits = nodes.filter((n) => String(n.key).toLowerCase().indexOf(p) === 0 && miles(at, [Number(n.lat), Number(n.lon)]) <= HOP_MI);
    if (hits.length === 1) {
      at = [Number(hits[0].lat), Number(hits[0].lon)];
      return { pref: p, label: hits[0].name || p, key: hits[0].key, at: at.slice(), dash: false };
    }
    if (hits.length > 1) return { pref: p, label: "?? (ambiguous)", dash: true };
    return { pref: p, label: p, dash: true };
  });
}
function repeaters() {
  return ((S && S.radio && S.radio.contacts) || []).filter((c) => c.type === 2 || c.type === 3);
}
function startTraceMap() {
  tracePick = { hops: [] };
  show("map");
  paintTracePick();
  drawNodes();
}
function cardPicking() {
  return !!(mapTrace && mapTrace.open && mapTrace.mode === "pick");
}
function cardAuto() {
  return !!(mapTrace && mapTrace.open && mapTrace.mode === "auto" && mapTrace.auto);
}
function autoBusy() {
  return cardAuto() && mapTrace.auto.phase === "run";
}
function traceNumsFor(key) {
  const k = String(key || "").toLowerCase();
  const nums = [];
  if (cardAuto()) {
    if (mapTrace.auto && mapTrace.auto.phase !== "pick") {
      (mapTrace.marks || []).forEach((mark, i) => {
        if (String(mark || "").toLowerCase() === k) nums.push(i + 1);
      });
    }
    return nums;
  }
  if (cardPicking() || (tracePick && tracePick.hops && tracePick.hops.length)) {
    ((tracePick && tracePick.hops) || []).forEach((h, i) => {
      if (String(h.key || "").toLowerCase() === k) nums.push(i + 1);
    });
    return nums;
  }
  if (!(mapTrace && mapTrace.open) || mapTrace.mode === "pick") return nums;
  if (mapTrace.marks && mapTrace.marks.length) {
    mapTrace.marks.forEach((key, i) => {
      if (String(key || "").toLowerCase() === k) nums.push(i + 1);
    });
    return nums;
  }
  const t = (S && S.radio && S.radio.trace) || {};
  const route = (t.route && t.route.length) ? t.route : (mapTrace.hops || []);
  const turn = (t.route && t.route.length) ? Math.max(0, Number(t.turnAt) || 0) : Math.max(0, route.length - 1);
  const outN = Math.min(route.length, turn + 1);
  for (let i = 0; i < outN; i++) {
    const pref = String(route[i] || "").toLowerCase();
    if (prefixMatch(k, pref)) nums.push(i + 1);
  }
  return nums;
}
function stampBadge(icon, label) {
  const open = icon.indexOf(">");
  const close = icon.lastIndexOf("</span>");
  if (open < 0 || close < 0) return icon;
  const head = icon.slice(0, open).replace("node-badge", "node-badge trace-on");
  return head + "><b class='trace-hopnum' data-n='1'>" + esc(label) + "</b></span>";
}
function autoEndLabel(key) {
  const au = mapTrace && mapTrace.auto;
  if (!cardAuto() || !au || (au.phase !== "pick" && au.phase !== "run")) return "";
  const k = String(key || "").toLowerCase();
  if ((au.confirmed || []).some((h) => String(h.key || "").toLowerCase() === k)) return "";
  if (au.a && String(au.a.key).toLowerCase() === k) return "A";
  if (au.b && String(au.b.key).toLowerCase() === k) return "B";
  return "";
}
function traceMarkIcon(icon, key) {
  const endLab = autoEndLabel(key);
  if (endLab) return stampBadge(icon, endLab);
  const picking = !!(tracePick && tracePick.hops);
  const live = !!(mapTrace && mapTrace.open);
  if (!picking && !live) return icon;
  if (isSelfKey(key)) return picking ? icon.replace("node-badge", "node-badge trace-start") : icon;
  const nums = traceNumsFor(key);
  if (!nums.length) return icon;
  const open = icon.indexOf(">");
  const close = icon.lastIndexOf("</span>");
  if (open < 0 || close < 0) return icon;
  const multi = nums.length > 1 ? " trace-multi" : "";
  const head = icon.slice(0, open).replace("node-badge", "node-badge trace-on" + multi);
  return head + "><b class='trace-hopnum' data-n='" + nums.length + "'>" + esc(nums.join(",")) + "</b></span>";
}
function mapNode(key) {
  const k = String(key || "").toLowerCase();
  const n = (nodes || []).find((x) => String(x[0] || "").toLowerCase() === k);
  if (!n) return null;
  return { key: n[0], name: n[1] || String(n[0]).slice(0, 8), role: n[2] || "", lat: Number(n[3]), lon: Number(n[4]), kind: stationKind(n[2]) };
}
function traceRunning() {
  if (!mapTrace || !mapTrace.open || mapTrace.mode === "pick") return false;
  return !!activeMapTrace().waiting;
}
function canExtendMapTrace() {
  if (!mapTrace || !mapTrace.open || mapTrace.mode === "pick" || traceRunning()) return false;
  const t = activeMapTrace();
  return !!(t.done || t.failed);
}
function copyHop(h) {
  return {
    key: String((h && h.key) || ""),
    name: (h && h.name) || "",
    prefix: String((h && h.prefix) || "").toLowerCase(),
    lat: h ? h.lat : null,
    lon: h ? h.lon : null,
    snr: h && h.snr != null && h.snr !== "" ? Number(h.snr) : null
  };
}
function restorePickedHops() {
  const saved = (mapTrace && mapTrace.picked) || [];
  if (saved.length) return saved.map(copyHop);
  const marks = (mapTrace && mapTrace.marks) || [];
  const prefs = (mapTrace && mapTrace.hops) || [];
  const n = Math.max(marks.length, prefs.length);
  const out = [];
  for (let i = 0; i < n; i++) {
    const key = String(marks[i] || "");
    const node = key ? mapNode(key) : null;
    const contact = key ? ((S.radio && S.radio.contacts) || []).find((x) => String(x.key).toLowerCase() === key.toLowerCase()) : null;
    out.push({
      key: key || (contact && contact.key) || "",
      name: (node && node.name) || (contact && contact.name) || (prefs[i] || "Hop"),
      prefix: String(prefs[i] || hopPrefix(key, mapTrace && mapTrace.bytes) || "").toLowerCase(),
      lat: node ? node.lat : (contact && contact.hasLoc ? Number(contact.lat) : null),
      lon: node ? node.lon : (contact && contact.hasLoc ? Number(contact.lon) : null)
    });
  }
  return out;
}
function sameStation(a, b) {
  const ak = String((a && a.key) || "").toLowerCase();
  const bk = String((b && b.key) || "").toLowerCase();
  if (ak && bk) return ak === bk;
  const ap = String((a && a.prefix) || "").toLowerCase();
  const bp = String((b && b.prefix) || "").toLowerCase();
  return !!ap && ap === bp;
}
function withoutStation(hops, rec) {
  const kept = [];
  let name = "";
  (hops || []).forEach((h) => {
    if (sameStation(h, rec)) { if (!name) name = h.name || rec.name || "Hop"; }
    else kept.push(h);
  });
  return name ? { hops: kept, name: name } : null;
}
function enterPick(hops, note) {
  tracePick = { hops: hops || [] };
  if (mapTrace) {
    mapTrace.mode = "pick";
    mapTrace.marks = tracePick.hops.map((h) => String(h.key || "").toLowerCase());
    mapTrace.picked = tracePick.hops.map(copyHop);
  }
  traceNote = note || "";
  if (traceNote) toast(traceNote, "");
  paintTracePick();
  if (map) drawNodes();
}
function removeTraceHopAt(i) {
  if (traceRunning()) return;
  const base = (tracePick && tracePick.hops && tracePick.hops.length) ? tracePick.hops.map(copyHop) : restorePickedHops();
  if (i < 0 || i >= base.length) return;
  const name = base[i].name || "Hop";
  base.splice(i, 1);
  enterPick(base, "Removed " + name);
}
function radioHeardKey(key) {
  const id = String(key || "").toLowerCase();
  const n = (nodes || []).find((x) => String(x[0] || "").toLowerCase() === id);
  const src = (n && n[6]) || "";
  return src === "radio" || src === "both";
}
function searchRelays() {
  const out = [];
  const seen = {};
  const put = (key, name, lat, lon) => {
    const id = String(key || "").toLowerCase();
    if (!id || seen[id] || isSelfKey(id)) return;
    if (!finiteLL([Number(lat), Number(lon)])) return;
    const node = mapNode(id);
    let kind = node ? node.kind : "";
    if (!kind) {
      const c = ((S.radio && S.radio.contacts) || []).find((x) => String(x.key).toLowerCase() === id);
      if (c && c.type === 2) kind = "repeater";
      else if (c && c.type === 3) kind = "room";
    }
    if (kind !== "repeater" && kind !== "room") return;
    seen[id] = 1;
    out.push({
      key: (node && node.key) || key,
      name: (node && node.name) || name || id.slice(0, 8),
      lat: Number(lat),
      lon: Number(lon),
      heard: radioHeardKey(id)
    });
  };
  (nodes || []).forEach((n) => put(n[0], n[1], n[3], n[4]));
  ((S.radio && S.radio.contacts) || []).forEach((c) => {
    if ((c.type !== 2 && c.type !== 3) || !c.hasLoc) return;
    put(c.key, c.name, c.lat, c.lon);
  });
  return out;
}
function searchOrigin() {
  const radio = (S && S.radio) || {};
  if (radio.hasLoc && finiteLL([Number(radio.lat), Number(radio.lon)]))
    return { at: [Number(radio.lat), Number(radio.lon)], how: "radio" };
  const area = S && S.settings && String(S.settings.area || "").trim();
  if (area && S.center && finiteLL([Number(S.center[0]), Number(S.center[1])]))
    return { at: [Number(S.center[0]), Number(S.center[1])], how: "settings" };
  return null;
}
function searchAnchor() {
  const origin = searchOrigin();
  return origin ? origin.at : radioPoint();
}
function findpathLog(text) {
  const line = String(text || "").replace(/[\r\n]+/g, " ").trim().slice(0, 1800);
  if (!line) return;
  send({ op: "findpathlog", line: line });
}
function ageShort(ts) {
  if (!ts) return "";
  const now = (S && Number(S.now)) || Date.now();
  const s = Math.max(0, Math.round((now - Number(ts)) / 1000));
  if (s < 45) return "just now";
  if (s < 5400) return Math.max(1, Math.round(s / 60)) + "m ago";
  if (s < 36 * 3600) return Math.max(1, Math.round(s / 3600)) + "h ago";
  return Math.max(1, Math.round(s / 86400)) + "d ago";
}
function linkKey(fromKey, toKey) {
  return (fromKey ? String(fromKey).toLowerCase() : "radio") + "|" + String(toKey || "").toLowerCase();
}
function relayByPrefix(prefix) {
  const p = String(prefix || "").toLowerCase();
  if (!p || p.length % 2) return null;
  const hits = searchRelays().filter((r) => prefixMatch(r.key, p));
  return hits.length === 1 ? hits[0] : null;
}
function legIsSelf(leg) {
  if (!leg) return false;
  if (leg.key && isSelfKey(leg.key)) return true;
  const name = String(leg.name || "");
  if (/your radio/i.test(name)) return true;
  const self = selfRadio();
  return !!(self && self.selfName && name && name.toLowerCase() === String(self.selfName).toLowerCase());
}
function radioFeedRows() {
  const out = [];
  for (const r of (S && S.feed) || []) {
    if (!radioRoute(r)) continue;
    if (traceClearAt > 0 && Number(r.ts) <= traceClearAt) continue;
    out.push(r);
  }
  return out;
}
function directHeardAt() {
  const map = new Map();
  const note = (key, ts) => {
    const id = String(key || "").toLowerCase();
    if (!id || isSelfKey(id)) return;
    const t = Number(ts) || 0;
    if (t > (map.get(id) || 0)) map.set(id, t);
  };
  radioFeedRows().forEach((r) => {
    const legs = r.legs || [];
    let selfAt = -1;
    for (let i = legs.length - 1; i >= 0; i--) {
      if (legIsSelf(legs[i])) { selfAt = i; break; }
    }
    if (selfAt > 0) {
      const prev = legs[selfAt - 1];
      const arrived = legs[selfAt];
      if (prev && prev.key && !prev.dash && arrived && !arrived.dash) note(prev.key, r.ts);
    }
    if (Number(r.hops) === 0 && r.sender) note(r.sender, r.ts);
  });
  (((S.radio && S.radio.discovery && S.radio.discovery.found) || [])).forEach((n) => note(n.key, n.at));
  return map;
}
function neighborLinks() {
  const g = new Map();
  const add = (a, b, ts) => {
    const ak = String(a || "").toLowerCase();
    const bk = String(b || "").toLowerCase();
    if (!ak || !bk || ak === bk || isSelfKey(bk)) return;
    if (!g.has(ak)) g.set(ak, new Map());
    const m = g.get(ak);
    const prev = m.get(bk);
    const t = Number(ts) || 0;
    if (!prev) m.set(bk, { n: 1, at: t });
    else { prev.n += 1; if (t > prev.at) prev.at = t; }
  };
  radioFeedRows().forEach((r) => {
    const legs = r.legs || [];
    for (let i = 1; i < legs.length; i++) {
      const left = legs[i - 1], right = legs[i];
      if (!left || !right || left.dash || right.dash || !left.key || !right.key) continue;
      add(left.key, right.key, r.ts);
      add(right.key, left.key, r.ts);
    }
  });
  const remote = (S.radio && S.radio.remote) || {};
  const now = (S && Number(S.now)) || Date.now();
  Object.keys(remote).forEach((prefix) => {
    const owner = relayByPrefix(prefix);
    if (!owner) return;
    ((remote[prefix] && remote[prefix].neigh) || []).forEach((nb) => {
      const other = relayByPrefix(nb.prefix);
      if (!other) return;
      const ts = now - (Number(nb.ago) || 0) * 1000;
      add(owner.key, other.key, ts);
      add(other.key, owner.key, ts);
    });
  });
  return g;
}
function radioHeardAt(id, direct) {
  let best = (direct && direct.get(id)) || 0;
  const n = (nodes || []).find((x) => String(x[0] || "").toLowerCase() === id);
  if (n && (n[6] === "radio" || n[6] === "both")) best = Math.max(best, Number(n[5]) || 0);
  return best;
}
function geoCostKm(linkKm, restKm) {
  return restKm + (linkKm * linkKm) / 20;
}
function candPhrase(row, first) {
  if (row.kind === "neighbor") {
    const age = ageShort(row.heardAt);
    return "neighbor" + (age ? " " + age : "") + (row.linkN > 1 ? " x" + row.linkN : "");
  }
  if (row.kind === "heard") {
    const age = ageShort(row.heardAt);
    return "heard" + (age ? " " + age : "");
  }
  return first ? "geo (not heard directly)" : "geo";
}
function candJournal(rows, first) {
  const shown = rows.slice(0, 12).map((r) => r.name + " " + String(r.key).toLowerCase().slice(0, 4) + " " + r.dist.toFixed(1) + "km " + candPhrase(r, first));
  return shown.join("; ") + (rows.length > shown.length ? "; … +" + (rows.length - shown.length) : "");
}
function candCard(rows, first) {
  if (!rows.length) return "";
  const shown = rows.slice(0, 5).map((r) => r.name + " " + String(r.key).toLowerCase().slice(0, 4) + " " + r.dist.toFixed(1) + " km " + candPhrase(r, first));
  return "Candidates: " + shown.join("; ") + (rows.length > shown.length ? "; …" : "");
}
function rankHops(fromKey, fromLL, target, route) {
  if (!fromLL || !target || !finiteLL([Number(target.lat), Number(target.lon)])) return [];
  const used = {};
  (route || []).forEach((h) => { used[String(h.key || "").toLowerCase()] = 1; });
  const failed = (mapTrace && mapTrace.auto && mapTrace.auto.failed) || {};
  const fromId = fromKey ? String(fromKey).toLowerCase() : "";
  const targetId = String(target.key || "").toLowerCase();
  const targetLL = [Number(target.lat), Number(target.lon)];
  const fromDist = hopKm(fromLL, targetLL);
  const direct = directHeardAt();
  const first = !route || !route.length;
  const relays = searchRelays();
  const take = (r, extra) => {
    const id = String(r.key).toLowerCase();
    if (used[id] || failed[linkKey(fromId, id)]) return null;
    if (miles(fromLL, [r.lat, r.lon]) > HOP_MI) return null;
    const link = hopKm(fromLL, [r.lat, r.lon]);
    if (link < 0.05) return null;
    const rest = hopKm([r.lat, r.lon], targetLL);
    return Object.assign({
      key: r.key, name: r.name, lat: r.lat, lon: r.lon,
      prefix: hopPrefix(r.key, (mapTrace && mapTrace.bytes) || hopBytes()),
      dist: link, rest: rest, progress: fromDist - rest,
      isTarget: id === targetId && first && extra.kind === "heard"
    }, extra);
  };
  if (first) {
    const heard = [];
    relays.forEach((r) => {
      const at = direct.get(String(r.key).toLowerCase());
      if (!at) return;
      const row = take(r, { kind: "heard", heardAt: at, linkN: 0 });
      if (row) heard.push(row);
    });
    heard.sort((a, b) => {
      if (a.isTarget !== b.isTarget) return a.isTarget ? -1 : 1;
      if (b.heardAt !== a.heardAt) return b.heardAt - a.heardAt;
      if (a.dist !== b.dist) return a.dist - b.dist;
      return b.progress - a.progress;
    });
    const have = {};
    heard.forEach((h) => { have[String(h.key).toLowerCase()] = 1; });
    const geo = [];
    relays.forEach((r) => {
      if (have[String(r.key).toLowerCase()]) return;
      const row = take(r, { kind: "geo", heardAt: radioHeardAt(String(r.key).toLowerCase(), direct), linkN: 0 });
      if (row) geo.push(row);
    });
    geo.sort((a, b) => a.dist - b.dist || String(a.name).localeCompare(String(b.name)));
    return heard.concat(geo.slice(0, 3));
  }
  const links = neighborLinks().get(fromId) || new Map();
  const neigh = [];
  links.forEach((info, id) => {
    const r = relays.find((x) => String(x.key).toLowerCase() === id);
    if (!r) return;
    const row = take(r, { kind: "neighbor", heardAt: info.at, linkN: info.n });
    if (row) neigh.push(row);
  });
  neigh.sort((a, b) => {
    if (b.linkN !== a.linkN) return b.linkN - a.linkN;
    if (b.heardAt !== a.heardAt) return b.heardAt - a.heardAt;
    return b.progress - a.progress;
  });
  const have = {};
  neigh.forEach((h) => { have[String(h.key).toLowerCase()] = 1; });
  const geo = [];
  relays.forEach((r) => {
    const id = String(r.key).toLowerCase();
    if (have[id]) return;
    const row = take(r, { kind: "geo", heardAt: radioHeardAt(id, direct), linkN: 0 });
    if (!row) return;
    row.cost = geoCostKm(row.dist, row.rest);
    geo.push(row);
  });
  geo.sort((a, b) => {
    if (a.cost !== b.cost) return a.cost - b.cost;
    if ((b.heardAt || 0) !== (a.heardAt || 0)) return (b.heardAt || 0) - (a.heardAt || 0);
    return a.dist - b.dist;
  });
  return neigh.concat(geo.slice(0, 3));
}
function startAutoPath() {
  if (traceRunning() || autoBusy()) return;
  stopAutoTimer();
  const bytes = (mapTrace && mapTrace.bytes) || hopBytes();
  const mirror = !mapTrace || mapTrace.mirror !== false;
  tracePick = null;
  traceNote = "";
  mapTrace = {
    open: true, mode: "auto", hops: [], marks: [], picked: [], bytes: bytes, mirror: mirror, sentAt: 0,
    auto: {
      a: null, b: null, phase: "pick", timer: 0, stopped: false, goal: "a",
      confirmed: [], snrs: [], best: [], winner: null, stack: [], trying: null, tryingFrom: "",
      tests: 0, max: 25, log: [], step: "", token: "", failed: {}, candsLine: ""
    }
  };
  hideTraceBar();
  paintMapTrace();
  if (map) drawNodes();
}
function stopAutoTimer() {
  const au = mapTrace && mapTrace.auto;
  if (au && au.timer) {
    clearTimeout(au.timer);
    au.timer = 0;
  }
}
function onAutoMarker(key) {
  if (!cardAuto() || autoBusy()) return;
  if (isSelfKey(key)) return;
  const node = mapNode(key);
  const contact = ((S.radio && S.radio.contacts) || []).find((x) => String(x.key).toLowerCase() === String(key).toLowerCase());
  const kind = node ? node.kind : (contact ? stationKind(["", "companion", "repeater", "room", "sensor"][contact.type] || "") : "unknown");
  if (kind !== "repeater" && kind !== "room") {
    toast("Only repeaters and room servers can relay a trace", "");
    return;
  }
  const rec = {
    key: (node && node.key) || contact.key,
    name: (node && node.name) || (contact && contact.name) || "Node",
    prefix: hopPrefix((node && node.key) || contact.key, mapTrace.bytes),
    lat: node ? node.lat : Number(contact.lat),
    lon: node ? node.lon : Number(contact.lon)
  };
  const au = mapTrace.auto;
  if (!au.a || sameStation(au.a, rec)) {
    if (au.a && sameStation(au.a, rec)) { au.a = null; au.b = null; }
    else au.a = rec;
    if (!au.a) au.b = null;
  } else if (!au.b || sameStation(au.b, rec)) {
    if (au.b && sameStation(au.b, rec)) au.b = null;
    else au.b = rec;
  } else au.b = rec;
  paintMapTrace();
  if (map) drawNodes();
}
function searchFromLL() {
  const au = mapTrace.auto;
  const last = au.confirmed[au.confirmed.length - 1];
  if (last && finiteLL([Number(last.lat), Number(last.lon)])) return [Number(last.lat), Number(last.lon)];
  const origin = searchOrigin();
  return origin ? origin.at : null;
}
function searchTarget() {
  const au = mapTrace.auto;
  return au.goal === "b" ? au.b : au.a;
}
function rememberBest() {
  const au = mapTrace.auto;
  if (au.confirmed.length >= (au.best || []).length) au.best = au.confirmed.map(copyHop);
}
function endSearch(msg, route) {
  const au = mapTrace.auto;
  au.phase = "done";
  au.trying = null;
  au.step = msg;
  au.stopped = msg === "Search cancelled" ? true : au.stopped;
  stopAutoTimer();
  au.winner = route && route.length ? route.map(copyHop) : null;
  mapTrace.picked = (au.winner || []).map(copyHop);
  mapTrace.marks = (au.winner || []).map((h) => String(h.key || "").toLowerCase());
}
function popSearchHop() {
  const au = mapTrace.auto;
  if (!au.confirmed.length) return false;
  au.confirmed.pop();
  au.snrs.pop();
  au.stack = au.stack.filter((f) => f.depth <= au.confirmed.length);
  return true;
}
function launchSearchTest(cand) {
  const au = mapTrace.auto;
  const trial = au.confirmed.concat([copyHop(cand)]);
  au.trying = copyHop(cand);
  au.tryingFrom = au.confirmed.length ? au.confirmed[au.confirmed.length - 1].key : "";
  au.tests++;
  au.step = "Testing " + cand.name + " as hop " + trial.length + "…";
  findpathLog("hop" + trial.length + " testing " + cand.name + " " + String(cand.key).toLowerCase().slice(0, 4));
  const base = "Test " + au.tests + ": You → " + trial.map((h) => h.name).join(" → ");
  au.log.push({ base: base, text: base + " … Tracing…", status: "tracing" });
  tracePick = { hops: trial.map(copyHop) };
  runTrace(trial.map((h) => h.prefix), { fromMap: true, bytes: mapTrace.bytes, mirror: mapTrace.mirror !== false, keepAuto: true });
  if (mapTrace && mapTrace.auto === au) {
    mapTrace.marks = au.confirmed.map((h) => String(h.key || "").toLowerCase());
    mapTrace.picked = trial.map(copyHop);
    paintMapTrace();
    if (map) drawNodes();
  }
}
function nextSearch() {
  const au = mapTrace && mapTrace.auto;
  if (!au || au.phase !== "run" || au.stopped) return;
  let guard = 0;
  while (au.phase === "run" && guard++ < 40) {
    au.goal = (au.a && au.confirmed.some((h) => sameStation(h, au.a))) ? "b" : "a";
    if (au.tests >= au.max) {
      endSearch("No path found", au.best.length ? au.best : au.confirmed);
      paintMapTrace();
      if (map) drawNodes();
      return;
    }
    if (au.confirmed.length >= maxHopsFor(mapTrace.bytes)) {
      if (!popSearchHop()) {
        endSearch("No path found", au.best);
        paintMapTrace();
        return;
      }
      continue;
    }
    let frame = au.stack[au.stack.length - 1];
    if (!frame || frame.depth !== au.confirmed.length) {
      const target = searchTarget();
      const from = searchFromLL();
      const fromKey = au.confirmed.length ? au.confirmed[au.confirmed.length - 1].key : "";
      const hopN = au.confirmed.length + 1;
      const opts = rankHops(fromKey, from, target, au.confirmed);
      const first = !au.confirmed.length;
      if (!opts.length) {
        findpathLog("hop" + hopN + " candidates: none");
        au.candsLine = "";
        if (!popSearchHop()) {
          endSearch("No path found", au.best.length ? au.best : au.confirmed);
          paintMapTrace();
          if (map) drawNodes();
          return;
        }
        continue;
      }
      findpathLog("hop" + hopN + " candidates: " + candJournal(opts, first));
      au.candsLine = candCard(opts, first);
      frame = { depth: au.confirmed.length, opts: opts, i: 0 };
      au.stack.push(frame);
    }
    if (frame.i >= frame.opts.length) {
      au.stack.pop();
      if (!popSearchHop()) {
        endSearch("No path found", au.best.length ? au.best : au.confirmed);
        paintMapTrace();
        if (map) drawNodes();
        return;
      }
      continue;
    }
    launchSearchTest(frame.opts[frame.i++]);
    return;
  }
}
function pauseSearch() {
  const au = mapTrace && mapTrace.auto;
  if (!au || au.phase !== "run" || au.stopped) return;
  au.timer = setTimeout(() => {
    if (!mapTrace || mapTrace.auto !== au) return;
    au.timer = 0;
    if (au.phase !== "run" || au.stopped) return;
    nextSearch();
  }, 2000);
}
function runAuto() {
  const au = mapTrace && mapTrace.auto;
  if (!au || au.phase === "run" || !au.a || !au.b) return;
  const origin = searchOrigin();
  if (!origin) {
    au.step = "No position for this radio. Set it under Settings → This radio, or set the area.";
    findpathLog("no origin position");
    paintMapTrace();
    return;
  }
  au.phase = "run";
  au.stopped = false;
  au.goal = "a";
  au.confirmed = [];
  au.snrs = [];
  au.best = [];
  au.winner = null;
  au.stack = [];
  au.trying = null;
  au.tryingFrom = "";
  au.tests = 0;
  au.log = [];
  au.token = "";
  au.failed = {};
  au.candsLine = "";
  au.step = "Reaching " + au.a.name + "…";
  findpathLog("origin " + origin.at[0].toFixed(5) + "," + origin.at[1].toFixed(5) + " (" + origin.how + ")");
  if (pathView) exitPathView(false);
  if (map) drawStreaks();
  nextSearch();
}
function stopAuto() {
  const au = mapTrace && mapTrace.auto;
  if (!au || au.phase !== "run") return;
  au.stopped = true;
  stopAutoTimer();
  const open = au.log[au.log.length - 1];
  if (open && open.status === "tracing") open.text = open.base + " … Cancelled";
  au.trying = null;
  endSearch("Search cancelled", au.confirmed.map(copyHop));
  paintMapTrace();
  if (map) drawNodes();
}
function useAutoRoute() {
  const au = mapTrace && mapTrace.auto;
  const hops = au && au.winner;
  if (!hops || !hops.length) return;
  stopAutoTimer();
  mapTrace.mode = "pick";
  mapTrace.auto = null;
  mapTrace.marks = hops.map((h) => String(h.key || "").toLowerCase());
  mapTrace.picked = hops.map(copyHop);
  tracePick = { hops: hops.map(copyHop) };
  traceNote = "";
  paintMapTrace();
  if (map) { drawNodes(); drawStreaks(); }
}
function settleAuto() {
  const au = mapTrace && mapTrace.auto;
  if (!au || au.phase !== "run" || au.timer || !au.trying) return;
  const t = activeMapTrace();
  if (!t || t.waiting || !(t.done || t.failed)) return;
  const trial = au.confirmed.concat([au.trying]);
  const turn = Math.max(0, Number(t.turnAt) || 0);
  const out = (t.route || []).slice(0, Math.min((t.route || []).length, turn + 1));
  if (out.length !== trial.length) return;
  for (let i = 0; i < trial.length; i++) {
    if (String(out[i] || "").toLowerCase() !== String(trial[i].prefix || "").toLowerCase()) return;
  }
  const token = String(t.started || 0) + ":" + String(t.finished || 0) + ":" + (t.failed ? 1 : 0) + ":" + (t.done ? 1 : 0);
  if (token === au.token) return;
  au.token = token;
  const need = au.confirmed.length + 1;
  const heard = Math.max((t.snrs || []).length, Number(t.heardHops) || 0);
  const row = au.log[au.log.length - 1];
  const cand = au.trying;
  au.trying = null;
  if (t.done && !t.failed && heard >= need) {
    const snr = (t.snrs || [])[need - 1];
    const kept = copyHop(cand);
    kept.snr = snr != null ? Number(snr) : null;
    au.confirmed.push(kept);
    au.snrs.push(kept.snr);
    rememberBest();
    if (row) row.text = row.base + " … Worked" + (kept.snr != null ? " " + kept.snr.toFixed(1) + " dB" : "");
    if (sameStation(kept, au.b)) {
      endSearch("Found a path", au.confirmed);
      return;
    }
  } else {
    if (!au.failed) au.failed = {};
    au.failed[linkKey(au.tryingFrom, cand.key)] = 1;
    if (row) row.text = row.base + " … Failed (no reply)";
  }
  if (au.stopped) {
    endSearch("Search cancelled", au.confirmed);
    return;
  }
  pauseSearch();
}
function onTraceMarker(key) {
  if (cardAuto()) {
    onAutoMarker(key);
    return;
  }
  const extending = !tracePick && canExtendMapTrace();
  if (!tracePick && !extending) return;
  if (isSelfKey(key)) return;
  const node = mapNode(key);
  const contact = ((S.radio && S.radio.contacts) || []).find((x) => String(x.key).toLowerCase() === String(key).toLowerCase());
  const kind = node ? node.kind : (contact ? stationKind(["", "companion", "repeater", "room", "sensor"][contact.type] || "") : "unknown");
  const name = (node && node.name) || (contact && contact.name) || "Node";
  if (kind !== "repeater" && kind !== "room") {
    if (!tracePick) return;
    traceNote = "Only repeaters and room servers can relay a trace";
    toast(traceNote, "");
    paintTracePick();
    return;
  }
  const bytes = (mapTrace && mapTrace.open && mapTrace.bytes) || hopBytes();
  const rec = {
    key: (node && node.key) || contact.key,
    name: name,
    prefix: hopPrefix((node && node.key) || contact.key, bytes),
    lat: node ? node.lat : Number(contact.lat),
    lon: node ? node.lon : Number(contact.lon)
  };
  const base = extending ? restorePickedHops() : (tracePick.hops || []);
  const dropped = withoutStation(base, rec);
  if (dropped) {
    enterPick(dropped.hops, "Removed " + dropped.name);
    return;
  }
  if (extending) {
    tracePick = { hops: base.map(copyHop) };
    mapTrace.mode = "pick";
  }
  tracePick.hops.push(rec);
  traceNote = "Added " + rec.name + " as hop " + tracePick.hops.length;
  toast(traceNote, "");
  paintTracePick();
  drawNodes();
}
let mapTrace = null;
function traceBytesOf(t) {
  const hop = (t && t.route && t.route.find((h) => h)) || (mapTrace && mapTrace.hops && mapTrace.hops[0]) || "";
  const n = Math.round(String(hop).length / 2);
  if (n === 1 || n === 2 || n === 3) return n;
  const saved = mapTrace && Number(mapTrace.bytes);
  if (saved === 1 || saved === 2 || saved === 3) return saved;
  return hopBytes();
}
function traceWaitSec(t) {
  const ms = t && t.finished && t.started ? Math.max(0, Number(t.finished) - Number(t.started)) : 20000;
  return Math.max(1, Math.round(ms / 1000));
}
function activeMapTrace() {
  const t = (S && S.radio && S.radio.trace) || {};
  if (!mapTrace) return t;
  const started = Number(t.started) || 0;
  if (t.waiting || (started && mapTrace.sentAt && started + 1500 >= mapTrace.sentAt)) return t;
  return { waiting: true, route: (mapTrace.hops || []).slice(), turnAt: Math.max(0, (mapTrace.hops || []).length - 1), snrs: [], heardHops: 0, started: mapTrace.sentAt };
}
function runTrace(hops, opts) {
  const opt = opts || {};
  const list = (hops || []).map((h) => String(h).trim().toLowerCase()).filter(Boolean);
  if (!list.length) { toast("Add at least one repeater", ""); return; }
  let bytes = Number(opt.bytes) || (list[0].length / 2);
  if (bytes !== 1 && bytes !== 2 && bytes !== 3) { toast("Hash size must be 1, 2, or 3 bytes", ""); return; }
  for (const h of list) {
    if (!/^[0-9a-f]+$/.test(h) || h.length !== bytes * 2) {
      toast("Each hop must be " + bytes + " bytes of hex", h);
      return;
    }
  }
  const mirror = opt.mirror !== false;
  send({ op: "tracepath", hops: list, bytes: bytes, mirror: mirror });
  const picked = tracePick && tracePick.hops && tracePick.hops.length ? tracePick.hops : null;
  const marks = picked ? picked.map((h) => String(h.key || "").toLowerCase()) : ((mapTrace && mapTrace.marks) || []);
  const pickedRecs = picked ? picked.map(copyHop) : ((mapTrace && mapTrace.picked) || []).map(copyHop);
  const keepAuto = !!(opt.keepAuto && mapTrace && mapTrace.auto);
  const auto = keepAuto ? mapTrace.auto : null;
  tracePick = null;
  if (pathView && pathView.kind === "Trace") exitPathView(false);
  if (opt.fromMap) {
    mapTrace = { open: true, mode: keepAuto ? "auto" : undefined, hops: list.slice(), bytes: bytes, mirror: mirror, marks: marks, picked: pickedRecs, auto: auto, sentAt: Number(S && S.now) || Date.now() };
    paintTracePick();
    if (screen !== "map") show("map");
    else paintMapTrace();
    return;
  }
  show("tools");
}
function traceMotion() {
  const t = activeMapTrace();
  if (mapTrace && mapTrace.mode === "auto" && mapTrace.auto) {
    const au = mapTrace.auto;
    const anchor = searchAnchor();
    if (!anchor) return null;
    const hops = (au.confirmed || []).concat(au.phase === "run" && au.trying ? [au.trying] : []);
    const pts = [anchor];
    hops.forEach((h) => { if (finiteLL([Number(h.lat), Number(h.lon)])) pts.push([Number(h.lat), Number(h.lon)]); });
    if (pts.length < 2) return null;
    return { pts: pts, limit: pts.length - 1, waiting: au.phase === "run" && !!au.trying };
  }
  const you = radioPoint();
  if (!you) return null;
  const route = (t.route && t.route.length) ? t.route : ((mapTrace && mapTrace.hops) || []);
  if (!route.length) return null;
  const turn = (t.route && t.route.length) ? Math.max(0, Number(t.turnAt) || 0) : Math.max(0, route.length - 1);
  const out = route.slice(0, Math.min(route.length, turn + 1));
  const resolved = resolveOrdered(out, false);
  const pts = [you];
  resolved.forEach((h) => { if (h.at && !h.dash) pts.push(h.at.slice()); });
  const mirrored = mapTrace && mapTrace.mirror !== false && (t.route || []).length > out.length;
  if (mirrored && pts.length > 1) {
    for (let i = pts.length - 2; i >= 0; i--) pts.push(pts[i].slice());
  }
  if (pts.length < 2) return null;
  const reported = Math.max((t.snrs || []).length, Number(t.heardHops) || 0);
  const limit = Math.min(pts.length - 1, Math.max(1, reported + 1));
  return { pts: pts, limit: limit, waiting: !!t.waiting };
}
function syncTraceDot() {
  const motion = mapTrace && mapTrace.open && !pathView ? traceMotion() : null;
  if (!motion || !motion.waiting) {
    stopTraceDot();
    return;
  }
  if (!traceDot) traceDot = { t0: performance.now() };
  traceDot.pts = motion.pts;
  traceDot.limit = motion.limit;
  ensureFx();
  kickFx();
}
function clearTraceLayers() {
  stopTraceDot();
  if (window.traceLive && map) {
    map.removeLayer(window.traceLive);
    window.traceLive = null;
  }
  if (window.tracePreview && map) {
    map.removeLayer(window.tracePreview);
    window.tracePreview = null;
  }
}
function hideTraceBar() {
  const bar = document.getElementById("tracepick");
  if (bar) bar.remove();
}
function closeMapTrace() {
  stopAutoTimer();
  clearTraceLayers();
  mapTrace = null;
  tracePick = null;
  traceNote = "";
  const el = document.getElementById("tracecard");
  if (el) el.remove();
  hideTraceBar();
  if (map) { drawNodes(); drawStreaks(); }
}
function clearMapTrace() {
  stopAutoTimer();
  const bytes = (mapTrace && mapTrace.bytes) || hopBytes();
  const mirror = !mapTrace || mapTrace.mirror !== false;
  clearTraceLayers();
  traceNote = "";
  tracePick = { hops: [] };
  mapTrace = { open: true, mode: "pick", hops: [], marks: [], bytes: bytes, mirror: mirror, sentAt: 0 };
  hideTraceBar();
  if (screen !== "map") show("map");
  paintMapTrace();
  if (map) { drawNodes(); drawStreaks(); }
}
function traceHopHeard(t, i) {
  const snrs = (t && t.snrs) || [];
  return snrs[i] != null || i < (Number(t && t.heardHops) || 0);
}
function traceHopNote(t, h, i) {
  const pref = h && h.pref ? " · " + h.pref : "";
  if (traceHopHeard(t, i)) return { text: "Repeated the packet" + pref, miss: false };
  if (t && t.waiting) return { text: "Waiting…" + pref, miss: true };
  return { text: "Not heard" + pref, miss: true };
}
function paintMapTracePath(t) {
  if (window.traceLive && map) { map.removeLayer(window.traceLive); window.traceLive = null; }
  if (!map || !mapTrace || !mapTrace.open || pathView) return;
  const route = (t && t.route) || [];
  const turn = Math.max(0, Number(t && t.turnAt) || 0);
  const outN = Math.min(route.length, turn + 1);
  const reported = Math.max(((t && t.snrs) || []).length, Number(t && t.heardHops) || 0);
  const heard = t && t.done && !t.failed ? outN : Math.min(outN, reported);
  const drawN = t && t.waiting ? outN : heard;
  if (drawN < 1) return;
  const resolved = resolveOrdered(route.slice(0, drawN), false);
  const you = radioPoint();
  if (!you) return;
  const group = L.layerGroup();
  let prev = you;
  let gap = false;
  resolved.forEach((h) => {
    if (h.at && !h.dash) {
      L.polyline([prev, h.at], {
        color: "#ffb020", weight: gap ? 1.5 : 2.5, opacity: gap ? 0.55 : 0.85,
        dashArray: gap ? "5 6" : null, interactive: false
      }).addTo(group);
      prev = h.at;
      gap = false;
    } else gap = true;
  });
  group.addTo(map);
  window.traceLive = group;
}
function hopChipHtml(hops) {
  return (hops || []).map((h, i) => "<span class='hop-chip'><b>" + (i + 1) + ".</b> " + esc(h.name) +
    "<button type='button' data-rm='" + i + "' aria-label='Remove " + esc(h.name) + "'>×</button></span>").join("<span class='hop-arrow'>→</span>");
}
function paintSearchRoute(confirmed, trying) {
  if (window.traceLive && map) { map.removeLayer(window.traceLive); window.traceLive = null; }
  const you = searchAnchor();
  if (!map || !you) return;
  const group = L.layerGroup();
  let prev = you;
  (confirmed || []).forEach((h) => {
    if (!finiteLL([Number(h.lat), Number(h.lon)])) return;
    const at = [Number(h.lat), Number(h.lon)];
    L.polyline([prev, at], { color: "#ffb020", weight: 3, opacity: 0.92, interactive: false }).addTo(group);
    prev = at;
  });
  if (trying && finiteLL([Number(trying.lat), Number(trying.lon)])) {
    L.polyline([prev, [Number(trying.lat), Number(trying.lon)]], {
      color: "#ffb020", weight: 2.5, opacity: 0.8, dashArray: "7 6", interactive: false
    }).addTo(group);
  }
  if (!group.getLayers().length) return;
  group.addTo(map);
  window.traceLive = group;
}
function paintKnownRoute(hops) {
  if (window.traceLive && map) { map.removeLayer(window.traceLive); window.traceLive = null; }
  const you = radioPoint();
  if (!map || !you) return;
  const group = L.layerGroup();
  let prev = you;
  (hops || []).forEach((h) => {
    if (!finiteLL([Number(h.lat), Number(h.lon)])) return;
    if (miles(prev, [Number(h.lat), Number(h.lon)]) > HOP_MI) return;
    L.polyline([prev, [Number(h.lat), Number(h.lon)]], {
      color: "#ffb020", weight: 2.5, opacity: 0.85, interactive: false
    }).addTo(group);
    prev = [Number(h.lat), Number(h.lon)];
  });
  if (!group.getLayers().length) return;
  group.addTo(map);
  window.traceLive = group;
}
function paintPickLine(hops) {
  if (window.tracePreview && map) { map.removeLayer(window.tracePreview); window.tracePreview = null; }
  if (!map) return;
  const self = selfRadio();
  const pts = [];
  if (self && self.hasLoc && finiteLL([self.lat, self.lon])) pts.push([Number(self.lat), Number(self.lon)]);
  else if (S && S.center && finiteLL(S.center)) pts.push([Number(S.center[0]), Number(S.center[1])]);
  (hops || []).forEach((h) => { if (finiteLL([h.lat, h.lon])) pts.push([Number(h.lat), Number(h.lon)]); });
  if (pts.length < 2) return;
  if (!map.getPane("tracepick")) {
    const pane = map.createPane("tracepick");
    pane.style.zIndex = "630";
    pane.style.pointerEvents = "none";
  }
  window.tracePreview = L.polyline(pts, { color: "#e6b15a", weight: 4, pane: "tracepick", interactive: false }).addTo(map);
}
function ensureTraceCard() {
  const wrap = document.getElementById("mapwrap");
  if (!wrap) return null;
  let el = document.getElementById("tracecard");
  if (el) return el;
  el = document.createElement("div");
  el.id = "tracecard";
  el.className = "trace-card card";
  wrap.appendChild(el);
  ["pointerdown", "mousedown", "click", "dblclick", "wheel", "touchstart"].forEach((name) => {
    el.addEventListener(name, (ev) => ev.stopPropagation());
  });
    el.addEventListener("click", (ev) => {
    const hopX = ev.target.closest && ev.target.closest("[data-rmhop]");
    if (hopX) {
      removeTraceHopAt(Number(hopX.dataset.rmhop));
      return;
    }
    const rm = ev.target.closest && ev.target.closest("[data-rm]");
    if (rm && cardPicking() && tracePick) {
      tracePick.hops.splice(Number(rm.dataset.rm), 1);
      traceNote = "";
      paintMapTrace();
      if (map) drawNodes();
      return;
    }
    const b = ev.target.closest && ev.target.closest("button");
    if (!b || b.disabled) return;
    if (b.id === "tracecardx") closeMapTrace();
    else if (b.id === "tracecardclear") clearMapTrace();
    else if (b.id === "tracerunagain" && mapTrace) runTrace(mapTrace.hops, { fromMap: true, bytes: mapTrace.bytes, mirror: mapTrace.mirror });
    else if (b.id === "traceopentools") show("tools");
    else if (b.id === "cardundo" && tracePick) {
      tracePick.hops.pop();
      traceNote = "";
      paintMapTrace();
      if (map) drawNodes();
    }     else if (b.id === "cardrun" && tracePick && tracePick.hops.length) {
      runTrace(tracePick.hops.map((h) => h.prefix), { fromMap: true, bytes: (mapTrace && mapTrace.bytes) || hopBytes(), mirror: !mapTrace || mapTrace.mirror !== false });
    } else if (b.id === "autofind") startAutoPath();
    else if (b.id === "autorun") runAuto();
    else if (b.id === "autostop") stopAuto();
    else if (b.id === "autouse") useAutoRoute();
  });
  return el;
}
function candState(c) {
  if (!c) return "Waiting";
  if (c.status === "tracing") return "<span class='spin'></span> Tracing…";
  if (c.status === "worked") {
    const sn = (c.snrs || []).filter((x) => x != null && x !== "").map((x) => Number(x).toFixed(1));
    return "Worked" + (sn.length ? " · " + sn.join(", ") + " dB" : "");
  }
  if (c.status === "failed") return "Failed at hop " + (c.failAt || 1);
  return "Waiting";
}
function paintAutoCard(el) {
  const au = mapTrace.auto;
  const sig = ["auto", au.phase, au.step, au.candsLine || "", au.tests, (au.log || []).map((l) => l.text).join("~"),
    au.a && au.a.key, au.b && au.b.key, (au.confirmed || []).length, au.stopped ? 1 : 0].join("|");
  hideTraceBar();
  if (el.dataset.sig === sig) return;
  el.dataset.sig = sig;
  let body = "";
  if (au.phase === "run" || au.tests) body += "<p class='auto-count'><b>Trace " + au.tests + " of max " + au.max + "</b></p>";
  if (au.step) body += "<p class='auto-step'>" + esc(au.step) + "</p>";
  if (au.phase === "run" && au.candsLine) body += "<p class='auto-cands'>" + esc(au.candsLine) + "</p>";
  if (!au.a) body += "<p class='small'>Click the start repeater, then the end repeater.</p>";
  else {
    body += "<p class='small'>Start <b>A</b> · " + esc(au.a.name) + "</p>";
    body += au.b ? "<p class='small'>End <b>B</b> · " + esc(au.b.name) + "</p>" : "<p class='small'>Click the end repeater.</p>";
  }
  if (au.phase === "done" && au.winner && au.winner.length) {
    body += "<p class='small'>" + au.winner.map((h) => esc(h.name) + (h.snr != null && !isNaN(h.snr) ? " " + Number(h.snr).toFixed(1) + " dB" : "")).join(" → ") + "</p>";
  }
  if (au.log && au.log.length) {
    body += "<div class='auto-log'>" + au.log.map((l) => "<div class='auto-row" + (l.status === "tracing" ? " on" : "") + "'>" + esc(l.text) + "</div>").join("") + "</div>";
  }
  let buttons = "<button type='button' class='btn' id='tracecardclear'>Clear</button>";
  if (au.phase === "pick" && au.a && au.b) buttons = "<button type='button' class='btn primary' id='autorun'>Start</button>" + buttons;
  if (au.phase === "run") buttons = "<button type='button' class='btn' id='autostop'>Cancel</button>" + buttons;
  if (au.phase === "done" && au.winner && au.winner.length) buttons = "<button type='button' class='btn primary' id='autouse'>Use this route</button>" + buttons;
  el.innerHTML = "<div class='trace-card-head'><b>Find path</b><button type='button' class='x' id='tracecardx' aria-label='Close'>×</button></div>" +
    body + "<div class='row'>" + buttons + "</div>";
  const log = el.querySelector(".auto-log");
  if (log) log.scrollTop = log.scrollHeight;
}
function paintPickCard(el) {
  const hops = (tracePick && tracePick.hops) || [];
  const sig = "pick:" + hops.map((h) => h.key).join(",") + ":" + (traceNote || "");
  hideTraceBar();
  if (el.dataset.sig === sig) return;
  el.dataset.sig = sig;
  clearTraceLayers();
  if (hops.length) paintPickLine(hops);
  const self = selfRadio();
  const startName = (self && (self.selfName || "Your radio")) || "Your radio";
  const chips = hopChipHtml(hops);
  const note = traceNote ? "<p class='small'>" + esc(traceNote) + "</p>" : "";
  const body = hops.length
    ? "<div class='hop-strip'>Start: " + esc(startName) + " <span class='hop-arrow'>→</span> " + chips + "</div>" + note
    : "<p class='small'>Click repeaters on the map to pick hops</p>" + note;
  el.innerHTML = "<div class='trace-card-head'><b>New trace</b><button type='button' class='x' id='tracecardx' aria-label='Close'>×</button></div>" +
    body +
    "<div class='row'><button type='button' class='btn' id='cardundo'>Undo last</button>" +
    "<button type='button' class='btn primary' id='cardrun'" + (hops.length ? "" : " disabled") + ">Run trace</button>" +
    "<button type='button' class='btn' id='autofind'>Find path</button></div>";
}
function paintMapTrace() {
  const wrap = document.getElementById("mapwrap");
  if (!mapTrace || !mapTrace.open || !wrap) {
    const gone = document.getElementById("tracecard");
    if (gone && (!mapTrace || !mapTrace.open)) gone.remove();
    return;
  }
  const el = ensureTraceCard();
  if (!el) return;
  if (cardPicking()) {
    paintPickCard(el);
    if (map) drawNodes();
    return;
  }
  if (cardAuto()) {
    settleAuto();
    paintAutoCard(el);
    const au = mapTrace.auto;
    if (au && (au.phase === "run" || (au.winner && au.winner.length))) {
      const solid = au.phase === "done" ? (au.winner || []) : (au.confirmed || []);
      paintSearchRoute(solid, au.phase === "run" ? au.trying : null);
      syncTraceDot();
    }
    if (map) drawNodes();
    return;
  }
  const t = activeMapTrace();
  const bytes = traceBytesOf(t);
  const sig = ["run", bytes, t.waiting ? 1 : 0, t.done ? 1 : 0, t.failed ? 1 : 0, t.note || "", t.heardHops || 0, t.finalSnr, t.started || 0, t.finished || 0, (t.route || []).join(","), (t.snrs || []).join(",")].join("|");
  if (el.dataset.sig !== sig) {
    el.dataset.sig = sig;
    const selfName = (S && S.radio && S.radio.selfName) || "This radio";
    const turn = Math.max(0, Number(t.turnAt) || 0);
    const route = t.route || [];
    const outN = Math.min(route.length, turn + 1);
    const resolved = resolveOrdered(route.slice(0, outN), false);
    const snrs = t.snrs || [];
    const down = !t.waiting && !t.failed && t.finalSnr != null && t.finalSnr !== "" ? Number(t.finalSnr) : null;
    const start = "<div class='trace-hop'><div><b>" + esc(selfName) + "</b><div class='small'>Started the trace</div></div><div>" +
      (down != null && Number.isFinite(down) ? sigBars(down) + esc(down.toFixed(1) + " dB") : "") + "</div></div>";
    const hops = resolved.map((h, i) => {
      const snr = snrs[i] != null ? Number(snrs[i]) : null;
      const heard = traceHopHeard(t, i);
      const note = traceHopNote(t, h, i);
      const name = h.name || ("?? " + (h.pref || ""));
      const drop = t.waiting ? "" : "<button type='button' class='x' data-rmhop='" + i + "' aria-label='Remove " + esc(name) + "'>×</button>";
      return "<div class='trace-hop'><div><b>Hop " + (i + 1) + "</b> · " + esc(name) +
        "<div class='small" + (note.miss ? " trace-miss" : "") + "'>" + esc(note.text) + "</div></div><div>" +
        (heard && snr != null && Number.isFinite(snr) ? sigBars(snr) + esc(snr.toFixed(1) + " dB") : "") + drop + "</div></div>";
    }).join("");
    let title = "<span class='spin'></span> Tracing…";
    let tail = "";
    if (t.failed) {
      title = "Trace timed out";
      tail = "<div class='trace-hop'><div><b>No response after " + traceWaitSec(t) + " s</b></div></div>";
    } else if (t.done) {
      title = "Trace result";
      const dur = t.finished && t.started ? Math.max(0, Number(t.finished) - Number(t.started)) : null;
      tail = "<div class='trace-hop'><div><b>Received trace response</b>" +
        (dur != null ? "<div class='small'>Duration: " + dur + " ms</div>" : "") + "</div></div>";
    }
    el.innerHTML = "<div class='trace-card-head'><b>" + title + "</b><button type='button' class='x' id='tracecardx' aria-label='Close'>×</button></div>" +
      "<p class='small'>Path size " + bytes + "-byte</p>" +
      (t.note && !t.waiting ? "<p class='small'>" + esc(t.note) + "</p>" : "") +
      start + hops + tail +
      "<div class='row'><button type='button' class='btn' id='tracerunagain'>Run again</button><button type='button' class='btn' id='tracecardclear'>Clear</button><button type='button' class='btn' id='traceopentools'>Open in Tools</button></div>";
  }
  paintMapTracePath(t);
  syncTraceDot();
  if (map) drawNodes();
}
function paintTracePick() {
  if (cardPicking()) {
    hideTraceBar();
    paintMapTrace();
    return;
  }
  const wrap = document.getElementById("mapwrap");
  let el = document.getElementById("tracepick");
  if (window.tracePreview && map) { map.removeLayer(window.tracePreview); window.tracePreview = null; }
  if (!tracePick || !wrap) { if (el) el.remove(); return; }
  if (!el) {
    el = document.createElement("div");
    el.id = "tracepick";
    el.className = "trace-pick card";
    wrap.appendChild(el);
  }
  const hops = tracePick.hops;
  const self = selfRadio();
  const startName = (self && (self.selfName || "Your radio")) || "Your radio";
  const chips = hopChipHtml(hops);
  el.innerHTML = "<div class='hop-strip' id='hopstrip'>Start: " + esc(startName) +
    (chips ? " <span class='hop-arrow'>→</span> " + chips : " <span class='small'>— click repeaters in order</span>") + "</div>" +
    (traceNote ? "<p class='small' id='tracestatus'>" + esc(traceNote) + "</p>" : "") +
    "<div class='row'><button type='button' class='btn' id='traceundo'>Undo last</button><button type='button' class='btn' id='traceclear'>Clear</button>" +
    "<button type='button' class='btn primary' id='tracerun'>Run trace</button><button type='button' class='btn' id='tracefind'>Find path</button><button type='button' class='btn' id='tracemanual'>Manual</button></div>";
  el.querySelectorAll("[data-rm]").forEach((b) => b.onclick = () => {
    tracePick.hops.splice(Number(b.dataset.rm), 1);
    paintTracePick();
    drawNodes();
  });
  el.querySelector("#traceundo").onclick = () => { tracePick.hops.pop(); paintTracePick(); drawNodes(); };
  el.querySelector("#traceclear").onclick = () => { tracePick.hops = []; paintTracePick(); drawNodes(); };
  el.querySelector("#tracerun").onclick = () => runTrace(hops.map((h) => h.prefix), { fromMap: true, bytes: hopBytes() });
  el.querySelector("#tracefind").onclick = () => startAutoPath();
  el.querySelector("#tracemanual").onclick = () => { tracePick = null; paintTracePick(); toolPick = "manual"; show("tools"); };
  paintPickLine(hops);
}
function traceResultHtml(t) {
  if (!t) return "";
  const route = t.route || [];
  const turn = Number(t.turnAt) || 0;
  const out = route.slice(0, turn + 1);
  const resolved = resolveOrdered(out, false);
  const snrs = t.snrs || [];
  const selfName = (S.radio && S.radio.selfName) || "This radio";
  const down = t.done && !t.failed && t.finalSnr != null && t.finalSnr !== "" ? Number(t.finalSnr) : null;
  const start = "<div class='trace-hop'><div><b>" + esc(selfName) + "</b><div class='small'>Started the trace</div></div><div>" +
    (down != null && Number.isFinite(down) ? sigBars(down) + esc(down.toFixed(1) + " dB") : "") + "</div></div>";
  const hops = resolved.map((h, i) => {
    const snr = snrs[i] != null ? Number(snrs[i]) : null;
    const heard = traceHopHeard(t, i);
    const note = traceHopNote(t, h, i);
    const name = h.name || ("?? " + (h.pref || ""));
    return "<div class='trace-hop'><div><b>Hop " + (i + 1) + "</b> · " + esc(name) +
      "<div class='small" + (note.miss ? " trace-miss" : "") + "'>" + esc(note.text) + "</div></div><div>" +
      (heard && snr != null && Number.isFinite(snr) ? sigBars(snr) + esc(snr.toFixed(1) + " dB") : "") + "</div></div>";
  }).join("");
  const dur = t.finished && t.started ? Math.max(0, Number(t.finished) - Number(t.started)) : null;
  const end = t.failed
    ? "<div class='trace-hop'><div><b>No response after " + traceWaitSec(t) + " s</b></div></div>"
    : "<div class='trace-hop'><div><b>Received trace response</b>" +
      (dur != null ? "<div class='small'>Duration: " + dur + " ms</div>" : "") + "</div></div>";
  const ranBytes = traceBytesOf(t);
  const size = [1, 2, 3].map((n) => "<option value='" + n + "'" + (n === ranBytes ? " selected" : "") + ">" + pathSizeText(n) + "</option>").join("");
  const title = t.failed ? "Trace timed out" : t.waiting ? "<span class='spin'></span> Tracing…" : "Trace result";
  return "<div class='card' id='traceresult'><b>" + title + "</b>" +
    (t.note ? "<p class='small'>" + esc(t.note) + "</p>" : "") +
    "<label class='small'>Path Size <select id='tracesize'>" + size + "</select></label>" +
    "<p class='small'>You must be able to hear the last repeater directly.</p>" +
    start + hops + (t.done && !t.waiting ? end : "") +
    "<button type='button' class='btn' id='traceshow'>Show on map</button></div>";
}
let whoHist = [];
try { whoHist = JSON.parse(localStorage.getItem("meshtop-who") || "[]") || []; } catch (e) { whoHist = []; }
let seenWhoAt = 0;
function hearMatch(key) {
  const p = String(key || "").toLowerCase();
  if (!p) return { name: "??", contact: false };
  const c = ((S.radio && S.radio.contacts) || []).find((x) => String(x.key || "").toLowerCase().indexOf(p) === 0);
  if (c) return { name: c.name || p.slice(0, 8), key: c.key, contact: true, lat: c.hasLoc ? Number(c.lat) : null, lon: c.hasLoc ? Number(c.lon) : null };
  for (const n of nodes || []) {
    if (String(n[0] || "").toLowerCase().indexOf(p) === 0 && finiteLL([n[3], n[4]]))
      return { name: n[1] || p.slice(0, 8), key: n[0], contact: false, lat: Number(n[3]), lon: Number(n[4]) };
  }
  for (const n of hopBook || []) {
    if (String(n[0] || "").toLowerCase().indexOf(p) === 0)
      return { name: n[1] || p.slice(0, 8), key: n[0], contact: false, lat: finiteLL([n[2], n[3]]) ? Number(n[2]) : null, lon: finiteLL([n[2], n[3]]) ? Number(n[3]) : null };
  }
  return { name: p.slice(0, 8), key: p, contact: false };
}
function noteWho() {
  const d = S && S.radio && S.radio.discovery;
  if (!d || d.running || !d.started || d.started === seenWhoAt) return;
  if (!d.done && !d.failed) return;
  seenWhoAt = d.started;
  const row = { at: d.started, n: (d.found || []).length, failed: !!d.failed };
  whoHist = [row].concat(whoHist.filter((h) => h.at !== row.at)).slice(0, 6);
  try { localStorage.setItem("meshtop-who", JSON.stringify(whoHist)); } catch (e) {}
}
function whoHearHtml() {
  const d = (S.radio && S.radio.discovery) || {};
  if (!d.running && !d.done && !d.failed) return "";
  const types = { 1: "companion", 2: "repeater", 3: "room", 4: "sensor" };
  const left = d.running ? Math.max(0, Math.ceil(((Number(d.until) || 0) - (Number(S.now) || Date.now())) / 1000)) : 0;
  const radioAt = (S.radio && S.radio.hasLoc) ? [Number(S.radio.lat), Number(S.radio.lon)] : null;
  const rows = (d.found || []).map((n) => {
    const hit = hearMatch(n.key);
    const kind = types[n.type] || "node";
    let dist = "";
    if (radioAt && hit.lat != null && hit.lon != null) dist = miles(radioAt, [hit.lat, hit.lon]).toFixed(1) + " mi";
    const add = hit.contact ? "" : "<button type='button' class='btn' data-whoadd='" + esc(n.key) + "' data-whoname='" + esc(hit.name) + "' data-whotype='" + (n.type || 2) + "'>Add to contacts</button>";
    const mapb = hit.lat != null ? "<button type='button' class='btn' data-whomap='" + esc(hit.key || n.key) + "'>Show on map</button>" : "";
    return "<div class='trace-hop who-row'><div><b>" + esc(hit.name) + "</b> <span class='small'>" + esc(kind) + (dist ? " · " + dist : "") + " · " + esc(piAgo(n.at)) + "</span>" +
      "<div class='small'>They hear you " + sigBars(n.they) + esc(Number(n.they).toFixed(1)) + " dB · You hear them " + sigBars(n.we) + esc(Number(n.we).toFixed(1)) + " dB · " + n.rssi + " dBm</div>" +
      "<div class='row'>" + add + mapb + "</div></div></div>";
  }).join("");
  const spin = d.running ? "<p id='whocount'><span class='spin'></span> Listening… " + left + "s</p>" : "";
  const none = !d.running && d.done && !(d.found || []).length
    ? "<p id='whonone'>No repeaters answered (zero-hop only, so they must be in direct range)</p>" : "";
  const fail = d.failed && d.note ? "<p class='small'>" + esc(d.note) + "</p>" : "";
  return "<div class='card' id='whohear'><b>Who can hear me</b>" + spin + fail + rows + none + "</div>";
}
function renderTools() {
  noteWho();
  const reps = repeaters();
  const q = (toolPick === "find" || toolPick === "discover") ? "" : "";
  const pick = (toolPick === "find" || toolPick === "discover")
    ? "<div class='card'><b>" + (toolPick === "find" ? "Find route" : "Discover path") + "</b><p class='small'>Choose a contact. The radio searches for a route.</p>" +
      "<input id='toolq' type='search' placeholder='Search contacts'>" +
      "<div id='toolcontacts' class='list'></div></div>"
    : "";
  const manual = toolPick === "manual"
    ? "<div class='card' id='tracemanual'><b>Trace · manual</b>" +
      "<p class='small'>Paste a path, or pick repeaters. Commas, spaces, or new lines. 2, 4, or 6 hex characters per hop.</p>" +
      "<div class='row' id='hashsize'><button type='button' data-bytes='1'>" + pathSizeText(1) + "</button><button type='button' data-bytes='2'>" + pathSizeText(2) + "</button><button type='button' data-bytes='3'>" + pathSizeText(3) + "</button><span class='small' id='hashdetect'></span></div>" +
      "<p class='small'>You must be able to hear the last repeater directly.</p>" +
      "<div class='hop-strip' id='hopstrip'></div>" +
      "<textarea id='tracehex' rows='3' placeholder='3d,3f,6f or 3d92,3f89 or 3d92a1,3f8902'></textarea>" +
      "<p class='small' id='traceerr' hidden></p>" +
      "<input id='tracerepq' type='search' placeholder='Search repeaters'>" +
      "<div id='tracereps'></div>" +
      "<div class='row'><button type='button' class='btn primary' id='tracerun2'>Run trace</button><button type='button' class='btn' id='tracemap'>Map mode</button></div></div>"
    : "";
  const t = (S.radio && S.radio.trace) || {};
  const live = (t.waiting || t.done || t.failed) ? traceResultHtml(t) : "";
  const path = (S.radio && S.radio.path) || {};
  const pathNote = path.waiting ? "Looking for a route…" : (path.done ? (path.note || ((path.out || []).join(" → ") || "No route")) : "");
  $("#view").innerHTML = "<div class='pad'><h2>Tools</h2><p class='small'>Map tools. Trace, the packet list, and path search.</p>" +
    "<div class='tool-grid'>" +
    "<button type='button' class='tool-card' data-tool='trace-map'><b>Trace</b><span class='small'>Map mode — click repeaters in order</span></button>" +
    "<button type='button' class='tool-card' data-tool='trace-manual'><b>Trace</b><span class='small'>Manual mode — prefixes or a list</span></button>" +
    "<button type='button' class='tool-card' data-tool='activity'><b>Activity</b><span class='small'>Packet summary and raw log</span></button>" +
    "<button type='button' class='tool-card' data-tool='find'><b>Find route</b><span class='small'>Ask the mesh for a path to a contact</span></button>" +
    "<button type='button' class='tool-card' data-tool='who'><b>Who can hear me?</b><span class='small'>Repeaters in direct range</span></button>" +
    "<button type='button' class='tool-card' data-tool='discover'><b>Discover path to a contact</b><span class='small'>Path discovery for one contact</span></button>" +
    "</div>" + pick + manual + live + whoHearHtml() +
    (pathNote ? "<div class='card'><b>Path search</b><p class='small'>" + esc(pathNote) + "</p></div>" : "") +
    "<h2>Recent who can hear me</h2>" + (whoHist.length ? whoHist.map((h) => "<div class='tool-card'><b>" + (h.failed ? "No answer" : h.n + " heard") + "</b><span class='small'>" + esc(piAgo(h.at)) + "</span></div>").join("") : "<p class='small'>None yet.</p>") + "</div>";
  document.querySelectorAll("[data-tool]").forEach((b) => b.onclick = () => {
    const k = b.dataset.tool;
    if (k === "trace-map") startTraceMap();
    else if (k === "trace-manual") { toolPick = "manual"; renderTools(); }
    else if (k === "activity") show("activity");
    else if (k === "who") { send({ op: "discover" }); }
    else { toolPick = k; renderTools(); }
  });
  const fillContacts = () => {
    const box = document.getElementById("toolcontacts");
    const qel = document.getElementById("toolq");
    if (!box) return;
    const qv = (qel && qel.value || "").trim().toLowerCase();
    const list = ((S.radio && S.radio.contacts) || []).filter((c) => !qv || String(c.name || "").toLowerCase().indexOf(qv) >= 0);
    box.innerHTML = list.slice(0, 40).map((c) => "<button type='button' class='tool-card' data-k='" + esc(c.key) + "'><b>" + esc(c.name || c.key.slice(0, 8)) + "</b></button>").join("");
    box.querySelectorAll("[data-k]").forEach((b) => b.onclick = () => {
      send({ op: "path", key: b.dataset.k });
      toast(toolPick === "find" ? "Finding a route" : "Discovering a path", "");
      toolPick = "";
    });
  };
  document.querySelectorAll("[data-whoadd]").forEach((b) => b.onclick = () => {
    send({ op: "contactAddKey", key: b.dataset.whoadd, name: b.dataset.whoname || "", type: Number(b.dataset.whotype) || 2 });
    toast("Adding to contacts", "");
  });
  document.querySelectorAll("[data-whomap]").forEach((b) => b.onclick = () => {
    const key = b.dataset.whomap || "";
    show("map");
    const hit = hearMatch(key);
    if (map && hit.lat != null) map.setView([hit.lat, hit.lon], Math.max(map.getZoom(), 12));
  });
  const tq = document.getElementById("toolq");
  if (tq) { tq.oninput = fillContacts; fillContacts(); }
  if (toolPick === "manual") wireManualTrace(reps);
  const tsize = document.getElementById("tracesize");
  if (tsize) tsize.onchange = () => { traceManualBytes = Number(tsize.value) || 1; traceManualLock = true; };
}
let traceManualBytes = 1;
let traceManualLock = false;
function wireManualTrace(reps) {
  const chosen = [];
  traceManualBytes = hopBytes();
  if (traceManualBytes < 1 || traceManualBytes > 3) traceManualBytes = 1;
  traceManualLock = false;
  const strip = document.getElementById("hopstrip");
  const err = document.getElementById("traceerr");
  const detect = document.getElementById("hashdetect");
  const markSize = () => {
    document.querySelectorAll("#hashsize [data-bytes]").forEach((b) => b.classList.toggle("on", Number(b.dataset.bytes) === traceManualBytes));
    if (detect) detect.textContent = chosen.length + " hops · " + (traceManualLock ? "override" : "auto");
  };
  const paint = () => {
    if (!strip) return;
    strip.innerHTML = chosen.map((h, i) => "<span class='hop-chip" + (h.dash ? " dashed" : "") + "'><b>" + (i + 1) + ".</b> " + esc(h.label || h.name || h.prefix) +
      "<button type='button' data-x='" + i + "' aria-label='Remove'>×</button></span>").join("<span class='hop-arrow'>→</span>");
    strip.querySelectorAll("[data-x]").forEach((b) => b.onclick = () => { chosen.splice(Number(b.dataset.x), 1); paint(); });
    markSize();
  };
  const applyPaste = (force) => {
    const box = document.getElementById("tracehex");
    const text = box ? box.value : "";
    if (!String(text).trim()) {
      if (err) { err.hidden = true; err.textContent = ""; }
      paint();
      return null;
    }
    const parsed = parseTracePaste(text, force ? traceManualBytes : 0);
    if (parsed.error) {
      if (err) { err.hidden = false; err.textContent = parsed.error; }
      return parsed;
    }
    if (!traceManualLock) traceManualBytes = parsed.bytes || traceManualBytes;
    chosen.splice(0, chosen.length);
    parsed.hops.forEach((h) => chosen.push({ prefix: h.pref, label: h.label, name: h.label, dash: h.dash, key: h.key, lat: h.lat, lon: h.lon }));
    if (err) { err.hidden = true; err.textContent = ""; }
    paint();
    return parsed;
  };
  document.querySelectorAll("#hashsize [data-bytes]").forEach((b) => b.onclick = () => {
    traceManualBytes = Number(b.dataset.bytes);
    traceManualLock = true;
    applyPaste(true);
  });
  const hex = document.getElementById("tracehex");
  if (hex) hex.oninput = () => { traceManualLock = false; applyPaste(false); };
  const box = document.getElementById("tracereps");
  const q = document.getElementById("tracerepq");
  const fill = () => {
    if (!box) return;
    const qv = (q && q.value || "").trim().toLowerCase();
    box.innerHTML = reps.filter((c) => !qv || String(c.name || "").toLowerCase().indexOf(qv) >= 0).slice(0, 30).map((c) =>
      "<button type='button' class='btn' data-add='" + esc(c.key) + "'>" + esc(c.name || c.key.slice(0, 8)) + "</button>").join(" ");
    box.querySelectorAll("[data-add]").forEach((b) => b.onclick = () => {
      const c = reps.find((x) => x.key === b.dataset.add);
      if (!c) return;
      const prefix = hopPrefix(c.key, traceManualBytes);
      const resolved = resolveTracePrefixes([prefix])[0];
      chosen.push({ prefix: prefix, label: resolved && !resolved.dash ? resolved.label : (c.name || prefix), name: c.name, dash: false, key: c.key, lat: c.lat, lon: c.lon });
      if (hex) hex.value = chosen.map((h) => h.prefix).join(",");
      paint();
    });
  };
  if (q) q.oninput = fill;
  fill();
  paint();
  const run = document.getElementById("tracerun2");
  if (run) run.onclick = () => {
    const parsed = applyPaste(traceManualLock);
    if (parsed && parsed.error) return;
    const list = chosen.map((h) => h.prefix);
    const round = list.length >= 3 && list[0] === list[list.length - 1];
    runTrace(list, { bytes: traceManualBytes, mirror: !round });
  };
  const mapb = document.getElementById("tracemap");
  if (mapb) mapb.onclick = () => startTraceMap();
  const traceshow = document.getElementById("traceshow");
  if (traceshow) traceshow.onclick = () => {
    const t = (S.radio && S.radio.trace) || {};
    const turn = Number(t.turnAt) || 0;
    const route = (t.route || []).slice(0, turn ? turn + 1 : (t.route || []).length);
    enterPathView({ kind: "Trace", who: (S.radio && S.radio.selfName) || "Target", hops: route, inbound: false, hashBytes: hopBytes(), backScreen: "tools" });
  };
}

function show(name) {
  if (screen === "settings" && name !== "settings" && document.querySelector(".set-sec.dirty")) {
    if (!confirm("Settings has unsaved changes. Leave without saving?")) return;
  }
  screen = name;
  history.replaceState(null, "", "#" + name);
  syncPane();
  const wrap = document.getElementById("mapwrap");
  const view = document.getElementById("view");
  if (name === "map") {
    if (wrap) wrap.classList.remove("hidden");
    if (view) view.classList.add("hidden");
    if (S) renderMap();
    wakeMap();
  } else {
    if (wrap) wrap.classList.add("hidden");
    if (view) view.classList.remove("hidden");
    render();
  }
}
window.addEventListener("hashchange", () => {
  const next = normalizeScreen((location.hash || "#map").slice(1));
  if (next !== screen) show(next);
});
document.querySelectorAll("nav button").forEach((b) => b.onclick = () => {
  if (b.dataset.s === "contacts") detailKey = "";
  if (b.dataset.s !== "channels") chanPage = "";
  show(b.dataset.s);
});
const settingsBtn = document.getElementById("settingsbtn");
if (settingsBtn) settingsBtn.onclick = () => show("settings");
window.addEventListener("beforeunload", (ev) => {
  if (!document.querySelector(".set-sec.dirty")) return;
  ev.preventDefault();
  ev.returnValue = "";
});

function stopPoll() {
  if (!pollTimer) return;
  clearInterval(pollTimer);
  pollTimer = null;
}
function startPoll() {
  if (pollTimer) return;
  const tick = async () => {
    via = "poll";
    try {
      const res = await fetch("/api/state", { cache: "no-store" });
        if (res.ok) apply(await res.json());
      const nr = await fetch("/api/nodes", { cache: "no-store" });
      if (nr.ok) apply(await nr.json());
      if (S) paintChrome();
    } catch (e) {
      if (link === "live") link = "reconnecting";
      if (S) paintChrome();
    } finally {
      via = "ws";
    }
  };
  pollTimer = setInterval(tick, 1000);
  tick();
}
let nodeRevSeen = -1;
let nodeFetchAt = 0;
function pullNodes(force) {
  const rev = S ? Number(S.nodeRev) : 0;
  const now = Date.now();
  if (!force && rev === nodeRevSeen) return;
  if (!force && now - nodeFetchAt < 3000) return;
  nodeFetchAt = now;
  nodeRevSeen = rev;
  fetch("/api/nodes", { cache: "no-store" }).then((r) => r.ok ? r.json() : null).then((j) => { if (j) apply(j); }).catch(() => { nodeRevSeen = -1; });
}
function tabToken() {
  try {
    let t = sessionStorage.getItem("meshtop-tab");
    if (!t) {
      t = Math.random().toString(36).slice(2, 10) + Date.now().toString(36);
      sessionStorage.setItem("meshtop-tab", t);
    }
    return t;
  } catch (e) { return "tab"; }
}
function pullGap() {
  fetch("/api/gap?since=" + chatRev, { cache: "no-store" }).then((r) => r.ok ? r.json() : null).then((j) => { if (j) apply(j); }).catch(() => {});
}
function closeSocket() {
  const old = ws;
  ws = null;
  if (!old) return;
  old.onopen = null;
  old.onmessage = null;
  old.onerror = null;
  old.onclose = null;
  try { old.close(); } catch (e) {}
}
let wsOpening = false;
function connect() {
  if (wsOpening) return;
  if (ws && (ws.readyState === 0 || ws.readyState === 1)) return;
  wsOpening = true;
  closeSocket();
  const proto = location.protocol === "https:" ? "wss" : "ws";
  let sock;
  try { sock = new WebSocket(proto + "://" + location.host + "/ws?tab=" + encodeURIComponent(tabToken())); }
  catch (e) { wsOpening = false; link = "reconnecting"; startPoll(); scheduleConnect(); return; }
  ws = sock;
  wsStarted = Date.now();
  const page = (location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/ws";
  wsNote = "opening " + page;
  sock.onopen = () => {
    if (sock !== ws) return;
    wsOpening = false;
    reconnectStep = 0;
    wsLiveSince = Date.now();
    wsNote = "open " + page;
    link = "live";
    stopPoll();
    pullNodes(true);
    pullGap();
    if (S) paintChrome();
  };
  sock.onmessage = (ev) => {
    if (sock !== ws) return;
    via = "ws";
    lastPush = Date.now();
    reconnectStep = 0;
    wsNote = "live " + page;
    if (link !== "live") {
      link = "live";
      stopPoll();
      paintChrome();
    }
    try { apply(JSON.parse(ev.data)); } catch (e) { wsNote = "live, bad frame"; }
  };
  sock.onclose = (ev) => {
    if (sock !== ws) return;
    ws = null;
    wsOpening = false;
    const code = ev && ev.code != null ? ev.code : "";
    const liveSec = wsLiveSince ? Math.max(0, Math.round((Date.now() - wsLiveSince) / 1000)) : null;
    lastClose = { code: code, reason: (ev && ev.reason) || "", liveSec: liveSec };
    wsLiveSince = 0;
    wsNote = "closed " + code + (ev && ev.reason ? " " + ev.reason : "");
    link = "reconnecting";
    if (S) paintChrome();
    startPoll();
    scheduleConnect();
  };
  sock.onerror = () => {
    wsNote = "error on " + page;
    try { sock.close(); } catch (e) {}
  };
}
function reconnectNow() {
  reconnectStep = 0;
  if (connectTimer) { clearTimeout(connectTimer); connectTimer = null; }
  if (wsOpening) return;
  if (ws && (ws.readyState === 0 || ws.readyState === 1)) return;
  closeSocket();
  connect();
}
function scheduleConnect() {
  if (connectTimer) return;
  if (wsOpening) return;
  if (ws && (ws.readyState === 0 || ws.readyState === 1)) return;
  const steps = [1000, 2000, 3000, 5000];
  const base = steps[Math.min(reconnectStep, steps.length - 1)];
  if (reconnectStep < steps.length - 1) reconnectStep++;
  const wait = Math.max(200, Math.round(base * (0.85 + Math.random() * 0.3)));
  connectTimer = setTimeout(() => { connectTimer = null; connect(); }, wait);
}
function wakeSocket() {
  if (ws && ws.readyState === 1) return;
  reconnectNow();
}
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState !== "visible") return;
  wakeSocket();
});
window.addEventListener("focus", wakeSocket);
window.addEventListener("online", wakeSocket);
setInterval(() => {
  if (ws && ws.readyState === 1) send({ op: "hb" });
}, 20000);
setInterval(() => {
  // A quiet stretch is not a disconnect. Pings are not delivered as messages,
  // and a backgrounded phone tab freezes timers. Only a closed socket reconnects.
  if (!wsOpening && (!ws || ws.readyState > 1)) {
    if (link === "live") link = "reconnecting";
    startPoll();
    scheduleConnect();
  }
  if (link !== "live" && S) paintChrome();
}, 1000);
async function boot() {
  const res = await fetch("/api/state", { cache: "no-store" });
  if (res.status === 401) {
    $("#login").classList.remove("hidden");
    return;
  }
  $("#login").classList.add("hidden");
  via = "poll";
  apply(await res.json());
  const nr = await fetch("/api/nodes", { cache: "no-store" });
  if (nr.ok) apply(await nr.json());
  via = "ws";
  const walkRev = (list) => { for (const m of list || []) noteRev(m); };
  for (const c of (S.radio && S.radio.convs) || []) walkRev(c.msgs);
  for (const k of Object.keys(S.histories || {})) walkRev(S.histories[k]);
  if (Number(S.chatRev) > chatRev) chatRev = Number(S.chatRev);
  connect();
}
$("#loginForm").onsubmit = async (ev) => {
  ev.preventDefault();
  const res = await fetch("/api/login", {
    method: "POST",
    headers: { "Content-Type": "application/json", "X-MESHtop": "1" },
    body: JSON.stringify({ password: $("#loginPw").value })
  });
  if (!res.ok) { $("#loginErr").textContent = "That password didn't match."; return; }
  $("#loginErr").textContent = "";
  boot();
};
if (["map", "feed", "packets", "chatter", "nodes", "mesh", "status", "settings"].includes(screen)) show(screen);
boot();
