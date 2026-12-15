#!/usr/bin/env python3
"""Open the demo desk in a headless browser and check two things without a reload:
every pushed event updates each view, and clicking each control changes the DOM.
"""
import base64
import json
import os
import socket
import struct
import subprocess
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT = 8794
URL = f"http://127.0.0.1:{PORT}/?ui=19#map"


def find_cdp():
    for port in (9222, 9399, 9333):
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{port}/json", timeout=0.4) as r:
                pages = json.load(r)
                return port, pages, None
        except Exception:
            continue
    return None, None, None

fails = []


def check(cond, msg):
    if not cond:
        fails.append(msg)
        print("FAIL", msg)
    else:
        print("ok", msg)


class CDP:
    def __init__(self, url):
        rest = url[len("ws://"):]
        hostport, path = rest.split("/", 1)
        host, port = hostport.split(":")
        self.s = socket.create_connection((host, int(port)))
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET /{path} HTTP/1.1\r\nHost: {hostport}\r\nUpgrade: websocket\r\n"
            f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
        )
        self.s.sendall(req.encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            buf += self.s.recv(4096)
        self.buf = buf.split(b"\r\n\r\n", 1)[1]
        self.n = 0
        self.s.settimeout(8)

    def call(self, method, **params):
        self.n += 1
        mid = self.n
        payload = json.dumps({"id": mid, "method": method, "params": params}).encode()
        mask = os.urandom(4)
        hdr = bytearray([0x81])
        ln = len(payload)
        if ln < 126:
            hdr.append(0x80 | ln)
        elif ln < 65536:
            hdr.append(0x80 | 126)
            hdr += struct.pack(">H", ln)
        else:
            hdr.append(0x80 | 127)
            hdr += struct.pack(">Q", ln)
        hdr += mask
        self.s.sendall(bytes(hdr) + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))
        while True:
            msg = self.recv()
            if msg.get("id") == mid:
                return msg

    def recv(self):
        while True:
            if len(self.buf) < 2:
                self.buf += self.s.recv(65536)
                continue
            op = self.buf[0] & 0x0F
            ln, hdr = self.buf[1] & 0x7F, 2
            if ln == 126:
                if len(self.buf) < 4:
                    self.buf += self.s.recv(65536)
                    continue
                ln, hdr = struct.unpack(">H", self.buf[2:4])[0], 4
            elif ln == 127:
                if len(self.buf) < 10:
                    self.buf += self.s.recv(65536)
                    continue
                ln, hdr = struct.unpack(">Q", self.buf[2:10])[0], 10
            masked = self.buf[1] & 0x80
            if masked:
                hdr += 4
            if len(self.buf) < hdr + ln:
                self.buf += self.s.recv(65536)
                continue
            data = bytearray(self.buf[hdr:hdr + ln])
            if masked:
                m = self.buf[hdr - 4:hdr]
                data = bytearray(b ^ m[i % 4] for i, b in enumerate(data))
            self.buf = self.buf[hdr + ln:]
            if op == 1:
                return json.loads(data)
            if op == 8:
                raise SystemExit("cdp closed")

    def ev(self, expr):
        r = self.call("Runtime.evaluate", expression=expr, returnByValue=True, awaitPromise=True)
        res = r.get("result", {}).get("result", {})
        if res.get("subtype") == "error" or "description" in res and res.get("type") == "object" and res.get("className") == "TypeError":
            raise RuntimeError(res.get("description"))
        if "exceptionDetails" in r.get("result", {}):
            d = r["result"]["exceptionDetails"]
            raise RuntimeError(d.get("text") or d)
        return res.get("value")


def wait_until(cdp, expr, seconds, label):
    end = time.time() + seconds
    last = None
    while time.time() < end:
        try:
            last = cdp.ev(expr)
        except RuntimeError:
            last = None
        if last:
            return last
        time.sleep(0.15)
    check(False, f"timeout {label}: {last!r}")
    return last


def main():
    os.chdir(ROOT)
    subprocess.run(["rm", "-rf", "/tmp/meshtop-ui-live"], check=False)
    server = subprocess.Popen(
        ["./build/meshtop-pi", "--demo", "--data", "/tmp/meshtop-ui-live", "--listen", "127.0.0.1",
         "--port", str(PORT), "--web", os.path.join(ROOT, "web")],
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )
    cdp_port, pages, _ = find_cdp()
    chrome = None
    chrome_log = None
    if cdp_port is None:
        chrome_log = open("/tmp/meshtop-ui-chrome.log", "w")
        cdp_port = 9333
        bin_ = "/usr/bin/google-chrome-stable"
        if not os.path.exists(bin_):
            bin_ = "google-chrome"
        chrome = subprocess.Popen(
            [bin_, "--headless=new", "--no-sandbox", "--disable-gpu", "--disable-dev-shm-usage",
             f"--remote-debugging-port={cdp_port}", f"--user-data-dir=/tmp/meshtop-ui-chrome-{os.getpid()}", "about:blank"],
            stdout=chrome_log, stderr=subprocess.STDOUT,
        )
    try:
        deadline = time.time() + 8
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/api/state", timeout=0.5) as r:
                    if r.status == 200:
                        break
            except Exception:
                time.sleep(0.1)
        else:
            err = server.stderr.read().decode()[-400:]
            raise SystemExit("server did not start\n" + err)
        if pages is None:
            deadline = time.time() + 20
            while time.time() < deadline:
                try:
                    with urllib.request.urlopen(f"http://127.0.0.1:{cdp_port}/json", timeout=0.5) as r:
                        pages = json.load(r)
                        break
                except Exception:
                    time.sleep(0.15)
            else:
                if chrome_log:
                    chrome_log.flush()
                tail = open("/tmp/meshtop-ui-chrome.log").read()[-500:] if chrome_log else ""
                raise SystemExit("chrome did not open a debug port\n" + tail)
        page = next(p for p in pages if p.get("type") == "page")
        cdp = CDP(page["webSocketDebuggerUrl"])
        cdp.call("Page.enable")
        cdp.call("Page.navigate", url=URL)
        # A reused browser keeps the last Clear nodes cutoff and map filter.
        # The demo server starts clean, so the page has to start clean too.
        shell = time.time() + 8
        while time.time() < shell:
            try:
                if cdp.ev("!!document.body"):
                    break
            except Exception:
                pass
            time.sleep(0.15)
        cdp.ev("try { localStorage.removeItem('meshtop-map-filter'); localStorage.removeItem('meshtop-live-filter'); localStorage.removeItem('meshtop-feed-open'); localStorage.removeItem('meshtop-live-menu'); localStorage.removeItem('meshtop-map-view'); } catch (e) {}")
        cdp.call("Page.reload", ignoreCache=True)
        time.sleep(0.8)
        wait_until(cdp, "document.querySelector('#pill') && document.querySelector('#pill').textContent === 'demo'", 15, "badge demo")
        navs = cdp.ev("performance.getEntriesByType('navigation').length")
        n1 = cdp.ev("document.querySelector('#ppm').dataset.now")
        time.sleep(0.9)
        n2 = cdp.ev("document.querySelector('#ppm').dataset.now")
        check(n1 and n2 and n1 != n2, f"header advances from the stream ({n1} -> {n2})")

        # Map traces and markers, including the clear control.
        wait_until(cdp, "Number(document.querySelector('#map').dataset.traces) > 0 && Number(document.querySelector('#map').dataset.nodes) > 0", 6, "map has traces and nodes")
        check(cdp.ev("!!document.querySelector('canvas.map-fx')") is True, "streak animation layer")
        primed = cdp.ev("(() => { var a = Number(document.querySelector('#map').dataset.anims)||0; var t = Number(document.querySelector('#map').dataset.traces)||0; return {a: a, t: t}; })()")
        check(primed and primed["t"] > primed["a"], f"lines already on the map do not replay ({primed})")
        opened = cdp.ev("(() => { var m = null; nodeMarkers.forEach(function (mk) { if (!m) m = mk; }); if (!m) return false; m.openPopup(); return !!document.querySelector('.leaflet-popup-content'); })()")
        check(cdp.ev("!!document.querySelector('.node-badge')") is True, "station type icon")
        check(cdp.ev("!!document.querySelector('.map-legend .leg-row')") is True, "map legend")
        check(opened is True, "node popup opens")
        tone = cdp.ev("(() => { var w = document.querySelector('.leaflet-popup-content-wrapper'); if (!w) return ''; var s = getComputedStyle(w); return s.backgroundColor + '|' + s.color; })()")
        check(tone and "20, 28, 38" in tone and "231, 238, 246" in tone, f"popup uses the dark theme ({tone})")
        time.sleep(1.2)
        check(cdp.ev("!!document.querySelector('.leaflet-popup-content')") is True, "node popup stays open across updates")
        cdp.ev("document.dispatchEvent(new KeyboardEvent('keydown', {key: 'Escape', code: 'Escape', keyCode: 27, which: 27, bubbles: true}))")
        check(cdp.ev("(() => { var open = false; nodeMarkers.forEach(function (m) { if (m.isPopupOpen && m.isPopupOpen()) open = true; }); return open; })()") is False, "esc closes the popup")
        picked = cdp.ev("""(() => {
          tracePick = {hops: []};
          paintTracePick();
          var n = (nodes || []).find(function (x) { return x[2] === 'repeater' && nodeMarkers.get(x[0]); });
          if (!n) return {missing: true};
          onTraceMarker(n[0]);
          var badge = document.querySelector('.node-badge.trace-on .trace-hopnum');
          var once = {num: badge && badge.textContent, hops: tracePick.hops.length, glyph: !(badge && badge.parentElement.querySelector('svg'))};
          onTraceMarker(n[0]);
          var againEl = document.querySelector('.node-badge.trace-on .trace-hopnum');
          var again = {num: againEl && againEl.textContent, hops: tracePick.hops.length};
          document.getElementById('traceundo').click();
          document.getElementById('traceundo').click();
          var gone = !document.querySelector('.node-badge.trace-on') && tracePick.hops.length === 0 && !document.querySelector('.trace-num');
          tracePick = null;
          paintTracePick();
          drawNodes();
          var one = parseTracePaste('3d,3f,6f,97,0f,e3,f3,e3,0f,97,6f,3f,3d');
          var two = parseTracePaste('3d92,3f89,6fe4,97e7,e351,97e7,6fe4,3f89,3d92');
          var three = parseTracePaste('3d92a1,3f8902,6fe403,97e704,e35105,97e704,6fe403,3f8902,3d92a1');
          var mixed = parseTracePaste('3d,3d92');
          var spaced = parseTracePaste('3D\\n3f 6f');
          return {missing: false, once: once, again: again, gone: gone, one: one.hops.length, two: two.hops.length, three: three.hops.length, mixed: mixed.error || '', spaced: spaced.hops.length};
        })()""")
        check(picked and not picked.get("missing") and picked.get("once", {}).get("num") == "1" and picked.get("once", {}).get("hops") == 1 and picked.get("once", {}).get("glyph") is True
              and picked.get("again", {}).get("num") == "1,2" and picked.get("again", {}).get("hops") == 2 and picked.get("gone") is True,
              f"trace map click puts the hop number on the icon, and a second click of the same repeater shows both ({picked})")
        check(picked and picked.get("one") == 13 and picked.get("two") == 9 and picked.get("three") == 9 and picked.get("mixed") and picked.get("spaced") == 3,
              f"pasted 1-byte, 2-byte, and 3-byte traces parse ({picked})")
        check(cdp.ev("!!document.querySelector('#mapfilter')") is True, "map filter panel")
        zoom = cdp.ev("""(() => {
          var before = map.getZoom();
          var center = map.getCenter();
          map.setZoom(Math.round(before) + 0.25, {animate: false});
          var z = map.getZoom();
          var fx = map.getPane('fx');
          var paths = map.getPane('paths');
          var marker = map.getPane('markerPane');
          var aligned = fx && paths && marker && getComputedStyle(fx).transform === getComputedStyle(paths).transform
            && getComputedStyle(paths).transform === getComputedStyle(marker).transform;
          var wasPaths = mapF.paths;
          mapF.paths = false;
          drawStreaks();
          var cleared = true;
          var canvas = document.querySelector('canvas.map-fx');
          if (canvas) {
            var ctx = canvas.getContext('2d');
            var pix = ctx.getImageData(0, 0, canvas.width, canvas.height).data;
            for (var i = 3; i < pix.length; i += 4) if (pix[i]) { cleared = false; break; }
          }
          mapF.paths = wasPaths;
          drawStreaks();
          map.setView(center, before, {animate: false});
          var stored = JSON.parse(localStorage.getItem('meshtop-map-view') || 'null');
          return {snap: map.options.zoomSnap, delta: map.options.zoomDelta, wheel: map.options.wheelPxPerZoomLevel, z: z, aligned: aligned, cleared: cleared, stored: stored && stored.zoom};
        })()""")
        check(zoom and zoom["snap"] == 0.25 and zoom["delta"] == 0.5 and zoom["wheel"] == 120
              and abs(zoom["z"] - round(zoom["z"] * 4) / 4) < 1e-6 and zoom["aligned"] and zoom["cleared"]
              and isinstance(zoom.get("stored"), (int, float)),
              f"fractional zoom stays aligned and is remembered ({zoom})")
        live = cdp.ev("""(() => {
          var saved = S.feed;
          var savedCh = S.radio && S.radio.channels;
          S.feed = [
            {ts:1, group:'CHANNEL', label:'CHANNEL', who:'Ada', txt:'#Public: hello pub', obs:'', hops:1, snr:1, src:'radio', pts:[[41.88,-87.63],[41.89,-87.64]]},
            {ts:2, group:'CHANNEL', label:'CHANNEL', who:'Bob', txt:'#hamradio: cq', obs:'', hops:2, snr:1, src:'radio', pts:[[41.88,-87.63],[41.89,-87.64]]},
            {ts:10, group:'CHANNEL', label:'CHANNEL', who:'ScopePub', txt:'#Public: from scope', obs:'', hops:1, snr:1, src:'corescope', pts:[[41.88,-87.63],[41.89,-87.64]]},
            {ts:11, group:'CHANNEL', label:'CHANNEL', who:'Far', txt:'#hamradio: far out', obs:'', hops:1, snr:1, src:'radio', pts:[[47.6,-122.3],[47.7,-122.4]]},
            {ts:3, group:'CHANNEL', label:'CHANNEL', who:'Cara', txt:'#utah: no', obs:'', hops:1, snr:1, src:'corescope', pts:[[41.88,-87.63],[41.89,-87.64]]},
            {ts:4, group:'ADVERT', label:'ADVERT', who:'Dan', txt:'', obs:'', hops:0, snr:1, src:'radio', pts:[[41.88,-87.63],[41.9,-87.7]]},
            {ts:5, group:'CONTROL', label:'ACK', who:'Eve', txt:'', obs:'', hops:1, snr:1, src:'radio', pts:[[41.88,-87.63],[41.89,-87.64]]},
            {ts:6, group:'CONTROL', label:'DATA', who:'Fay', txt:'blob', obs:'', hops:1, snr:1, src:'corescope', pts:[[41.88,-87.63],[41.89,-87.64]]},
            {ts:7, group:'DM', label:'DM', who:'Gil', txt:'hi', obs:'', hops:1, snr:1, src:'radio', pts:[[47.6,-122.3],[47.7,-122.4]]},
            {ts:8, group:'CONTROL', label:'REQ', who:'Rex', txt:'req', obs:'', hops:1, snr:1, src:'radio', pts:[[41.88,-87.63],[41.89,-87.64]]}
          ];
          if (!S.radio) S.radio = {};
          S.radio.channels = [{idx:0, name:'Public'}, {idx:1, name:'#hamradio'}, {idx:2, name:'#utah'}];
          liveMenuOpen = true;
          liveChOpen = true;
          liveF = defaultLiveFilter();
          saveLiveFilter();
          refreshMapLive();
          var names = Array.from(document.querySelectorAll('#livechlist [data-ch]')).map(function (el) { return el.dataset.ch; });
          var radioFirst = names.indexOf('Public') === 0 && names.indexOf('Public') < names.indexOf('#hamradio');
          function row(name) {
            var found = null;
            document.querySelectorAll('#livechlist [data-ch]').forEach(function (el) { if (el.dataset.ch === name) found = el; });
            return found;
          }
          var pub = row('Public');
          var ham = row('#hamradio');
          pub.click();
          ham.click();
          var header = document.getElementById('feedtoggle').textContent;
          var rows = document.getElementById('liverows').textContent;
          pub.dataset.keep = 'stay';
          S.feed.push({ts:9, group:'CHANNEL', label:'CHANNEL', who:'New', txt:'#Public: later', obs:'', hops:1, snr:1, src:'radio', pts:[[41.88,-87.63],[41.89,-87.64]]});
          lastPaintAt = 0;
          selectOpen = false;
          pointerDown = false;
          lastTypeAt = 0;
          requestPaint();
          var still = document.body.contains(pub) && pub.dataset.keep === 'stay';
          var later = document.getElementById('liverows').textContent.indexOf('later') >= 0;
          var stored = JSON.parse(localStorage.getItem('meshtop-live-filter') || '{}');
          document.querySelector('#livetypes button[data-lt="advert"]').click();
          var withAdv = document.getElementById('liverows').textContent.indexOf('Dan') >= 0;
          var hdr2 = document.getElementById('feedtoggle').textContent;
          document.querySelector('#livetypes button[data-lt="advert"]').click();
          document.querySelector('#livesrc button[data-src="radio"]').click();
          var radioOnly = document.getElementById('liverows').textContent;
          var rad = document.getElementById('liveradius');
          rad.checked = true;
          rad.dispatchEvent(new Event('change', {bubbles:true}));
          var inRad = document.getElementById('liverows').textContent;
          liveF = loadLiveFilter();
          var roundTrip = selectedChannels().join('|');
          var prow = document.querySelector('#livechlist [data-ch="Public"]');
          var ib = prow.querySelector('.tick').getBoundingClientRect();
          var sb = prow.querySelector('.nm').getBoundingClientRect();
          var sameLine = Math.abs(ib.top - sb.top) < 8 && ib.right <= sb.left + 8;
          function boxOf(el) { return el ? el.getBoundingClientRect() : null; }
          function hit(a, b) {
            if (!a || !b || a.width < 1 || b.width < 1) return false;
            return a.left < b.right - 1 && a.right > b.left + 1 && a.top < b.bottom - 1 && a.bottom > b.top + 1;
          }
          var pop = boxOf(document.getElementById('livefilter'));
          var head = boxOf(document.getElementById('feedtoggle'));
          var zoom = boxOf(document.querySelector('.leaflet-control-zoom'));
          var filt = boxOf(document.getElementById('mapfilterbtn'));
          var mapb = boxOf(document.getElementById('mapwrap'));
          var inside = head.top >= mapb.top && head.bottom <= mapb.bottom + 1 && pop.top >= head.bottom - 4 && pop.left >= mapb.left - 1 && pop.right <= mapb.right + 1;
          var clear = !hit(zoom, head) && !hit(zoom, pop) && !hit(filt, head) && !hit(filt, pop);
          var chip = (document.getElementById('livechchips') || {}).textContent || '';
          var collapsedHdr = '';
          document.dispatchEvent(new KeyboardEvent('keydown', {key: 'Escape', bubbles: true}));
          var collapsed = document.getElementById('mapfeed').classList.contains('menu-open') === false;
          var rowsStay = !!document.getElementById('liverows');
          collapsedHdr = document.getElementById('feedtoggle').textContent;
          var remembered = localStorage.getItem('meshtop-live-menu') === '0';
          document.getElementById('feedtoggle').click();
          var opened = document.getElementById('mapfeed').classList.contains('menu-open') === true;
          S.feed = saved;
          S.radio.channels = savedCh;
          liveF = defaultLiveFilter();
          setLiveMenu(false);
          try { localStorage.removeItem('meshtop-live-filter'); localStorage.removeItem('meshtop-live-menu'); } catch (e) {}
          refreshMapLive();
          return {
            names: names, header: header, hasPub: rows.indexOf('hello pub') >= 0, hasHam: rows.indexOf('cq') >= 0,
            noUtah: rows.indexOf('#utah') < 0 && rows.indexOf('Cara') < 0, noDan: rows.indexOf('Dan') < 0,
            noAck: rows.indexOf('Eve') < 0, noReq: rows.indexOf('Rex') < 0, still: still, later: later,
            channels: stored.channels, withAdv: withAdv, hdr2: hdr2,
            radioHidesScope: radioOnly.indexOf('from scope') < 0 && radioOnly.indexOf('hello pub') >= 0,
            radiusHidesFar: inRad.indexOf('far out') < 0 && inRad.indexOf('cq') >= 0,
            roundTrip: roundTrip, sameLine: sameLine, inside: inside, clear: clear, radioFirst: radioFirst,
            pop: pop && {t: pop.top, b: pop.bottom, h: pop.height}, map: mapb && {t: mapb.top, b: mapb.bottom, h: mapb.height},
            chip: chip, collapsed: collapsed, rowsStay: rowsStay, collapsedHdr: collapsedHdr, remembered: remembered, opened: opened
          };
        })()""")
        check(live and live["hasPub"] and live["hasHam"] and live["noUtah"] and live["noDan"] and live["noAck"] and live["noReq"]
              and live["header"] == "Live ▴ · 1 type · Public, #hamradio" and live["still"] and live["later"] and live["withAdv"]
              and "Public" in (live.get("channels") or []) and "#hamradio" in (live.get("channels") or [])
              and "Public" in (live.get("names") or []) and "#hamradio" in (live.get("names") or []) and "#utah" in (live.get("names") or [])
              and live.get("radioFirst") and "2 types" in (live.get("hdr2") or "") and live.get("radioHidesScope") and live.get("radiusHidesFar")
              and live.get("roundTrip") == "Public|#hamradio"
              and live.get("sameLine") and live.get("inside") and live.get("clear")
              and "Public" in (live.get("chip") or "") and live.get("collapsed") and live.get("rowsStay")
              and live.get("collapsedHdr", "").startswith("Live ▾") and live.get("remembered") and live.get("opened"),
              f"ticking Public and #hamradio shows only those channel rows ({live})")
        above = cdp.ev("""(() => {
          var paths = map.getPane('paths');
          var markers = map.getPane('markerPane');
          if (!paths || !markers) return null;
          var pz = Number(getComputedStyle(paths).zIndex);
          var mz = Number(getComputedStyle(markers).zIndex);
          return {pz: pz, mz: mz, pe: getComputedStyle(paths).pointerEvents};
        })()""")
        check(above and above["pz"] > above["mz"] and above["pe"] == "none", f"path lines sit above markers and stay click-through ({above})")
        dot = cdp.ev("""(() => {
          var fx = map.getPane('fx');
          var paths = map.getPane('paths');
          var mid = animProgress(2, 0.25);
          return {
            fz: fx ? Number(getComputedStyle(fx).zIndex) : 0,
            pz: paths ? Number(getComputedStyle(paths).zIndex) : 0,
            whole: mid.whole,
            partial: mid.partial,
            frac: mid.frac
          };
        })()""")
        check(dot and dot["fz"] > dot["pz"] and dot["whole"] == 0 and dot["partial"] is True and dot["frac"] > 0.4 and dot["frac"] < 0.6,
              f"the moving dot traces a path instead of drawing it all at once ({dot})")
        travel = cdp.ev("""(() => {
          var localSeg = [{a:{lat:40.60,lon:-112.46}, b:{lat:40.70,lon:-112.40}}];
          var g = geomKeyFromSegs(localSeg);
          var same = geomKeyFromSegs([{a:{lat:40.60,lon:-112.46}, b:{lat:40.70,lon:-112.40}}]);
          var had = settledGeoms.has(g);
          settledGeoms.add(g);
          var blocked = settledGeoms.has(same);
          if (!had) settledGeoms.delete(g);
          var runs = segmentRuns([
            {a:{lat:40,lon:-112}, b:{lat:40.1,lon:-112}},
            {a:{lat:47,lon:-122}, b:{lat:47.1,lon:-122}}
          ]);
          var joined = segmentRuns([
            {a:{lat:40,lon:-112}, b:{lat:40.1,lon:-112}},
            {a:{lat:40.1,lon:-112}, b:{lat:40.2,lon:-112}}
          ]);
          var local = animDuration(localSeg);
          var wasatch = animDuration([{a:{lat:40.60,lon:-112.46}, b:{lat:42.90,lon:-112.46}}]);
          var cross = animDuration([{a:{lat:40.60,lon:-112.46}, b:{lat:47.60,lon:-122.33}}]);
          var legsOk = paintLegs.toString().indexOf("paintSegs(a, prog") >= 0;
          var saved = mapF.radius;
          var tok = traceFilterToken();
          mapF.radius = saved === "all" ? "area" : "all";
          var tok2 = traceFilterToken();
          mapF.radius = saved;
          return {blocked: blocked, runs: runs.length, joined: joined.length, local: local, wasatch: wasatch, cross: cross, legsOk: legsOk, filter: tok !== tok2};
        })()""")
        check(travel and travel["blocked"] is True and travel["runs"] == 2 and travel["joined"] == 1,
              f"one settled geometry, and a gap is not one continuous hop ({travel})")
        check(travel and travel["local"] < travel["wasatch"] and travel["wasatch"] > 4200 and travel["cross"] > travel["wasatch"] and travel["cross"] <= 20000,
              f"trace time follows hop length ({travel})")
        check(travel and travel["legsOk"] is True and travel["filter"] is True,
              f"paintLegs passes progress, and a filter change is a new trace generation ({travel})")
        inv = cdp.ev("(() => { var nodes = Number(document.querySelector('#map').dataset.nodes)||0; var paths = Number(document.querySelector('#map').dataset.traces)||0; return {nodes: nodes, paths: paths}; })()")
        check(inv and (inv["paths"] == 0 or inv["nodes"] > 0), f"paths are not drawn with zero markers ({inv})")
        leaked = cdp.ev("""(() => {
          var c = (S && S.center) || [0, 0];
          shownPts.push({lat: c[0], lon: c[1]});
          shownKeys.add('near');
          var segs = pathSegments({src: 'demo', ts: Date.now(), legs: [
            {lat: c[0], lon: c[1], key: 'near', name: 'here'},
            {lat: 47.6, lon: -122.33, key: 'far', name: 'Seattle'}
          ]});
          var outside = segs.some(function (s) {
            return Math.abs(s.a.lat - c[0]) > 2 || Math.abs(s.b.lat - c[0]) > 2;
          });
          if (typeof drawNodes === 'function') drawNodes();
          return {n: segs.length, outside: outside};
        })()""")
        check(leaked and leaked["n"] == 0 and leaked["outside"] is False, f"inside radius does not draw a line to Washington ({leaked})")
        heard_path = cdp.ev("""(() => {
          var saved = mapF.radius;
          mapF.radius = "area";
          var c = (S && S.center) || [0, 0];
          var legs = [
            {lat: c[0] + 3, lon: c[1], key: "tigard", name: "Tigard"},
            {lat: c[0], lon: c[1], key: "bk", name: "BK"}
          ];
          var radio = pathSegments({src: "radio", ts: Date.now(), obs: "Brian", legs: legs});
          var scope = pathSegments({src: "corescope", ts: Date.now(), obs: "Shad Obs", legs: legs});
          var far = radio.some(function (s) { return Math.abs(s.a.lat - c[0]) > 2 || Math.abs(s.b.lat - c[0]) > 2; });
          mapF.radius = saved;
          if (typeof drawNodes === "function") drawNodes();
          return {radio: radio.length, far: far, scope: scope.length};
        })()""")
        check(heard_path and heard_path["radio"] == 1 and heard_path["far"] is True and heard_path["scope"] == 0,
              f"a radio-heard path keeps hops outside the radius; CoreScope does not ({heard_path})")
        matrix = cdp.ev("""(() => {
          var saved = {radius: mapF.radius, source: mapF.source, paths: mapF.paths, radioPaths: mapF.radioPaths, feed: S.feed, nodes: nodes};
          var c = (S && S.center) || [40.6, -112.46];
          var now = (S && S.now) || Date.now();
          var origin = "f".repeat(64), near = "a".repeat(64), scopeFar = "b".repeat(64), heardFar = "c".repeat(64);
          nodes = [
            [near, "Tooele", "repeater", c[0], c[1], now, "radio", 0],
            [origin, "Daniel", "repeater", c[0] + 3, c[1], 0, "path", 0],
            [heardFar, "LocalFar", "repeater", c[0] + 2.2, c[1], now, "radio", 0],
            [scopeFar, "Seattle", "repeater", c[0] + 4, c[1], 0, "corescope", now]
          ];
          var radio = {src: "radio", ts: now, obs: "Brian", legs: [
            {lat: c[0] + 3, lon: c[1], key: origin, name: "Daniel"},
            {lat: c[0] + 2.2, lon: c[1], key: heardFar, name: "LocalFar"},
            {lat: c[0], lon: c[1], key: near, name: "Tooele"}
          ], pts: [[c[0] + 3, c[1]], [c[0] + 2.2, c[1]], [c[0], c[1]]]};
          var scope = {src: "corescope", ts: now, obs: "Shad Obs", legs: [
            {lat: c[0] + 4, lon: c[1], key: scopeFar, name: "Seattle"},
            {lat: c[0], lon: c[1], key: near, name: "Tooele"}
          ], pts: [[c[0] + 4, c[1]], [c[0], c[1]]]};
          S.feed = [radio, scope];
          mapF.paths = true;
          mapF.radioPaths = false;
          function badgeOf(key) {
            var m = nodeMarkers.get(key);
            var b = m && m._icon && m._icon.querySelector(".node-badge");
            if (!b) return "";
            if (b.classList.contains("scope-only")) return "scope";
            if (b.classList.contains("path-only")) return "path";
            return "solid";
          }
          function snap(source, radius) {
            mapF.source = source;
            mapF.radius = radius;
            drawNodes();
            var segs = pathSegments(radio);
            return {
              origin: badgeOf(origin), heard: badgeOf(heardFar), scope: badgeOf(scopeFar),
              radioFar: segs.some(function (s) { return Math.abs(s.a.lat - c[0]) > 2 || Math.abs(s.b.lat - c[0]) > 2; }),
              scopeSeg: pathSegments(scope).length
            };
          }
          var out = {radioArea: snap("radio", "area"), radioAll: snap("radio", "all"), bothAll: snap("both", "all"), bothArea: snap("both", "area")};
          mapF.radius = saved.radius; mapF.source = saved.source; mapF.paths = saved.paths; mapF.radioPaths = saved.radioPaths;
          S.feed = saved.feed; nodes = saved.nodes;
          drawNodes();
          return out;
        })()""")
        ra, rl, ba, br = (matrix or {}).get("radioArea"), (matrix or {}).get("radioAll"), (matrix or {}).get("bothAll"), (matrix or {}).get("bothArea")
        check(ra and ra["origin"] == "path" and ra["heard"] == "solid" and ra["scope"] == "" and ra["radioFar"] is True and ra["scopeSeg"] == 0,
              f"Radio-heard + Inside radius keeps the full path and origin, not CoreScope ({ra})")
        check(rl and rl["origin"] == "path" and rl["heard"] == "solid" and rl["scope"] == "" and rl["radioFar"] is True and rl["scopeSeg"] == 0,
              f"Radio-heard + Everywhere is still only radio traffic ({rl})")
        check(ba and ba["origin"] == "path" and ba["heard"] == "solid" and ba["scope"] == "scope" and ba["radioFar"] is True and ba["scopeSeg"] == 1,
              f"Radio + CoreScope + Everywhere draws both full paths ({ba})")
        check(br and br["origin"] == "path" and br["heard"] == "solid" and br["scope"] == "" and br["radioFar"] is True and br["scopeSeg"] == 0,
              f"Radio + CoreScope + Inside radius clips CoreScope and keeps the radio path ({br})")
        check(cdp.ev("document.querySelectorAll('.leaflet-marker-icon .node-badge.scope-only').length > 0") is True, "corescope markers are ringed")
        check(cdp.ev("document.querySelectorAll('.leaflet-marker-icon .node-badge:not(.scope-only)').length > 0") is True, "radio markers stay solid")
        before_radio = cdp.ev("Number(document.querySelector('#map').dataset.traces)")
        cdp.ev("var p=document.querySelector('#mapradio'); if (p && !p.checked) p.click();")
        after_radio = cdp.ev("Number(document.querySelector('#map').dataset.traces)")
        check(isinstance(before_radio, int) and before_radio > 0 and after_radio == 0, f"radio paths only hides other routes ({before_radio} -> {after_radio})")
        cdp.ev("var p=document.querySelector('#mapradio'); if (p && p.checked) p.click();")
        wait_until(cdp, "document.querySelectorAll('.leaflet-marker-icon [data-kind=repeater]').length > 0", 8, "repeater markers")
        before_r = cdp.ev("document.querySelectorAll('.leaflet-marker-icon [data-kind=repeater]').length")
        cdp.ev("document.querySelector('#mapfilterbtn').click()")
        cdp.ev("document.querySelector('#mapfilter [data-kind=repeater]').click()")
        after_r = cdp.ev("document.querySelectorAll('.leaflet-marker-icon [data-kind=repeater]').length")
        check(isinstance(before_r, int) and before_r > 0 and after_r == 0, f"filter hides repeaters ({before_r} -> {after_r})")
        cdp.ev("document.querySelector('#mapfilter [data-kind=repeater]').click()")
        after = cdp.ev("(() => { const before = {t: Number(document.querySelector('#map').dataset.traces), n: Number(document.querySelector('#map').dataset.nodes)}; document.querySelector('#clearTraces').click(); const now = {t: Number(document.querySelector('#map').dataset.traces), n: Number(document.querySelector('#map').dataset.nodes)}; return {before, now}; })()")
        before, after = after["before"], after["now"]
        check(after["t"] == 0 and after["n"] == before["n"] and after["n"] > 0,
              f"clear traces drops paths ({before['t']} -> {after['t']}) and keeps {after['n']} markers")
        check(cdp.ev("document.querySelector('#map').classList.contains('leaflet-container') && document.querySelector('#map').dataset.mapAlive === '1'") is True,
              "map layer stays mounted after clear")
        wait_until(cdp, "Number(document.querySelector('#map').dataset.traces) >= 1", 8, "a new trace draws after clear")
        wait_until(cdp, "Number(S.traceClearAt) > 0", 4, "clear is saved on the Pi")
        fresh = cdp.ev("(() => { var cut = Number(S.traceClearAt); var old = (S.feed || []).filter(r => r.pts && r.pts.length >= 2 && r.ts <= cut).length; var neu = (S.feed || []).filter(r => r.pts && r.pts.length >= 2 && r.ts > cut).length; return {cut: cut, old: old, neu: neu, drawn: Number(document.querySelector('#map').dataset.traces)}; })()")
        check(fresh and fresh["old"] == 0 and fresh["neu"] >= 1 and fresh["drawn"] >= 1,
              f"only lines newer than the clear are drawn ({fresh})")
        cdp.call("Page.reload", ignoreCache=True)
        time.sleep(0.6)
        wait_until(cdp, "typeof S !== 'undefined' && document.querySelector('#pill') && document.querySelector('#pill').textContent === 'demo' && document.querySelector('#map') && document.querySelector('#map').dataset.mapAlive === '1' && S && Number(S.traceClearAt) > 0", 12, "map reloads with the saved clear")
        navs = cdp.ev("performance.getEntriesByType('navigation').length")
        back = cdp.ev("(() => { var cut = Number(S && S.traceClearAt); var old = (S.feed || []).filter(r => r.pts && r.pts.length >= 2 && r.ts <= cut).length; return {cut: cut, old: old, drawn: Number(document.querySelector('#map').dataset.traces || 0)}; })()")
        check(back and back["cut"] > 0 and back["old"] == 0 and back["drawn"] >= 1,
              f"reload does not restore lines from before the clear ({back})")

        before_nodes = cdp.ev("Number(document.querySelector('#map').dataset.nodes)")
        cdp.ev("document.querySelector('#clearNodes').click()")
        cleared = cdp.ev("(() => { var cut = Number(S && S.nodeClearAt) || 0; var stale = 0; nodeMarkers.forEach(function (m, key) { var n = (nodes || []).find(function (x) { return x[0] === key; }); var t = n ? Math.max(Number(n[5]) || 0, Number(n[7]) || 0) : 0; if (n && t <= cut) stale++; }); return {now: Number(document.querySelector('#map').dataset.nodes), cut: cut, stale: stale}; })()")
        check(isinstance(before_nodes, int) and before_nodes > 0 and cleared and cleared["cut"] > 0 and cleared["stale"] == 0 and cleared["now"] < before_nodes,
              f"clear nodes hides markers heard before the click ({before_nodes} -> {cleared})")
        time.sleep(1.3)
        held_nodes = cdp.ev("(() => { var cut = Number(S && S.nodeClearAt) || 0; var stale = 0; nodeMarkers.forEach(function (m, key) { var n = (nodes || []).find(function (x) { return x[0] === key; }); var t = n ? Math.max(Number(n[5]) || 0, Number(n[7]) || 0) : 0; if (n && t <= cut) stale++; }); return {cut: cut, stale: stale, shown: nodeMarkers.size}; })()")
        check(held_nodes and held_nodes["cut"] > 0 and held_nodes["stale"] == 0, f"pushes do not restore cleared nodes ({held_nodes})")
        cdp.ev("var h=document.querySelector('#mapheard'); if (h) { h.value='1h'; h.dispatchEvent(new Event('change', {bubbles:true})); }")
        widened = cdp.ev("(() => { var cut = Number(S && S.nodeClearAt) || 0; var stale = 0; nodeMarkers.forEach(function (m, key) { var n = (nodes || []).find(function (x) { return x[0] === key; }); var t = n ? Math.max(Number(n[5]) || 0, Number(n[7]) || 0) : 0; if (n && t <= cut) stale++; }); var stat = (document.querySelector('#mapstat') || {}).textContent || ''; var shown = Number(document.querySelector('#map').dataset.nodes) || 0; return {cut: cut, stale: stale, shown: shown, stat: stat}; })()")
        check(widened and widened["cut"] > 0 and widened["stale"] == 0 and widened["stat"].startswith(str(widened["shown"]) + " nodes · "),
              f"heard window does not undo the clear ({widened})")
        cdp.call("Page.reload", ignoreCache=True)
        time.sleep(0.6)
        wait_until(cdp, "typeof S !== 'undefined' && document.querySelector('#pill') && document.querySelector('#pill').textContent === 'demo' && S && Number(S.nodeClearAt) > 0 && document.querySelector('#map') && document.querySelector('#map').dataset.mapAlive === '1'", 12, "reload keeps the node clear")
        reloaded_nodes = cdp.ev("(() => { var cut = Number(S && S.nodeClearAt) || 0; var stale = 0; nodeMarkers.forEach(function (m, key) { var n = (nodes || []).find(function (x) { return x[0] === key; }); var t = n ? Math.max(Number(n[5]) || 0, Number(n[7]) || 0) : 0; if (n && t <= cut) stale++; }); return {cut: cut, stale: stale}; })()")
        check(reloaded_nodes and reloaded_nodes["cut"] > 0 and reloaded_nodes["stale"] == 0, f"reload does not restore cleared nodes ({reloaded_nodes})")

        check("path" in (cdp.ev("document.querySelector('#mapstat') && document.querySelector('#mapstat').textContent") or ""), "map shows the path counter")
        cdp.ev("var p=document.querySelector('#mappaths'); if (p && p.checked) p.click();")
        wait_until(cdp, "Number(document.querySelector('#map').dataset.traces) === 0 && streakAnims.length === 0", 4, "path lines off clears the map")
        check(cdp.ev("Number(document.querySelector('#map').dataset.traces)") == 0, "path lines toggle hides every path")
        cdp.ev("var p=document.querySelector('#mappaths'); if (p && !p.checked) p.click();")
        # Clear nodes hid the hops, so a line must not come back until two markers are visible.
        markers_now = cdp.ev("Number(document.querySelector('#map').dataset.nodes)")
        if isinstance(markers_now, int) and markers_now >= 2:
            wait_until(cdp, "Number(document.querySelector('#map').dataset.traces) > 0", 6, "path lines on draws routes")
        else:
            time.sleep(0.5)
            check(cdp.ev("Number(document.querySelector('#map').dataset.traces)") == 0,
                  "path lines stay clear when fewer than two markers are visible")
        cdp.ev("show('activity')")
        cdp.ev("var b=document.querySelector('#actview button[data-av=raw]'); if (b) b.click();")
        wait_until(cdp, "document.querySelectorAll('.raw-row').length", 6, "raw packet row")
        check(cdp.ev("document.querySelector('#view h2').textContent") == "Activity", "packets tab")
        check(cdp.ev("document.querySelector('#rawchips button[data-radius]').textContent") == "In Radius", "in radius filter is on the packets bar")
        area = cdp.ev("""(() => {
          var grantsville = [40.60, -112.46];
          var seattle = [47.60, -122.33];
          var entered = [[47.60, -122.33], [40.66, -112.42]];
          var stayed = [[47.60, -122.33], [47.70, -122.20]];
          return {
            hopIn: packetTouchesRadius(entered, grantsville, 60),
            originOnly: packetTouchesRadius(entered, grantsville, 60) && entered[0][0] > 47,
            allOut: packetTouchesRadius(stayed, grantsville, 60),
            followCenter: packetTouchesRadius(stayed, seattle, 40),
            followRadius: packetTouchesRadius(entered, grantsville, 2),
            moved: packetTouchesRadius(entered, [39.0, -104.9], 80)
          };
        })()""")
        check(area and area["hopIn"] is True and area["allOut"] is False and area["followCenter"] is True and area["followRadius"] is False and area["moved"] is False,
              f"in radius follows the current center and radius, and keeps a path that enters ({area})")
        n_pk = cdp.ev("document.querySelectorAll('.raw-row').length")
        time.sleep(1.2)
        n_pk2 = cdp.ev("document.querySelectorAll('.raw-row').length")
        check(isinstance(n_pk, int) and isinstance(n_pk2, int) and n_pk > 0 and n_pk2 >= n_pk, f"packet list does not clear itself ({n_pk} -> {n_pk2})")
        cdp.ev("document.querySelector('#rawpause').click()")
        held = cdp.ev("document.querySelectorAll('.raw-row').length")
        check(cdp.ev("document.querySelector('#rawpause').textContent") == "Resume", "pause freezes the packet list")
        time.sleep(0.8)
        held2 = cdp.ev("document.querySelectorAll('.raw-row').length")
        check(held2 == held and held > 0, f"pause keeps the rows on screen ({held} -> {held2})")
        cdp.ev("document.querySelector('#rawpause').click()")
        cdp.ev("""(() => {
          var q = document.getElementById('rawq');
          q.focus();
          q.value = 'zzzz-no-such-packet';
          q.dispatchEvent(new Event('input', {bubbles:true}));
          return true;
        })()""")
        time.sleep(0.35)
        search = cdp.ev("""(() => {
          var q = document.getElementById('rawq');
          var count = (document.getElementById('rawcount') || {}).textContent || '';
          var rows = document.querySelectorAll('.raw-row').length;
          var note = (document.querySelector('#view .muted') || {}).textContent || '';
          q.dispatchEvent(new KeyboardEvent('keydown', {key:'Escape', bubbles:true}));
          return {focused: document.activeElement === q, count: count, rows: rows, note: note.indexOf('120 radio') >= 0, cleared: q.value === '' && rawQuery === ''};
        })()""")
        check(search and search["rows"] == 0 and "0 matches" in search["count"] and search["note"] and search["cleared"] and search["focused"],
              f"packet search filters this list and escape clears it ({search})")
        cdp.ev("show('activity')")
        cdp.ev("var b=document.querySelector('#actview button[data-av=summary]'); if (b) b.click();")
        check(cdp.ev("document.querySelector('.sort-drop[data-sort=feed]').value") == "desc", "feed starts newest first")
        cdp.ev("(() => { var s=document.querySelector('.sort-drop[data-sort=feed]'); s.value='asc'; s.dispatchEvent(new Event('change', {bubbles:true})); return true; })()")
        check(cdp.ev("document.querySelector('.sort-drop[data-sort=feed]').value") == "asc", "feed sort flips to oldest first")
        check(cdp.ev("localStorage.getItem('meshtop-sort-feed')") == "asc", "feed sort is remembered")
        cdp.ev("(() => { var s=document.querySelector('.sort-drop[data-sort=feed]'); s.value='desc'; s.dispatchEvent(new Event('change', {bubbles:true})); return true; })()")
        cdp.ev("document.querySelector('nav button[data-s=map]').click()")

        # Feed filters are multi-select and the list itself moves.
        cdp.ev("show('activity')")
        cdp.ev("var b=document.querySelector('#actview button[data-av=summary]'); if (b) b.click();")
        check(cdp.ev("document.querySelector('#view h2') && document.querySelector('#view h2').textContent") == "Activity", "feed tab shows")
        check(cdp.ev("document.querySelectorAll('#filters button[data-g]').length") == 6, "six feed filters")
        wait_until(cdp, "document.querySelectorAll('#feedlist .feed-item').length > 0", 4, "feed list has rows")
        snap = cdp.ev("document.querySelector('#feedlist').innerText.slice(0, 120)")
        advert = cdp.ev("(() => { document.querySelector('#filters button[data-g=ADVERT]').click(); return document.querySelector('#filters button[data-g=ADVERT]').classList.contains('on'); })()")
        check(advert is False, "ADVERT turns off immediately")
        time.sleep(0.8)
        check(cdp.ev("document.querySelector('#filters button[data-g=ADVERT]').classList.contains('on')") is False, "ADVERT stays off after the push")
        control = cdp.ev("(() => { document.querySelector('#filters button[data-g=CONTROL]').click(); return document.querySelector('#filters button[data-g=CONTROL]').classList.contains('on'); })()")
        check(control is True, "CONTROL turns on immediately")
        moved = False
        end = time.time() + 4
        while time.time() < end:
            cur = cdp.ev("document.querySelector('#feedlist').innerText.slice(0, 120)")
            if cur and cur != snap:
                moved = True
                break
            time.sleep(0.2)
        check(moved, "feed list changes without reload")

        # Chats: conversation switch, mute, public stream, pinned composer.
        cdp.ev("document.querySelector('nav button[data-s=chats]').click()")
        check(cdp.ev("document.querySelectorAll('#meshside .conv').length") >= 1, "chats lists conversations")
        cdp.ev("document.querySelector('nav button[data-s=channels]').click()")
        switched = cdp.ev("(() => { var title = document.querySelector('.thread b'); var before = title ? title.textContent : ''; var el = [...document.querySelectorAll('#meshside .conv')].find(n => n.querySelector('b') && n.querySelector('b').textContent !== before); if (el) el.click(); var afterEl = document.querySelector('.thread b'); return {before: before, after: afterEl ? afterEl.textContent : ''}; })()")
        check(switched and switched["before"] != switched["after"], f"conversation switch updates the heading ({switched})")
        cdp.ev("document.querySelector('nav button[data-s=channels]').click()")
        mute = cdp.ev("(() => { document.querySelector('#chanmenu').click(); document.querySelector('[data-pg=notify]').click(); document.querySelector('[data-note=off]').click(); return (S.settings && S.settings.mutedChannels) || ''; })()")
        check(bool(mute), f"channel notifications turn off ({mute})")
        time.sleep(0.6)
        check(bool(cdp.ev("(S.settings && S.settings.mutedChannels) || ''")), "mute stays after the push")
        cdp.ev("document.querySelector('#chanback').click(); document.querySelector('#chanback').click();")
        cdp.ev("(() => { var s=document.querySelector('#pubstream'); s.checked = true; s.dispatchEvent(new Event('change')); return true; })()")
        time.sleep(0.5)
        check(cdp.ev("document.querySelector('#pubstream').checked") is True, "public stream applies")
        cdp.ev("document.querySelector('nav button[data-s=chats]').click()")
        pinned = cdp.ev("""(() => {
          var list = document.querySelector('#msgs');
          var box = document.querySelector('.composer');
          var main = document.querySelector('main');
          var view = document.querySelector('#view');
          if (!list || !box || !main || !view) return null;
          var before = box.getBoundingClientRect();
          var edge = view.getBoundingClientRect().bottom;
          for (var i = 0; i < 80; i++) list.insertAdjacentHTML('beforeend', "<div class='bubble'><b>Net</b> line " + i + " of a long chat</div>");
          var after = box.getBoundingClientRect();
          return {
            gapBefore: Math.round(edge - before.bottom),
            gapAfter: Math.round(view.getBoundingClientRect().bottom - after.bottom),
            stayed: Math.abs(before.top - after.top) < 3,
            listScrolls: list.scrollHeight > list.clientHeight + 20,
            pageFits: main.scrollHeight <= window.innerHeight + 8
          };
        })()""")
        check(pinned and pinned["gapBefore"] <= 20 and pinned["gapAfter"] <= 20 and pinned["stayed"] is True and pinned["listScrolls"] is True and pinned["pageFits"] is True,
              f"chat composer sits on the bottom of the pane and stays there ({pinned})")

        # Watched contacts (the old My Nodes list).
        cdp.ev("document.querySelector('nav button[data-s=contacts]').click()")
        check("Watched" in (cdp.ev("document.querySelector('#ctabs') && document.querySelector('#ctabs').innerText") or ""), "contacts has a watched tab")
        cdp.ev("""(() => {
          var row = [...document.querySelectorAll('#meshcontacts .contact')].find(function (el) { return el.innerText.indexOf('Ridge-RPT') >= 0; });
          if (!row) return false;
          var more = row.querySelector('button[data-act=more]');
          if (more) more.click();
          return true;
        })()""")
        cdp.ev("""(() => {
          var row = [...document.querySelectorAll('#meshcontacts .contact')].find(function (el) { return el.innerText.indexOf('Ridge-RPT') >= 0; });
          var b = row && row.querySelector('button[data-act=watch]');
          if (b && b.dataset.on === '1') b.click();
          return true;
        })()""")
        wait_until(cdp, "(S.myNodes || []).some(function (n) { return (n.name || '').indexOf('Ridge-RPT') >= 0; })", 4, "watched contact is saved")

        # Chats, contacts, repeater tools, and the radio card now live under the five-item nav.
        cdp.ev("document.querySelector('nav button[data-s=chats]').click()")
        check(cdp.ev("!!document.querySelector('#say')") is True, "chats composer renders")
        cdp.ev("""(() => {
          send({op:'settings', dmTries: 4});
          send({op:'ackscript', mode:'fail', ms: 450});
          var c = (S.radio.contacts || []).find(function (x) { return x.type === 1 && x.pathLen >= 0; }) || (S.radio.contacts || [])[0];
          window.__dmKey = c && c.key;
          send({op:'send', key: c.key, text: 'retry probe'});
          chatFocus = true;
          var id = 'd:' + String(c.key).slice(0, 12);
          openConv = id;
          show('chats');
          return id;
        })()""")
        retry_txt = ""
        end = time.time() + 12
        while time.time() < end:
            retry_txt = cdp.ev("(() => { var n = document.querySelectorAll('.bubble.mine .msg-meta'); var el = n[n.length - 1]; return el ? el.textContent : ''; })()") or ""
            if "retry " in retry_txt and ("· path" in retry_txt or "· flood" in retry_txt):
                break
            time.sleep(0.2)
        import re as _re
        check(bool(_re.search(r"retry \d+/4 · (path|flood)", retry_txt or "")), f"outgoing DM shows retry N/4 and path or flood ({retry_txt})")
        failed_txt = ""
        end = time.time() + 12
        while time.time() < end:
            failed_txt = cdp.ev("[...document.querySelectorAll('.msg-meta')].map(n => n.textContent).join(' | ')") or ""
            if "failed after 4 tries" in failed_txt and cdp.ev("!!document.querySelector('.dmretry')"):
                break
            time.sleep(0.25)
        has_retry = cdp.ev("!!document.querySelector('.dmretry')") is True
        check("failed after 4 tries" in (failed_txt or "") and has_retry,
              f"failed DM shows the try count and a Retry action ({failed_txt})")
        if has_retry:
            cdp.ev("document.querySelector('.dmretry').click()")
        sent_again = ""
        end = time.time() + 4
        while time.time() < end:
            sent_again = cdp.ev("[...document.querySelectorAll('.msg-meta')].map(n => n.textContent).join(' | ')") or ""
            if "sending" in sent_again or "retry " in sent_again.split("failed after")[-1]:
                break
            time.sleep(0.25)
        check("sending" in sent_again or "retry " in sent_again,
              f"Retry sends the same text again ({sent_again})")
        cdp.ev("send({op:'ackscript', mode:'normal'})")
        cdp.ev("document.querySelector('nav button[data-s=contacts]').click()")
        check(cdp.ev("!!document.querySelector('#view .contact button[data-act=fav]')") is True, "contacts row actions render")
        opened_tools = cdp.ev("(() => { var b = document.querySelector('#meshcontacts button[data-act=tools]'); if (!b) return false; b.click(); return true; })()")
        check(opened_tools is True and cdp.ev("!!document.querySelector('#trace')") is True, "repeater tools render")
        cdp.ev("document.getElementById('settingsbtn').click()")
        check(cdp.ev("!!document.querySelector('#myshare, #rdhash')") is True, "radio settings render")
        cdp.ev("document.querySelector('nav button[data-s=chats]').click()")
        live = cdp.ev("""(() => {
          var r = S.radio || {};
          var convs = r.convs || [];
          if (!convs.length) return {ok: false};
          var open = convs.find(function (c) { return c.id === openConv; }) || convs[0];
          var other = convs.find(function (c) { return c.id !== open.id && !c.channel; });
          var added = false;
          if (!other) {
            other = {id: 'd:newdm', title: 'NewDM', unread: 0, msgs: [], channel: false};
            convs.push(other);
            added = true;
          }
          show('chats');
          other.unread = (other.unread || 0) + 3;
          lastPaintAt = 0;
          requestPaint();
          var side = (document.querySelector('#meshside') || {}).innerText || '';
          var listed = side.indexOf('NewDM') >= 0 || side.indexOf(String(other.unread)) >= 0;
          var msg = (open.msgs || [])[(open.msgs || []).length - 1];
          var delivered = false, paths = false;
          if (msg) {
            msg.mine = true;
            msg.status = 3;
            msg.paths = [{hops: ['aa']}, {hops: ['bb']}];
            lastPaintAt = 0;
            requestPaint();
            var body = (document.querySelector('#msgs') || {}).innerText || '';
            delivered = body.indexOf('delivered') >= 0;
            paths = body.indexOf('2 paths') >= 0;
          }
          var chatBefore = '';
          show('chatter');
          if (!openChan) openChan = 'public';
          var key = String(openChan).replace(/^#/, '').toLowerCase();
          if (!S.histories) S.histories = {};
          var hist = S.histories[key] || S.histories[openChan] || [];
          if (!hist.length) {
            hist = [{who: 'Ada', text: 'hello', ts: 1, hops: 1, hashBytes: 2, paths: []}];
            S.histories[key] = hist;
          }
          chatBefore = viewSig();
          var last = hist[hist.length - 1];
          last.text = (last.text || '') + ' zz-extra';
          last.rep = 0;
          last.paths = [{hops: ['aa']}, {hops: ['bb']}, {hops: ['zz-extra']}];
          var chatAfter = viewSig();
          if (S.channels && S.channels[0]) S.channels[0].unread = (S.channels[0].unread || 0) + 1;
          var chatUnread = viewSig();
          show('mesh');
          return {ok: true, listed: listed, delivered: delivered, paths: paths, chatMoved: chatBefore !== chatAfter, unreadMoved: chatAfter !== chatUnread, added: added};
        })()""")
        check(live and live.get("listed") and live.get("delivered") and live.get("paths") and live.get("chatMoved") and live.get("unreadMoved"),
              f"mesh chats and chatter repaint when a message, ack, path, or unread count changes ({live})")
        cdp.ev("document.querySelector('nav button[data-s=contacts]').click()")
        toggled = cdp.ev("(() => { var bs = [...document.querySelectorAll('#meshcontacts button[data-act=fav]')]; var before = bs.filter(b => b.textContent === 'Unfavourite').length; var b = bs.find(x => x.textContent === 'Favourite'); if (!b) return false; b.click(); var after = [...document.querySelectorAll('#meshcontacts button[data-act=fav]')].filter(x => x.textContent === 'Unfavourite').length; return after > before; })()")
        check(toggled is True, "favourite toggles immediately")
        check(cdp.ev("!!document.querySelector('#mcmanage') && !!document.querySelector('#mcwipe') && !!document.querySelector('#mcfound')") is True,
              "contact manage menu, bulk delete, and the heard list are on Contacts")
        cdp.ev("var b=document.querySelector('#mcmanage'); if (b && !document.querySelector('#meshcontacts .csel')) b.click();")
        mesh_row = cdp.ev("""(() => {
          var box = document.querySelector('#meshcontacts .csel');
          if (!box) return null;
          var row = box.closest('.contact').querySelector('.row');
          var cs = getComputedStyle(row);
          var ib = box.getBoundingClientRect();
          var nb = row.querySelector('b').getBoundingClientRect();
          var found = (document.querySelector('#mcfound') || {}).innerText || '';
          return {dir: cs.flexDirection, same: Math.abs(ib.top - nb.top) < 16 && ib.right <= nb.left + 8, heard: found.indexOf('Lakeshore Sensor') >= 0};
        })()""")
        check(mesh_row and mesh_row.get("dir") == "row" and mesh_row.get("same") and mesh_row.get("heard"),
              f"mesh contact checkbox sits beside the name, and a heard advert is listed ({mesh_row})")

        # Status counters and the test-alert control. Header keeps moving on this tab.
        cdp.ev("document.getElementById('settingsbtn').click()")
        check("Packets / min" in (cdp.ev("document.querySelector('#view').innerText") or ""), "status shows the packet counter")
        before_now = cdp.ev("document.querySelector('#ppm').dataset.now")
        cdp.ev("document.querySelector('#test').click()")
        wait_until(cdp, "document.querySelector('#toasts').innerText.includes('Test')", 3, "test alert toast")
        time.sleep(0.8)
        after_now = cdp.ev("document.querySelector('#ppm').dataset.now")
        check(after_now and after_now != before_now, "header keeps updating while Status is open")

        # Settings save feedback, including the trace lifetime.
        cdp.ev("document.getElementById('settingsbtn').click()")
        check(cdp.ev("document.querySelector('input[name=traceMin]').value") == "10", "trace lifetime defaults to 10 minutes")
        cdp.ev("""(() => {
          var field=document.querySelector('input[name=traceMin]');
          field.focus(); field.value='4';
          field.dispatchEvent(new Event('input', {bubbles:true}));
          document.querySelector('#form-map button.save').click();
          return true;
        })()""")
        wait_until(cdp, "document.querySelector('#toasts').innerText.includes('Saving settings')", 2, "save click shows feedback")
        saved = wait_until(cdp, "document.querySelector('#toasts').innerText.includes('Settings saved')", 4, "server confirms the save over the stream")
        if not saved:
            print("toasts:", cdp.ev("document.querySelector('#toasts') && document.querySelector('#toasts').innerText"))
            print("server toasts:", cdp.ev("JSON.stringify((S && S.toasts) || null)"))
        check(cdp.ev("document.querySelector('input[name=traceMin]').value") == "4", "saved trace lifetime is shown")

        # Stream drop: the badge leaves 'demo' and data still moves, with no navigation.
        before_now = cdp.ev("document.querySelector('#ppm').dataset.now")
        cdp.ev("dropStream(); true")
        seen = set()
        end = time.time() + 2.5
        while time.time() < end:
            seen.add(cdp.ev("document.querySelector('#pill').textContent"))
            time.sleep(0.1)
        check(any("reconnecting" in str(x) or "polling" in str(x) for x in seen), f"badge shows the stream drop ({sorted(seen)})")
        later = cdp.ev("document.querySelector('#ppm').dataset.now")
        check(later and later != before_now, "polling or a new stream keeps the desk moving")
        wait_until(cdp, "document.querySelector('#pill') && document.querySelector('#pill').textContent === 'demo'", 8, "socket is live again")
        t_drop = time.time()
        cdp.ev("send({op:'dropws'}); true")
        saw_down = False
        back = False
        while time.time() - t_drop < 6:
            txt = cdp.ev("(document.querySelector('#pill') || {}).textContent") or ""
            if "reconnecting" in str(txt) or "polling" in str(txt):
                saw_down = True
            if saw_down and str(txt).strip() == "demo":
                back = True
                break
            time.sleep(0.05)
        tip = cdp.ev("(document.querySelector('#pill') || {}).title") or ""
        check(saw_down and back, f"server-side socket drop reconnects within 6s ({time.time() - t_drop:.1f}s, tip={tip})")
        check("Last close" in str(tip) and "Was live" in str(tip), f"pill tooltip has the close and how long it was live ({tip})")
        cdp.ev("document.getElementById('settingsbtn').click()")
        wait_until(cdp, "document.querySelector('#rdhash')", 4, "path hash control")
        ph = cdp.ev("""(() => {
          var el = document.querySelector('#rdhash');
          var card = document.querySelector('#pathhash');
          return {disabled: !!(el && el.disabled), note: card ? card.textContent : ''};
        })()""")
        check(ph and ph["disabled"] is True and "1.14" in (ph.get("note") or ""),
              f"path hash size stays off until the radio reports firmware 1.14 ({ph})")
        check(cdp.ev("!!document.querySelector('#form-contacts input[name=on]')") is True, "settings contacts card")
        contacts_row = cdp.ev("""(() => {
          var box = document.querySelector('#form-contacts input[name=on]');
          var text = box && box.parentElement && box.parentElement.querySelector('input') && box.nextSibling;
          if (!box) return null;
          var label = box.parentElement;
          var cs = getComputedStyle(label);
          var ib = box.getBoundingClientRect();
          var tb = label.getBoundingClientRect();
          return {dir: cs.flexDirection, same: Math.abs((ib.top + ib.bottom) / 2 - (tb.top + tb.bottom) / 2) < 8 && ib.left <= tb.left + 4};
        })()""")
        check(contacts_row and contacts_row.get("dir") == "row" and contacts_row.get("same"),
              f"settings contact checkbox sits on its label ({contacts_row})")
        policy = cdp.ev("""(() => {
          var keep = {fwCode: S.radio.fwCode, autoaddKnown: S.radio.autoaddKnown, autoaddHopsKnown: S.radio.autoaddHopsKnown,
            autoaddUnsupported: S.radio.autoaddUnsupported, autoaddConfig: S.radio.autoaddConfig,
            autoaddMaxHops: S.radio.autoaddMaxHops, maxContacts: S.radio.maxContacts, manualAdd: S.radio.manualAdd};
          S.radio.fwCode = 10;
          S.radio.autoaddKnown = true;
          S.radio.autoaddHopsKnown = true;
          S.radio.autoaddUnsupported = false;
          S.radio.autoaddConfig = 0x1F;
          S.radio.autoaddMaxHops = 2;
          S.radio.maxContacts = 350;
          S.radio.manualAdd = 1;
          renderSettings();
          var q = function (n) { return document.querySelector('#form-contacts input[name=' + n + ']'); };
          var sec = document.querySelector('#sec-contacts');
          var out = {
            on: !!(q('on') && !q('on').disabled && q('on').checked),
            chat: !!(q('chat') && !q('chat').disabled && q('chat').checked),
            overwrite: !!(q('overwrite') && !q('overwrite').disabled && q('overwrite').checked),
            hops: q('maxHops') ? q('maxHops').value : '',
            hopsOn: !!(q('maxHops') && !q('maxHops').disabled),
            text: sec ? sec.innerText : ''
          };
          Object.assign(S.radio, keep);
          renderSettings();
          return out;
        })()""")
        check(policy and policy.get("on") and policy.get("chat") and policy.get("overwrite")
              and policy.get("hops") == "2" and policy.get("hopsOn") and " / 350" in (policy.get("text") or ""),
              f"a 1.14 radio shows auto-add types, overwrite, hop limit, and the contact gauge ({policy})")
        held_hash = cdp.ev("""(() => {
          var keep = {state: S.radio.state, status: S.radio.status, link: S.radio.link, transport: S.radio.transport,
            fw: S.radio.fw, fwCode: S.radio.fwCode, pathHashKnown: S.radio.pathHashKnown, pathHashBytes: S.radio.pathHashBytes,
            pathHashMode: S.radio.pathHashMode};
          S.radio.state = 'Connecting';
          S.radio.status = 'Opening /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_x-if00...';
          S.radio.link = 'Serial open /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_x-if00';
          S.radio.transport = 'serial';
          S.radio.fw = 'v1.19.0';
          S.radio.fwCode = 10;
          S.radio.pathHashKnown = true;
          S.radio.pathHashBytes = 2;
          S.radio.pathHashMode = 1;
          S.radio.device = '/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_x-if00';
          S.radio.deviceShort = 'ttyACM0';
          renderSettings();
          var el = document.querySelector('#rdhash');
          var line = radioLinkView(S.radio).text;
          var out = {disabled: !!(el && el.disabled), value: el ? el.value : '', line: line};
          Object.assign(S.radio, keep);
          delete S.radio.device;
          delete S.radio.deviceShort;
          renderSettings();
          return out;
        })()""")
        check(held_hash and held_hash["disabled"] is False and held_hash["value"] == "2"
              and held_hash["line"] == "Connected · USB serial · ttyACM0",
              f"a handshake enables path hash at 2 bytes even if state is still Connecting ({held_hash})")
        req = cdp.ev("""(() => {
          var area = document.querySelector('#form-map input[name=area]');
          var save = document.querySelector('#form-map button.save');
          if (!area || !save) return null;
          var was = area.value;
          area.value = '';
          area.dispatchEvent(new Event('input', {bubbles:true}));
          var gap = {
            dirty: document.querySelector('#sec-map').classList.contains('dirty'),
            saveOn: !save.disabled,
            missing: document.querySelector('#f-area').classList.contains('missing'),
            banner: (document.querySelector('#needbanner') || {}).textContent || '',
            dot: !document.querySelector('#setdot').hidden,
            scopeOff: true
          };
          var src = document.querySelector('#form-source select[name=source]');
          src.value = 'radio';
          src.dispatchEvent(new Event('change', {bubbles:true}));
          gap.serverFlagged = document.querySelector('#f-server').classList.contains('missing');
          area.value = was;
          area.dispatchEvent(new Event('input', {bubbles:true}));
          src.value = 'both';
          src.dispatchEvent(new Event('change', {bubbles:true}));
          return gap;
        })()""")
        check(req and req["dirty"] and req["saveOn"] and req["missing"] and "Area" in req["banner"] and req["dot"] and req["serverFlagged"] is False,
              f"empty area is required, and CoreScope is not flagged when the source is radio only ({req})")
        held = cdp.ev("""(() => {
          var sel = document.querySelector('select[name=source]');
          var btn = document.querySelector('#forget');
          var nameBox = document.querySelector('#form-identity input[name=selfName]');
          var check = document.querySelector('#form-identity input[name=share]');
          if (!sel || !btn || !nameBox || !check || !S || !S.radio) return {ok: false};
          pointerDown = false;
          selectOpen = false;
          lastTypeAt = 0;
          if (document.activeElement && document.activeElement.blur) document.activeElement.blur();
          check.focus();
          var checkHolds = uiHeld();
          sel.dispatchEvent(new PointerEvent('pointerdown', {bubbles: true}));
          sel.dispatchEvent(new PointerEvent('pointerup', {bubbles: true}));
          var openHolds = selectOpen === true && uiHeld() === true;
          sel.dispatchEvent(new Event('change', {bubbles: true}));
          var closedHolds = selectOpen === false && uiHeld() === false;
          nameBox.focus();
          nameBox.value = 'KeepMe';
          nameBox.setSelectionRange(2, 4);
          nameBox.dispatchEvent(new Event('input', {bubbles: true}));
          var typingHolds = uiHeld();
          lastTypeAt = Date.now() - 4000;
          document.querySelectorAll('.set-sec.dirty').forEach(function (n) { n.classList.remove('dirty'); });
          var fw = S.radio.fw;
          S.radio.fw = String(fw || '') + 'z';
          lastPaintAt = 0;
          requestPaint();
          var box = document.querySelector('#form-identity input[name=selfName]');
          var kept = !!(box && document.activeElement === box && box.value === 'KeepMe' && box.selectionStart === 2 && box.selectionEnd === 4);
          S.radio.fw = fw;
          nameBox = document.querySelector('#form-identity input[name=selfName]');
          if (nameBox) {
            nameBox.value = S.radio.selfName || '';
            nameBox.dispatchEvent(new Event('input', {bubbles: true}));
          }
          document.querySelectorAll('.set-sec.dirty').forEach(function (n) { n.classList.remove('dirty'); });
          btn = document.querySelector('#forget');
          btn.dataset.keep = 'btn';
          var saved = {known: S.radio.pathHashKnown, bytes: S.radio.pathHashBytes, fw: S.radio.fwCode};
          S.radio.pathHashKnown = true;
          S.radio.pathHashBytes = 2;
          S.radio.fwCode = 10;
          btn.dispatchEvent(new PointerEvent('pointerdown', {bubbles: true}));
          requestPaint();
          var downHeld = document.body.contains(btn) && btn.dataset.keep === 'btn';
          btn.dispatchEvent(new PointerEvent('pointerup', {bubbles: true}));
          S.radio.pathHashKnown = saved.known;
          S.radio.pathHashBytes = saved.bytes;
          S.radio.fwCode = saved.fw;
          pointerDown = false;
          selectOpen = false;
          holdSince = Date.now() - 6000;
          renderDue = true;
          var valveOff = holdTooLong() === false;
          activityView = 'raw';
          show('packets');
          holdSince = Date.now() - 6000;
          renderDue = true;
          var valveOn = holdTooLong() === true;
          holdSince = 0;
          renderDue = false;
          var pause = document.getElementById('rawpause');
          if (pause) pause.focus();
          lastTypeAt = 0;
          rawLog.push({seq: 999001, ts: S.now || 1, type: 'test', from: 'HoldCheck', to: 'all', src: 'radio', hops: 'aa', detail: 'ping', hex: ''});
          lastPaintAt = 0;
          requestPaint();
          var streamed = (document.getElementById('rawlist') || {}).textContent.indexOf('HoldCheck') >= 0 && renderDue === false;
          var search = document.createElement('input');
          search.id = 'rawq';
          search.type = 'search';
          search.value = 'stay';
          var row = pause && pause.parentNode;
          if (row) row.appendChild(search);
          search.focus();
          search.setSelectionRange(1, 1);
          lastTypeAt = Date.now() - 4000;
          rawLog.push({seq: 999002, ts: S.now || 1, type: 'test', from: 'StillLive', to: 'all', src: 'radio', hops: 'bb', detail: 'pong', hex: ''});
          lastPaintAt = 0;
          requestPaint();
          var box2 = document.getElementById('rawq');
          var searchKept = !!(box2 && box2.value === 'stay' && document.activeElement === box2 && box2.selectionStart === 1);
          var still = (document.getElementById('rawlist') || {}).textContent.indexOf('StillLive') >= 0;
          show('settings');
          return {ok: true, checkHolds: checkHolds, openHolds: openHolds, closedHolds: closedHolds, typingHolds: typingHolds, kept: kept, downHeld: downHeld, streamed: streamed, searchKept: searchKept, still: still, valveOn: valveOn, valveOff: valveOff};
        })()""")
        check(held and held.get("checkHolds") is False and held.get("openHolds") is True and held.get("closedHolds") is True
              and held.get("typingHolds") is True and held.get("kept") is True and held.get("downHeld") is True
              and held.get("streamed") is True and held.get("searchKept") is True and held.get("still") is True
              and held.get("valveOn") is True and held.get("valveOff") is True,
              f"packets keep streaming unless the pointer is down, a select is open, or text was just typed ({held})")
        bars = cdp.ev("""(() => {
          return {a: sigClass(-5), b: sigClass(2), c: sigClass(8),
            ha: sigBars(-5).indexOf('bars weak') >= 0,
            hb: sigBars(2).indexOf('bars marginal') >= 0,
            hc: sigBars(8).indexOf('bars good') >= 0};
        })()""")
        check(bars and bars.get("a") == "weak" and bars.get("b") == "marginal" and bars.get("c") == "good"
              and bars.get("ha") and bars.get("hb") and bars.get("hc"),
              f"signal bars use the SNR bands ({bars})")
        who = cdp.ev("""(() => {
          var c = (S.radio.contacts || []).find(function (x) { return x.type === 1; });
          if (!c) return '';
          window.__heardName = c.name;
          send({op:'injectdm', key: c.key, text: 'heard just now', advertAgo: 13 * 3600000});
          return c.name;
        })()""")
        time.sleep(0.8)
        heard = cdp.ev("""(() => {
          var name = window.__heardName;
          var c = (S.radio.contacts || []).find(function (x) { return x.name === name; });
          show('contacts');
          contactTab = 'all';
          renderMesh();
          var row = [...document.querySelectorAll('#meshcontacts .contact')].find(function (n) { return (n.innerText || '').indexOf(name) >= 0; });
          return {name: name, heard: c && c.heard, advert: c && c.advert, now: S.now, text: row ? row.innerText : ''};
        })()""")
        recent = heard and heard.get("heard") and heard.get("now") and (heard["now"] - heard["heard"]) < 120000
        old_advert = heard and heard.get("advert") and heard.get("now") and (heard["now"] - heard["advert"]) > 12 * 3600000
        check(recent and old_advert and "sender clock" not in (heard.get("text") or "") and "13h" not in (heard.get("text") or ""),
              f"a recent DM replaces an old advert clock ({heard})")
        cdp.ev("send({op:'ackscript', mode:'normal'})")
        cdp.ev("""(() => {
          send({op:'send', conv:'c:0', text:'channel status check'});
          openConv = 'c:0';
          chatFocus = true;
          show('channels');
          return true;
        })()""")
        ch = ""
        end = time.time() + 8
        while time.time() < end:
            ch = cdp.ev("[...document.querySelectorAll('.msg-meta')].map(n => n.textContent).join(' | ')") or ""
            if "sent" in ch or "sending" in ch:
                break
            time.sleep(0.25)
        check(("sent" in ch) or ("sending" in ch), f"channel bubble shows sending or sent ({ch})")
        cdp.ev("send({op:'injectheard'})")
        rep = ""
        end = time.time() + 6
        while time.time() < end:
            rep = cdp.ev("[...document.querySelectorAll('.msg-meta')].map(n => n.textContent).join(' | ')") or ""
            if "repeat" in rep:
                break
            time.sleep(0.25)
        check("repeat" in (rep or ""), f"channel bubble counts a heard repeat ({rep})")
        icons = cdp.ev("!!document.querySelector('.bubble.mine .st-ico')")
        check(icons is True, "outgoing bubbles carry a status icon")
        routes = cdp.ev("""(() => {
          show('contacts'); detailKey = '';
          var want = {};
          (S.radio.contacts || []).forEach(function (c) {
            want[c.name] = { lab: routeLabel(c), len: c.pathLen, hash: c.routeHash, hops: (c.route || []).map(function (h) { return h.length; }) };
          });
          return JSON.stringify(want);
        })()""")
        import json as _json
        got = _json.loads(routes or "{}")
        check(got.get("N0CALL Base", {}).get("lab") == "flood" and got.get("N0CALL Base", {}).get("len") == -1, "flood contact is not labeled direct")
        check(got.get("Ridge-RPT", {}).get("lab") == "direct" and got.get("Ridge-RPT", {}).get("len") == 0, "zero-hop contact is direct")
        two = next((v for v in got.values() if v.get("len") == 2 and v.get("hash") == 1 and v.get("hops") == [2, 2]), None)
        check(two is not None and str(two.get("lab") or "").startswith("2 hops"), f"1-byte path is 2 hops ({two})")
        wide = got.get("Wide-Path Mobile", {})
        check(wide.get("lab") == "3 hops" and wide.get("len") == 3 and wide.get("hash") == 2 and wide.get("hops") == [4, 4, 4],
              f"2-byte path length 0x43 is 3 hops ({wide})")
        same = cdp.ev("""(() => {
          var c = (S.radio.contacts || []).find(function (x) { return x.name === 'N0CALL Base'; });
          detailKey = c.key;
          show('contacts');
          var card = ((document.querySelector('#pathstate') || {}).textContent || '').trim();
          var id = 'd:' + c.key.slice(0, 12);
          if (!(S.radio.convs || []).some(function (v) { return v.id === id; })) {
            S.radio.convs = (S.radio.convs || []).concat([{ id: id, title: c.name, channel: false, msgs: [], last: Date.now() }]);
          }
          openConv = id;
          show('chats');
          var head = ((document.querySelector('#chatroute') || {}).textContent || '').trim();
          senderSheet = { who: 'Ridge-RPT', msg: {} };
          paintSender();
          var sheet = ((document.querySelector('#senderroute') || {}).textContent || '').trim();
          senderSheet = null; paintSender();
          return card + '|' + head + '|' + sheet;
        })()""") or ""
        check(same == "flood|flood|direct", f"route label matches on the card, chatter header, and sender sheet ({same})")
        cdp.ev("""(() => {
          send({op:'pathscript', mode:'ok'});
          var c = (S.radio.contacts || []).find(function (x) { return x.type === 1 && String(x.key || '').length >= 64; });
          detailKey = c.key;
          show('contacts');
          return c.key;
        })()""")
        time.sleep(0.4)
        cdp.ev("var b=document.querySelector('#discoverpath'); if (b) b.click();")
        found = ""
        end = time.time() + 8
        while time.time() < end:
            found = cdp.ev("(document.querySelector('#pathstate') || {}).textContent || ''") or ""
            if "hop" in found and "Discovering" not in found:
                break
            time.sleep(0.25)
        check("hop" in (found or "") and "Discovering" not in (found or ""), f"discover path shows the route ({found})")
        cdp.ev("""(() => { send({op:'pathscript', mode:'fail', ms: 700}); var b=document.querySelector('#discoverpath'); if (b) b.click(); return true; })()""")
        missing = ""
        end = time.time() + 8
        while time.time() < end:
            missing = cdp.ev("(document.querySelector('#pathstate') || {}).textContent || ''") or ""
            if "No route found" in missing:
                break
            time.sleep(0.25)
        check("No route found" in (missing or ""), f"discover path reports no route ({missing})")
        cdp.ev("send({op:'pathscript', mode:'ok'})")
        filters = cdp.ev("JSON.stringify({paths: !!(mapF && mapF.paths), radio: !!(mapF && mapF.radioPaths), source: (mapF && mapF.source) || ''})")
        cdp.ev("""enterPathView({kind:'Message path', who:'BOTn', hops:['11','44'], inbound:true, hashBytes:1, backScreen:'chats'})""")
        time.sleep(0.4)
        view = cdp.ev("""(() => {
          var pane = document.querySelector('.leaflet-pathfocus-pane');
          var dim = document.querySelector('.leaflet-marker-pane');
          return JSON.stringify({
            on: document.body.classList.contains('path-view'),
            opacity: dim ? getComputedStyle(dim).opacity : '',
            lines: document.querySelectorAll('.path-focus-line').length,
            badges: document.querySelectorAll('.hop-badge').length,
            banner: (document.querySelector('#pathbannertext') || {}).textContent || '',
            menu: !!liveMenuOpen
          });
        })()""") or ""
        import json as _json2
        pv = _json2.loads(view or "{}")
        check(pv.get("on") is True and float(pv.get("opacity") or 1) < 0.5 and pv.get("lines", 0) >= 1 and pv.get("badges", 0) >= 1 and pv.get("menu") is False,
              f"path view draws only this route and dims the map ({pv})")
        check("You" in (pv.get("banner") or "") and "1 " in (pv.get("banner") or ""), f"path banner names the hops ({pv.get('banner')})")
        cdp.ev("exitPathView(false)")
        time.sleep(0.2)
        restored = cdp.ev("JSON.stringify({paths: !!(mapF && mapF.paths), radio: !!(mapF && mapF.radioPaths), source: (mapF && mapF.source) || ''})")
        still = cdp.ev("document.body.classList.contains('path-view')")
        check(still is False and restored == filters, f"exit path view restores the map filters ({filters} -> {restored}, on={still})")
        cdp.ev("""(() => {
          send({op:'send', conv:'c:0', text:'own channel line'});
          openConv = 'c:0';
          show('channels');
        })()""")
        time.sleep(0.7)
        edge = cdp.ev("""(() => {
          var pane = document.querySelector('#msgs');
          var b = pane && pane.querySelector('.bubble.mine');
          if (!pane || !b) return null;
          var pr = pane.getBoundingClientRect();
          var br = b.getBoundingClientRect();
          var pad = parseFloat(getComputedStyle(pane).paddingRight) || 0;
          var edge = pr.left + pane.clientWidth - pad;
          var row = getComputedStyle(b.querySelector('.msg-row'));
          var av = b.querySelector('.avatar').getBoundingClientRect();
          var tx = b.querySelector('.tx').getBoundingClientRect();
          return {gap: Math.round(edge - br.right), dir: row.flexDirection, avRight: av.left > tx.left, align: getComputedStyle(b.querySelector('.who')).textAlign};
        })()""") or {}
        check(edge and edge.get("gap", 99) <= 20 and edge.get("dir") == "row-reverse" and edge.get("avRight") is True and edge.get("align") == "right",
              f"own bubble is flush right with the avatar on the right ({edge})")
        cdp.ev("send({op:'injectchan', who:'bot', text:'ack reply line', senderAgo: 7200})")
        time.sleep(0.6)
        order = cdp.ev("""(() => {
          var texts = Array.from(document.querySelectorAll('#msgs .bubble')).map(function (b) { return b.innerText; });
          var own = texts.findIndex(function (t) { return t.indexOf('own channel line') >= 0; });
          var bot = texts.findIndex(function (t) { return t.indexOf('ack reply line') >= 0; });
          var conv = (S.radio.convs || []).find(function (c) { return c.id === 'c:0'; });
          var msgs = (conv && conv.msgs) || [];
          var io = -1, ib = -1;
          msgs.forEach(function (m, i) { if (m.text === 'own channel line') io = i; if (m.text === 'ack reply line') ib = i; });
          return {own: own, bot: bot, io: io, ib: ib, ownTs: io >= 0 ? msgs[io].ts : 0, botTs: ib >= 0 ? msgs[ib].ts : 0, sent: ib >= 0 ? msgs[ib].sentTs : 0};
        })()""") or {}
        check(order.get("own", -1) >= 0 and order.get("bot", -1) > order.get("own") and order.get("ib", -1) > order.get("io", 0) and order.get("botTs", 0) >= order.get("ownTs", 1),
              f"a later reply stays below the sent message ({order})")
        named = cdp.ev("""(() => {
          var pad = '00112233445566778899aabbccddeeff';
          hopBook = [
            ['955c' + pad, 'TOOELE WEST', 41.90, -87.70],
            ['ace3' + pad, 'WASATCH', 41.70, -87.90],
            ['ace3' + pad.slice(0, 28) + 'ff', 'BENCH', 41.72, -87.88]
          ];
          openMsgAct({who:'BOTn', text:'ack', ts: Date.now(), mine:false, paths:[{hops:['ace3','955c'], hashBytes:2}]}, true);
          var b = document.querySelector('[data-act=paths]');
          if (b) b.click();
          return (document.querySelector('#msgpathlist') || {}).innerText || '';
        })()""") or ""
        check("ambiguous:" in named and "TOOELE WEST" in named and "955c" in named and "km" in named,
              f"message paths name a 2-byte hop and list an ambiguous prefix ({named})")
        cdp.ev("closeMsgAct()")
        sent = cdp.ev("""(() => {
          var ch = (S.radio.channels || []).find(function (c) { return c.name === '#chicago'; });
          if (!ch) return {missing: true, names: (S.radio.channels || []).map(function (c) { return c.name; })};
          var id = 'c:' + ch.idx;
          openConv = id;
          chatFocus = true;
          show('channels');
          openConv = id;
          return fetch('/api/cmd', {method:'POST', headers:{'Content-Type':'application/json','X-MESHtop':'1'},
            body: JSON.stringify({op:'send', conv: id, text:'hash test'})}).then(function (r) { return r.json(); }).then(function (j) {
              return {idx: ch.idx, http: j};
            });
        })()""")
        time.sleep(0.8)
        cdp.ev("(() => { openConv = 'c:1'; chatFocus = true; show('channels'); return true; })()")
        time.sleep(0.4)
        bubble = cdp.ev("(() => { var conv = (S.radio.convs || []).find(function (c) { return c.id === 'c:1'; }); var texts = ((conv && conv.msgs) || []).map(function (m) { return m.text; }).join('|'); var dom = [...document.querySelectorAll('#msgs .bubble.mine')].map(function (el) { return el.innerText; }).join('|'); return texts + '||' + dom; })()") or ""
        heard = cdp.ev("S.lastSend") or {}
        check("hash test" in bubble and heard.get("idx") == sent.get("idx") and heard.get("radioIdx") == sent.get("idx") and heard.get("result") == "queued" and heard.get("name") == "#chicago",
              f"hashtag channel send uses that slot ({sent}, bubble={bubble!r}, heard={heard})")
        cdp.ev("(() => { show('tools'); send({op:'discover'}); return true; })()")
        who = ""
        end = time.time() + 6
        while time.time() < end:
            who = cdp.ev("(document.querySelector('#whohear') || {}).innerText || ''") or ""
            if "Ridge" in who and "Tower" in who and "They hear you" in who:
                break
            time.sleep(0.25)
        check("Ridge" in who and "Tower" in who and "They hear you" in who and "You hear them" in who and "No repeaters answered" not in who,
              f"who can hear me lists two responders ({who[:240]})")
        check(cdp.ev("performance.getEntriesByType('navigation').length") == navs, "no reload during the whole pass")

        # Three sockets. One does not read for 60s. The others must stay live.
        class RawWS:
            def __init__(self):
                self.s = socket.create_connection(("127.0.0.1", PORT))
                key = base64.b64encode(os.urandom(16)).decode()
                req = (
                    f"GET /ws HTTP/1.1\r\nHost: 127.0.0.1:{PORT}\r\nUpgrade: websocket\r\n"
                    f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
                )
                self.s.sendall(req.encode())
                buf = b""
                while b"\r\n\r\n" not in buf:
                    buf += self.s.recv(4096)
                self.buf = buf.split(b"\r\n\r\n", 1)[1]
                self.s.settimeout(2)

            def read_some(self, seconds):
                end = time.time() + seconds
                n = 0
                while time.time() < end:
                    try:
                        chunk = self.s.recv(65536)
                    except socket.timeout:
                        continue
                    if not chunk:
                        break
                    self.buf += chunk
                    n += len(chunk)
                return n

        reader = RawWS()
        stalled = RawWS()
        stalled.s.settimeout(0)
        try:
            stalled.s.recv(1)
        except BlockingIOError:
            pass
        alive = True
        got = 0
        t0 = time.time()
        while time.time() - t0 < 60:
            got += reader.read_some(5)
            pill = cdp.ev("document.querySelector('#pill').textContent") or ""
            if pill != "demo" and not str(pill).startswith("live"):
                alive = False
                break
        check(alive and got > 0, f"a client that does not read for 60s does not drop the others (bytes={got})")
        reader.s.close()
        stalled.s.close()
        before_kill = cdp.ev("document.querySelector('#pill').textContent")
        cdp.ev("dropStream(); true")
        back = False
        end = time.time() + 5
        while time.time() < end:
            pill = cdp.ev("document.querySelector('#pill').textContent") or ""
            if pill == "demo" or str(pill).startswith("live"):
                back = True
                break
            time.sleep(0.2)
        check(back, f"a killed websocket is live again within 5s (was {before_kill})")
    finally:
        server.terminate()
        try:
            server.wait(timeout=2)
        except Exception:
            server.kill()
        if chrome:
            chrome.terminate()
            try:
                chrome.wait(timeout=2)
            except Exception:
                chrome.kill()
    if fails:
        print(f"{len(fails)} UI checks failed")
        raise SystemExit(1)
    print("ui live checks OK")


if __name__ == "__main__":
    main()
