"use strict";
const $ = (s) => document.querySelector(s);
let S = null;
let nodes = [];
let screen = (location.hash || "#map").slice(1);
let ws;
let map, layerNodes, layerObs, layerStreaks, tileLayer;
let mapReady = false;
let seenToast = 0;
let meshTab = "chats";
let openConv = "";
let openChan = "";
let pickedRepeater = "";

function send(op) {
  const body = JSON.stringify(op);
  if (ws && ws.readyState === 1) ws.send(body);
  else fetch("/api/cmd", { method: "POST", headers: { "Content-Type": "application/json", "X-MESHtop": "1" }, body });
}
function esc(s) {
  return String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
}
function when(ts) {
  if (!ts) return "—";
  const d = new Date(ts);
  if (Number.isNaN(d.getTime())) return "—";
  return d.toLocaleString();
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
  if (msg.t === "nodes") {
    nodes = msg.nodes || [];
    if (screen === "map") drawNodes();
    return;
  }
  if (msg.t && msg.t !== "state") return;
  const prevAlert = S && S.alerts && S.alerts[0] ? S.alerts[0].ts + S.alerts[0].title : "";
  S = msg;
  paintChrome();
  if (S.alerts && S.alerts[0]) {
    const id = S.alerts[0].ts + S.alerts[0].title;
    if (id !== prevAlert && S.alerts[0].ts !== seenToast) {
      seenToast = S.alerts[0].ts;
      toast(S.alerts[0].title, S.alerts[0].body);
      if (S.settings && S.settings.alertSound) beep();
    }
  }
  render();
}
function paintChrome() {
  const pill = $("#pill");
  pill.className = "pill " + (S.conn || "wait");
  pill.textContent = S.conn === "demo" ? "demo" : S.conn === "live" ? "live" : S.conn === "err" ? "offline" : "connecting";
  const src = S.source === "radio" ? "Radio only" : S.source === "corescope" ? "CoreScope only" : "CoreScope + radio";
  $("#src").textContent = src + (S.radio && S.radio.selfName ? " · " + S.radio.selfName : "");
  $("#ppm").textContent = (S.ppm || 0) + " pkt/min · " + (S.nodesKnown || 0) + " nodes";
  noteClock(S.clock);
}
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

function render() {
  if (!S) return;
  if (screen === "map") renderMap();
  else if (screen === "feed") renderFeed();
  else if (screen === "chatter") renderChatter();
  else if (screen === "nodes") renderNodes();
  else if (screen === "mesh") renderMesh();
  else if (screen === "status") renderStatus();
  else if (screen === "settings") renderSettings();
}

function ensureMap() {
  if (mapReady || !document.getElementById("map")) return;
  map = L.map("map", { zoomControl: true });
  layerStreaks = L.layerGroup().addTo(map);
  layerNodes = L.layerGroup().addTo(map);
  layerObs = L.layerGroup().addTo(map);
  const c = (S && S.center) || [41.88, -87.63];
  const r = ((S && S.radiusMi) || 30) / 69;
  map.fitBounds([[c[0] - r, c[1] - r], [c[0] + r, c[1] + r]]);
  map.getContainer().dataset.mapAlive = "1";
  mapReady = true;
  setTiles();
  drawNodes();
  wakeMap();
}
// The map stays in the page when another tab is shown. Leaflet measured it at 0×0 while it was
// display:none, so the tiles stay grey until we tell it the pane has a size again.
function wakeMap() {
  if (!map) return;
  const fix = () => { if (map) map.invalidateSize({ pan: false, animate: false }); };
  requestAnimationFrame(fix);
  setTimeout(fix, 50);
  setTimeout(fix, 250);
}
window.addEventListener("resize", () => { if (map && screen === "map") map.invalidateSize({ pan: false }); });
function renderMap() {
  ensureMap();
  setTiles();
  drawStreaks();
  const feed = $("#mapfeed");
  if (feed) {
    const rows = (S.feed || []).slice(0, 6).map(feedRow).join("") || "<div class='small'>Waiting for packets…</div>";
    feed.innerHTML = rows;
  }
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
function drawNodes() {
  if (!layerNodes) return;
  layerNodes.clearLayers();
  layerObs.clearLayers();
  const center = S.center || [0, 0];
  for (const n of nodes) {
    const role = n[2];
    const color = role === "repeater" ? "#e6b15a" : role === "room" ? "#b78cff" : role === "sensor" ? "#3ecf8e" : role === "observer" ? "#8ea0b5" : "#39d0ff";
    const m = L.circleMarker([n[3], n[4]], { radius: role === "repeater" ? 7 : 5, color, weight: 2, fillOpacity: 0.85 });
    const dist = miles(center, [n[3], n[4]]).toFixed(1);
    const key = n[0], name = n[1] || key.slice(0, 8);
    m.bindPopup("<b>" + esc(name) + "</b><br>" + esc(role) + " · " + dist + " mi" +
      "<br><button class='btn' onclick=\"watchNode('" + esc(key) + "','" + esc(name).replace(/'/g, "") + "',true)\">My Nodes</button> " +
      "<button class='btn' onclick=\"watchNode('" + esc(key) + "','" + esc(name).replace(/'/g, "") + "',false)\">Watch</button>");
    m.addTo(layerNodes);
  }
  for (const o of S.observers || []) {
    if (!o.hasLoc) continue;
    L.circleMarker([o.lat, o.lon], { radius: 6, color: "#8ea0b5", fillColor: "#0c1218", weight: 2 })
      .bindPopup("<b>" + esc(o.name) + "</b><br>observer · " + (o.pkh || 0) + "/h")
      .addTo(layerObs);
  }
}
window.watchNode = (key, name, mine) => {
  if (mine) send({ op: "mynode", key, name, on: true });
  else send({ op: "mention", key, name, on: true });
  toast(mine ? "Saved to My Nodes" : "Watching " + name, name);
};
function drawStreaks() {
  if (!layerStreaks) return;
  layerStreaks.clearLayers();
  (S.feed || []).slice(0, 40).forEach((r, i) => {
    if (!r.pts || r.pts.length < 2) return;
    L.polyline(r.pts, { color: r.color || "#39d0ff", weight: 3, opacity: Math.max(0.25, 1 - i / 40) })
      .bindTooltip((r.who || r.label || "") + (r.txt ? ": " + r.txt : ""), { sticky: true })
      .addTo(layerStreaks);
  });
}
function feedRow(r) {
  return "<div class='feed-item'><span class='tag' style='color:" + esc(r.color) + "'>" + esc(r.label || r.group) + "</span>" +
    "<b>" + esc(r.who || "—") + "</b> <span class='small'>" + esc(r.txt || "") + "</span>" +
    "<div class='small'>" + esc(r.obs || "") + (r.snr != null ? " · " + Number(r.snr).toFixed(1) + " dB" : "") +
    " · " + (r.hops >= 0 ? r.hops + " hops" : "") + " · " + ago(r.ts) + "</div></div>";
}

function renderFeed() {
  const names = ["ADVERT", "CHANNEL", "DM", "TRACE", "PATH", "CONTROL"];
  const chips = names.map((n, i) => "<button data-g='" + n + "' class='" + (S.groups && S.groups[i] ? "on" : "") + "'>" + n + "</button>").join("");
  const rows = (S.feed || []).filter((r, i) => {
    const idx = names.indexOf(r.group);
    return idx < 0 || !S.groups || S.groups[idx];
  }).map(feedRow).join("") || "<div class='pad muted'>Nothing in the feed yet.</div>";
  $("#view").innerHTML = "<div class='pad'><h2>Feed</h2><div class='chips row'>" + chips + "</div></div><div class='list'>" + rows + "</div>";
  $("#view").querySelectorAll(".chips button").forEach((b) => b.onclick = () => {
    const i = names.indexOf(b.dataset.g);
    send({ op: "filter", group: b.dataset.g, on: !(S.groups && S.groups[i]) });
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
function renderChatter() {
  const chans = S.channels || [];
  if (!openChan && chans[0]) openChan = chans[0].name;
  const side = chans.map((c) => "<div class='chan" + (c.name === openChan ? " on" : "") + "' data-n='" + esc(c.name) + "' data-h='" + esc(c.hash) + "'><b>" +
    esc(c.name) + "</b><div class='small'>" + esc(c.who) + ": " + esc(c.last) + "</div></div>").join("") || "<div class='pad muted'>No channels yet.</div>";
  const key = (openChan || "").replace(/^#/, "").toLowerCase();
  const hist = (S.histories && (S.histories[key] || S.histories[openChan] || S.histories[(openChan || "").toLowerCase()])) || [];
  const shown = visibleChat(openChan, hist);
  const scope = chatterScope();
  const msgs = shown.map((m) => "<div class='feed-item'><b>" + esc(m.who) + "</b> " + esc(m.text) +
    "<div class='small'>" + ago(m.ts) + (m.snr != null ? " · " + Number(m.snr).toFixed(1) + " dB" : "") + "</div></div>").join("") ||
    "<div class='pad muted'>" + (hist.length && !shown.length ? "Nothing in this view. Try All messages." : "Open a channel to load its recent messages.") + "</div>";
  const muted = ((S.settings && S.settings.mutedChannels) || "").toLowerCase().includes((openChan || "").toLowerCase());
  const scopeSel = ["all", "radio", "area"].map((v) => "<option value='" + v + "'" + (scope === v ? " selected" : "") + ">" +
    (v === "all" ? "All messages" : v === "radio" ? "Heard by my radio" : "Senders in my area") + "</option>").join("");
  $("#view").innerHTML = "<div class='split'><div class='side'>" + side + "</div><div><div class='row pad'><h2 style='margin:0'>" +
    esc(openChan || "Chatter") + "</h2><select id='chatterScope'>" + scopeSel + "</select><button class='btn' id='mute'>" + (muted ? "Unmute" : "Mute alerts") + "</button></div><div class='list'>" + msgs + "</div></div></div>";
  $("#view").querySelectorAll(".chan").forEach((el) => el.onclick = () => {
    openChan = el.dataset.n;
    send({ op: "history", channel: el.dataset.n, hash: el.dataset.h });
    renderChatter();
  });
  const mute = $("#mute");
  if (mute) mute.onclick = () => send({ op: "mute", channel: openChan, on: !muted });
  const sel = $("#chatterScope");
  if (sel) sel.onchange = () => send({ op: "chatterScope", scope: sel.value });
}

function renderNodes() {
  const cards = (S.myNodes || []).map((c) => {
    const st = c.status === 0 ? "ok" : c.status === 1 ? "warn" : "bad";
    const label = c.status === 0 ? "active" : c.status === 1 ? "quiet" : "silent";
    return "<div class='card'><div><span class='dot " + st + "'></span><b>" + esc(c.name) + "</b></div>" +
      "<div class='small'>" + esc(c.role) + " · " + label + " · " + ago(c.last) + "</div>" +
      "<div class='small'>" + (c.today >= 0 ? c.today + " today" : "—") + " · " + (c.observers >= 0 ? c.observers + " observers" : "") +
      (c.snr != null ? " · " + Number(c.snr).toFixed(1) + " dB" : "") + "</div>" +
      "<div class='row' style='margin-top:8px'><button class='btn' data-k='" + esc(c.key) + "'>Remove</button></div></div>";
  }).join("");
  $("#view").innerHTML = "<div class='pad'><h2>My Nodes</h2><p class='muted'>Saved nodes, and a note when one goes quiet. Save one from the map, or list names below.</p>" +
    "<div class='grid cards'>" + (cards || "<div class='card muted'>None yet. Tap a node on the map.</div>") + "</div>" +
    "<form id='addnode' class='row' style='margin-top:14px'><input name='name' placeholder='Name or key prefix'><button>Add</button></form></div>";
  $("#view").querySelectorAll(".card button").forEach((b) => b.onclick = () => send({ op: "mynode", key: b.dataset.k, name: "", on: false }));
  $("#addnode").onsubmit = (ev) => {
    ev.preventDefault();
    const name = new FormData(ev.target).get("name");
    send({ op: "settings", myNodesText: ((S.settings.myNodesText || "") + ", " + name).replace(/^, /, "") });
  };
}

function renderMesh() {
  const r = S.radio || {};
  const tabs = ["chats", "contacts", "repeaters", "radio"].map((t) =>
    "<button data-t='" + t + "' class='" + (meshTab === t ? "on" : "") + "'>" + t[0].toUpperCase() + t.slice(1) + "</button>").join("");
  let body = "";
  if (meshTab === "chats") body = meshChats(r);
  else if (meshTab === "contacts") body = meshContacts(r);
  else if (meshTab === "repeaters") body = meshRepeaters(r);
  else body = meshRadio(r);
  $("#view").innerHTML = "<div class='tabs'>" + tabs + "</div>" + body;
  $("#view").querySelectorAll(".tabs button").forEach((b) => b.onclick = () => { meshTab = b.dataset.t; renderMesh(); });
  wireMesh(r);
}
function meshChats(r) {
  const convs = r.convs || [];
  if (!openConv && convs[0]) openConv = convs[0].id;
  const side = convs.map((c) => "<div class='conv" + (c.id === openConv ? " on" : "") + "' data-id='" + esc(c.id) + "'><b>" + esc(c.title) +
    "</b>" + (c.unread ? " <span class='tag'>" + c.unread + "</span>" : "") + "</div>").join("") || "<div class='pad muted'>No conversations yet.</div>";
  const conv = convs.find((c) => c.id === openConv);
  const msgs = ((conv && conv.msgs) || []).map((m) => "<div class='bubble" + (m.mine ? " mine" : "") + "'><div class='tx'><b>" + esc(m.who) +
    "</b><div>" + esc(m.text) + "</div><div class='small'>" + ago(m.ts) + (m.mine ? " · " + ["", "sending", "sent", "delivered", "failed"][m.status] || "" : "") +
    (m.snr != null ? " · " + Number(m.snr).toFixed(1) + " dB" : "") + (m.heard ? " · heard by " + m.heard : "") + "</div></div></div>").join("");
  return "<div class='split'><div class='side'>" + side + "</div><div class='thread'><div class='msgs' id='msgs'>" + (msgs || "<div class='muted'>Pick a chat.</div>") +
    "</div><form class='composer' id='say'><input name='text' placeholder='Message' autocomplete='off'><button>Send</button></form></div></div>";
}
function meshContacts(r) {
  const rows = (r.contacts || []).map((c) => "<div class='contact'><b>" + esc(c.name) + "</b> <span class='small'>" +
    ["", "companion", "repeater", "room", "sensor"][c.type] + (c.fav ? " · favourite" : "") + (c.pathLen < 0 ? " · flood" : " · " + c.pathLen + " hop path") +
    "</span><div class='row' style='margin-top:6px'>" +
    "<button class='btn' data-act='dm' data-k='" + esc(c.key) + "'>Chat</button>" +
    "<button class='btn' data-act='fav' data-k='" + esc(c.key) + "' data-on='" + (c.fav ? "0" : "1") + "'>" + (c.fav ? "Unfavourite" : "Favourite") + "</button>" +
    "<button class='btn' data-act='reset' data-k='" + esc(c.key) + "'>Reset path</button>" +
    "<button class='btn' data-act='drop' data-k='" + esc(c.key) + "'>Remove</button></div></div>").join("");
  return "<div class='list'>" + (rows || "<div class='pad muted'>No contacts yet. The radio is " + esc(r.status || "offline") + ".</div>") + "</div>";
}
function meshRepeaters(r) {
  const reps = (r.contacts || []).filter((c) => c.type === 2 || c.type === 3);
  if (!pickedRepeater && reps[0]) pickedRepeater = reps[0].key;
  const rep = reps.find((c) => c.key === pickedRepeater);
  const prefix = (pickedRepeater || "").slice(0, 12);
  const remote = (r.remote && r.remote[prefix]) || {};
  const opts = reps.map((c) => "<option value='" + esc(c.key) + "'" + (c.key === pickedRepeater ? " selected" : "") + ">" + esc(c.name) + "</option>").join("");
  const neigh = (remote.neigh || []).map((n) => "<div class='feed-item'>" + esc(n.name || n.prefix) + " <span class='small'>" +
    Number(n.snr).toFixed(1) + " dB · " + n.ago + "s ago</span></div>").join("");
  const cli = (remote.cli || []).map((l) => esc(l)).join("\n");
  return "<div class='pad grid'><div class='row'><select id='rep'>" + opts + "</select>" +
    "<button class='btn' id='trace'>Trace</button><button class='btn' id='path'>Find route</button><button class='btn' id='who'>Who can hear me?</button></div>" +
    "<div class='card'><div class='row'><input id='rpw' type='password' placeholder='Repeater password'><button class='btn' id='login'>Log in</button>" +
    "<button class='btn' id='rstat'>Status</button><button class='btn' id='rneigh'>Neighbours</button></div>" +
    "<p class='small'>" + (remote.loggedIn ? (remote.admin ? "Logged in as admin" : "Logged in as guest") : "Not logged in") +
    (remote.hasStats ? " · " + (remote.battMv / 1000).toFixed(2) + " V · up " + Math.round((remote.uptime || 0) / 3600) + " h · noise " + remote.noise + " dBm" : "") + "</p>" +
    (remote.note ? "" : "") + "</div>" +
    "<div class='card'><h2>Neighbours</h2>" + (neigh || "<div class='muted'>Ask for neighbours after a login.</div>") + "</div>" +
    "<form class='card' id='cli'><div class='row'><input name='cmd' placeholder='ver, clock, …'><button>Send</button></div><pre class='mono'>" + cli + "</pre></form>" +
    "<div class='card'><h2>Trace</h2><p>" + esc((r.trace && r.trace.note) || (r.trace && r.trace.waiting ? "Tracing…" : "No trace yet.")) + "</p>" +
    "<p class='small'>" + esc(((r.trace && r.trace.route) || []).join(" → ")) + "</p>" +
    "<p class='small'>Path discovery: " + esc((r.path && r.path.note) || "") + " " + esc(((r.path && r.path.out) || []).join(" ")) + "</p></div></div>";
}
function meshRadio(r) {
  const pct = r.battMv > 3000 ? Math.round(Math.max(0, Math.min(100, (r.battMv - 3300) / 9))) : null;
  return "<div class='pad grid'><div class='card'><b>" + esc(r.selfName || "Radio") + "</b><div class='small'>" + esc(r.status || "") +
    "</div><div class='small'>" + esc(r.model || "") + " " + esc(r.fw || "") + "</div>" +
    "<div class='small'>" + (r.battMv > 0 ? (r.battMv / 1000).toFixed(2) + " V" + (pct != null ? " · ~" + pct + "%" : "") : "battery unknown") +
    " · " + esc(r.transport || "") + "</div>" +
    "<div class='small mono'>" + esc(r.selfKey || "") + "</div></div>" +
    "<div class='row'><button class='btn' id='advert'>Advert</button><button class='btn' id='stats'>Stats</button><button class='btn' id='sync'>Sync</button>" +
    "<button class='btn' id='reboot'>Reboot radio</button></div>" +
    "<form id='name' class='row'><input name='name' placeholder='Advert name' value='" + esc(r.selfName || "") + "'><button>Rename</button></form>" +
    "<form id='pwr' class='row'><input name='dbm' type='number' value='" + (r.txPower || 0) + "'><button>TX power</button></form>" +
    "<div class='card small'>Noise " + (r.stats ? r.stats.noise : "—") + " dBm · RSSI " + (r.stats ? r.stats.lastRssi : "—") +
    " · SNR " + (r.stats ? r.stats.lastSnr : "—") + "<br>Heard " + (r.stats ? r.stats.recv : "—") + " · sent " + (r.stats ? r.stats.sent : "—") +
    "<br>" + esc((r.discovery && r.discovery.note) || "") +
    ((r.discovery && r.discovery.found) || []).map((n) => "<div>" + esc(n.key) + " they " + n.they + " / we " + n.we + " dB</div>").join("") +
    "</div></div>";
}
function wireMesh(r) {
  $("#view").querySelectorAll(".conv").forEach((el) => el.onclick = () => {
    openConv = el.dataset.id;
    send({ op: "markread", conv: openConv });
    renderMesh();
  });
  const say = $("#say");
  if (say) say.onsubmit = (ev) => {
    ev.preventDefault();
    const text = new FormData(say).get("text");
    if (text && openConv) send({ op: "send", conv: openConv, text });
    say.reset();
  };
  const msgs = $("#msgs");
  if (msgs) msgs.scrollTop = msgs.scrollHeight;
  $("#view").querySelectorAll(".contact button").forEach((b) => b.onclick = () => {
    const k = b.dataset.k;
    if (b.dataset.act === "dm") {
      meshTab = "chats";
      openConv = "d:" + k.slice(0, 12);
      renderMesh();
    } else if (b.dataset.act === "fav") send({ op: "fav", key: k, on: b.dataset.on === "1" });
    else if (b.dataset.act === "reset") send({ op: "resetpath", key: k });
    else if (b.dataset.act === "drop") send({ op: "remove", key: k });
  });
  const rep = $("#rep");
  if (rep) rep.onchange = () => { pickedRepeater = rep.value; renderMesh(); };
  const key = pickedRepeater;
  const click = (id, fn) => { const el = $(id); if (el) el.onclick = fn; };
  click("#trace", () => send({ op: "trace", key }));
  click("#path", () => send({ op: "path", key }));
  click("#who", () => send({ op: "discover" }));
  click("#login", () => send({ op: "login", key, password: $("#rpw").value }));
  click("#rstat", () => send({ op: "statusreq", key }));
  click("#rneigh", () => send({ op: "neigh", key }));
  const cli = $("#cli");
  if (cli) cli.onsubmit = (ev) => { ev.preventDefault(); send({ op: "cli", key, cmd: new FormData(cli).get("cmd") }); };
  click("#advert", () => send({ op: "advert", flood: true }));
  click("#stats", () => send({ op: "stats" }));
  click("#sync", () => send({ op: "sync" }));
  click("#reboot", () => { if (confirm("Reboot the companion radio?")) send({ op: "reboot" }); });
  const name = $("#name");
  if (name) name.onsubmit = (ev) => { ev.preventDefault(); send({ op: "setname", name: new FormData(name).get("name") }); };
  const pwr = $("#pwr");
  if (pwr) pwr.onsubmit = (ev) => { ev.preventDefault(); send({ op: "txpower", dbm: Number(new FormData(pwr).get("dbm")) }); };
}

function renderStatus() {
  const r = S.radio || {};
  const rows = [
    ["Connection", S.connMsg],
    ["Data source", S.source],
    ["Packets / min", S.ppm],
    ["Nodes known", S.nodesKnown],
    ["Area", (S.area || "") + " · " + (S.radiusMi || 0) + " mi"],
    ["Radio", (r.selfName || "—") + " · " + (r.status || "")],
    ["Transport", (r.transport || "—") + (r.link ? " · " + r.link : "")],
    ["Battery", r.battMv > 0 ? (r.battMv / 1000).toFixed(2) + " V" : "—"],
    ["Listen", S.settings && S.settings.runningListen],
    ["Map packs", (S.maps || []).join(", ") || "none (online tiles)"],
    ["Version", S.v]
  ];
  $("#view").innerHTML = "<div class='pad'><h2>Status</h2><div class='card'><dl>" +
    rows.map((x) => "<dt>" + esc(x[0]) + "</dt><dd>" + esc(x[1]) + "</dd>").join("") + "</dl></div>" +
    "<p><button class='btn' id='test'>Test alert</button></p></div>";
  $("#test").onclick = () => send({ op: "testalert" });
}

function field(name, label, value, type) {
  return "<label>" + esc(label) + "<input name='" + name + "' type='" + (type || "text") + "' value='" + esc(value ?? "") + "'></label>";
}
function renderSettings() {
  const s = S.settings || {};
  if (document.activeElement && $("#view").contains(document.activeElement) && document.activeElement.form) return;
  $("#view").innerHTML = "<div class='pad'><h2>Settings</h2><form id='cfg' class='grid form pad'>" +
    "<label>Live data<select name='source'>" +
    ["both", "corescope", "radio"].map((m) => "<option value='" + m + "'" + (s.source === m ? " selected" : "") + ">" +
      (m === "both" ? "CoreScope and my radio" : m === "corescope" ? "CoreScope only (no radio)" : "My radio only (CoreScope off)") + "</option>").join("") +
    "</select></label>" +
    field("server", "CoreScope server", s.server) +
    field("area", "Area (city, postcode, or lat, lon)", s.area) +
    field("radiusMi", "Radius (miles)", s.radiusMi, "number") +
    "<label>Radio link<select name='transport'>" +
    ["auto", "serial", "ble"].map((m) => "<option" + (s.transport === m ? " selected" : "") + ">" + m + "</option>").join("") +
    "</select></label>" +
    field("serialDevice", "USB serial device", s.serialDevice) +
    field("radioName", "Bluetooth name contains", s.radioName) +
    field("radioPin", "Bluetooth PIN", s.radioPin, "number") +
    field("keywords", "Keyword alerts", s.keywords) +
    field("mentionNames", "Mention names", s.mentionNames) +
    field("myNodesText", "My Nodes names", s.myNodesText) +
    field("mutedChannels", "Muted channels", s.mutedChannels) +
    "<label>Map<select name='mapStyle'><option" + (s.mapStyle === "dark" ? " selected" : "") + ">dark</option><option" +
    (s.mapStyle === "light" ? " selected" : "") + ">light</option><option" + (s.mapStyle === "none" ? " selected" : "") + ">none</option></select></label>" +
    field("tz", "Time zone (POSIX)", s.tz) +
    field("listen", "Listen address (applies on restart)", s.listen) +
    field("port", "Port (applies on restart)", s.port, "number") +
    "<label>Password (blank leaves it, type one to set)<input name='password' type='password' placeholder='" + (s.passwordSet ? "password is set" : "no password") + "'></label>" +
    "<label class='row'><input type='checkbox' name='clearPassword'> Clear the password</label>" +
    "<label class='row'><input type='checkbox' name='demo'" + (s.demo ? " checked" : "") + "> Demo mode</label>" +
    "<label class='row'><input type='checkbox' name='phoneMode'" + (s.phoneMode ? " checked" : "") + "> Leave messages for my phone</label>" +
    "<label class='row'><input type='checkbox' name='chatsToSd'" + (s.chatsToSd ? " checked" : "") + "> Keep chats on disk</label>" +
    "<label class='row'><input type='checkbox' name='alertSound'" + (s.alertSound ? " checked" : "") + "> Sound on alerts</label>" +
    "<label class='row'><input type='checkbox' name='alertMyNodes'" + (s.alertMyNodes ? " checked" : "") + "> Alert when My Nodes go quiet</label>" +
    "<label class='row'><input type='checkbox' name='alertNewNodes'" + (s.alertNewNodes ? " checked" : "") + "> Alert on new nodes</label>" +
    "<label class='row'><input type='checkbox' name='showControl'" + (s.showControl ? " checked" : "") + "> Show control packets</label>" +
    field("quietMin", "Quiet after (minutes)", s.quietMin, "number") +
    field("silentHours", "Silent after (hours)", s.silentHours, "number") +
    "<div class='row'><button type='submit'>Save</button><button type='button' id='forget' class='btn'>Forget Bluetooth radio</button></div>" +
    "<p class='small'>Nothing from your radio is sent to CoreScope. Radio only never contacts it. The page listens on your LAN" +
    (s.runningListen ? " (" + esc(s.runningListen) + ")" : "") + ". Set a password if other people share the network.</p></form>" +
    "<div class='card' style='margin-top:12px'><h2>Channels on the radio</h2><form id='htag' class='row'><input name='name' placeholder='#hashtag'><button>Join hashtag</button></form>" +
    "<form id='priv' class='row'><input name='name' placeholder='Private channel name'><button>Create private</button></form>" +
    "<button class='btn' id='pub'>Add Public</button></div></div>";
  $("#cfg").onsubmit = (ev) => {
    ev.preventDefault();
    const fd = new FormData(ev.target);
    const bool = (n) => fd.get(n) === "on";
    const body = {
      op: "settings",
      source: fd.get("source"),
      server: fd.get("server"),
      area: fd.get("area"),
      radiusMi: Number(fd.get("radiusMi")),
      transport: fd.get("transport"),
      serialDevice: fd.get("serialDevice"),
      radioName: fd.get("radioName"),
      radioPin: Number(fd.get("radioPin")),
      keywords: fd.get("keywords"),
      mentionNames: fd.get("mentionNames"),
      myNodesText: fd.get("myNodesText"),
      mutedChannels: fd.get("mutedChannels"),
      mapStyle: fd.get("mapStyle"),
      tz: fd.get("tz"),
      listen: fd.get("listen"),
      port: Number(fd.get("port")),
      demo: bool("demo"),
      phoneMode: bool("phoneMode"),
      chatsToSd: bool("chatsToSd"),
      alertSound: bool("alertSound"),
      alertMyNodes: bool("alertMyNodes"),
      alertNewNodes: bool("alertNewNodes"),
      showControl: bool("showControl"),
      quietMin: Number(fd.get("quietMin")),
      silentHours: Number(fd.get("silentHours")),
      clearPassword: bool("clearPassword")
    };
    const pw = fd.get("password");
    if (pw) body.password = pw;
    send(body);
    toast("Saving settings", "");
  };
  $("#forget").onclick = () => send({ op: "forget" });
  $("#htag").onsubmit = (ev) => { ev.preventDefault(); send({ op: "channel", action: "hashtag", name: new FormData(ev.target).get("name") }); };
  $("#priv").onsubmit = (ev) => { ev.preventDefault(); send({ op: "channel", action: "private", name: new FormData(ev.target).get("name") }); };
  $("#pub").onclick = () => send({ op: "channel", action: "public" });
}

function show(name) {
  screen = name;
  history.replaceState(null, "", "#" + name);
  document.querySelectorAll("nav button").forEach((b) => b.classList.toggle("on", b.dataset.s === name));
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
document.querySelectorAll("nav button").forEach((b) => b.onclick = () => show(b.dataset.s));

async function boot() {
  const res = await fetch("/api/state");
  if (res.status === 401) {
    $("#login").classList.remove("hidden");
    return;
  }
  $("#login").classList.add("hidden");
  apply(await res.json());
  const nr = await fetch("/api/nodes");
  if (nr.ok) apply(await nr.json());
  connect();
}
function connect() {
  const proto = location.protocol === "https:" ? "wss" : "ws";
  ws = new WebSocket(proto + "://" + location.host + "/ws");
  ws.onmessage = (ev) => { try { apply(JSON.parse(ev.data)); } catch (e) {} };
  ws.onclose = () => setTimeout(connect, 1500);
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
if (["map", "feed", "chatter", "nodes", "mesh", "status", "settings"].includes(screen)) show(screen);
boot();
