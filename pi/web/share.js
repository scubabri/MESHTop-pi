"use strict";
/*
 * Per-contact QR. Share nearby stays the radio op (data-act=share).
 * Contact name and key come from the button's data attributes.
 */
(function () {
  function esc(s) {
    return String(s == null ? "" : s).replace(/[&<>"']/g, function (c) {
      return { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c];
    });
  }
  function meshNameParam(name) {
    return encodeURIComponent(name || "").replace(/%20/g, "+");
  }
  function contactLink(name, key) {
    return "meshcore://contact/add?name=" + meshNameParam(name) + "&public_key=" + key + "&type=1";
  }
  function copyText(text) {
    function exec() {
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
    }
    if (navigator.clipboard && navigator.clipboard.writeText) {
      return navigator.clipboard.writeText(text).then(function () { return true; }, function () { return exec(); });
    }
    return Promise.resolve(exec());
  }
  function qrDataURL(text) {
    const qr = qrcode(0, "M");
    qr.addData(text);
    qr.make();
    return qr.createDataURL(6, 2);
  }
  function showQRModal(name, key) {
    if (!key) return;
    const old = document.querySelector(".qr-modal-overlay");
    if (old) old.remove();
    const payload = contactLink(name, key);
    let qrUrl = "";
    try { qrUrl = qrDataURL(payload); }
    catch (e) { console.error("QR generation failed:", e); }
    const modal = document.createElement("div");
    modal.className = "qr-modal-overlay";
    modal.innerHTML =
      "<div class='qr-modal card' role='dialog' aria-label='Share contact'>" +
      "<h3>Share contact</h3>" +
      "<p><b>" + esc(name || key.slice(0, 16) + "…") + "</b></p>" +
      (qrUrl ? "<img alt='QR code' src='" + qrUrl + "'>" : "<p class='small'>QR code could not be drawn.</p>") +
      "<div class='share-text' id='qrlink'>" + esc(payload) + "</div>" +
      "<div class='row'>" +
      "<button type='button' class='btn' id='qr-copy'>Copy link</button>" +
      "<button type='button' class='btn' id='qr-close'>Close</button>" +
      "</div></div>";
    document.body.appendChild(modal);
    modal.querySelector("#qr-copy").onclick = function () {
      copyText(payload).then(function (ok) {
        const b = modal.querySelector("#qr-copy");
        if (!b) return;
        b.textContent = ok ? "Copied" : "Copy failed";
        setTimeout(function () { if (b.isConnected) b.textContent = "Copy link"; }, 1200);
      });
    };
    function close() { modal.remove(); }
    modal.querySelector("#qr-close").onclick = close;
    modal.onclick = function (e) { if (e.target === modal) close(); };
  }
  document.addEventListener("click", function (e) {
    const btn = e.target.closest && e.target.closest("button[data-act='qr']");
    if (!btn) return;
    const key = btn.getAttribute("data-k") || "";
    const name = btn.getAttribute("data-name") || "";
    if (!key) return;
    showQRModal(name, key);
  });
})();
