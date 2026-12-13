use strict;
/*
 * share.js — Contact sharing UI for MESHTop-pi.
 * Adds QR code display and meshcore:// link copying to contact rows.
 * Works alongside app.js without modifying it.
 */

(function() {
  // Track which contacts have QR modals open
  const openQRModals = new Set();

  function showQRModal(contact) {
    if (!contact || !contact.key) return;
    const id = contact.key;
    if (openQRModals.has(id)) return;
    openQRModals.add(id);

    const payload = `meshcore://contact/add?public_key=${contact.key}&name=${encodeURIComponent(contact.name || "")}&type=1`;
    let qrUrl = "";
    try {
      const matrix = MeshtopQR.generate(payload);
      qrUrl = MeshtopQR.toDataURL(matrix, 6, 4);
    } catch (e) {
      console.error("QR generation failed:", e);
    }

    const modal = document.createElement("div");
    modal.className = "qr-modal-overlay";
    modal.style.cssText = "position:fixed;inset:0;background:rgba(0,0,0,.7);z-index:100;display:flex;align-items:center;justify-content:center;padding:20px";
    modal.innerHTML =
      '<div style="background:#fff;border-radius:8px;padding:24px;max-width:420px;width:100%;text-align:center;box-shadow:0 4px 24px rgba(0,0,0,.3)">' +
      '<h3 style="margin:0 0 12px;font-size:18px">Share Contact</h3>' +
      '<p style="margin:0 0 16px;color:#666;font-size:14px"><b>' + (contact.name || contact.key.slice(0, 16) + "…") + '</b></p>' +
      (qrUrl ? '<img src="' + qrUrl + '" style="border:12px solid #fff;max-width:100%;height:auto;margin-bottom:16px">' : '') +
      '<div style="display:flex;gap:8px;justify-content:center;flex-wrap:wrap">' +
      '<button class="btn" id="qr-copy">Copy link</button>' +
      '<button class="btn" id="qr-close">Close</button>' +
      '</div>' +
      '<p style="margin:12px 0 0;font-size:12px;color:#999">Scan with MeshCore app or copy the link below</p>' +
      '<input type="text" value="' + payload + '" readonly style="width:100%;margin-top:8px;padding:8px;border:1px solid #ddd;border-radius:4px;font-size:12px" onclick="this.select()">' +
      '</div>';
    document.body.appendChild(modal);

    modal.querySelector("#qr-copy").onclick = () => {
      navigator.clipboard.writeText(payload).then(() => {
        modal.querySelector("#qr-copy").textContent = "Copied!";
        setTimeout(() => { modal.querySelector("#qr-copy").textContent = "Copy link"; }, 1500);
      });
    };
    modal.querySelector("#qr-close").onclick = () => {
      modal.remove();
      openQRModals.delete(id);
    };
    modal.onclick = (e) => { if (e.target === modal) { modal.remove(); openQRModals.delete(id); } };
  }

  // Delegate clicks on share buttons
  document.addEventListener("click", (e) => {
    const btn = e.target.closest("button[data-act='share']");
    if (!btn) return;
    const key = btn.dataset.k;
    if (!key) return;

    // Find contact data from the global state
    const contacts = (window.S && window.S.radio && window.S.radio.contacts) || [];
    const contact = contacts.find(c => c.key === key);
    if (contact) {
      showQRModal(contact);
    } else {
      // Fallback: construct minimal contact object from button data
      showQRModal({ key: key, name: btn.dataset.name || "" });
    }
  });

  // Expose for manual use
  window.MeshtopShare = { showQRModal };
})();
