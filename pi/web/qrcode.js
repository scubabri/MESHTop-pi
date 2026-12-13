use strict;
/*
 * qrcode.js — Standalone QR code generator for MESHTop-pi contact sharing.
 * Generates QR codes for meshcore://contact/add URLs.
 * Byte mode, versions 1-4, EC level M. No external dependencies.
 */

const MeshtopQR = (() => {
  // GF(256) arithmetic with primitive polynomial 0x11D (x^8 + x^4 + x^3 + x^2 + 1)
  const EXP = new Uint8Array(512);
  const LOG = new Uint8Array(256);
  let x = 1;
  for (let i = 0; i < 255; i++) {
    EXP[i] = x;
    LOG[x] = i;
    x <<= 1;
    if (x & 0x100) x ^= 0x11d;
  }
  for (let i = 255; i < 512; i++) EXP[i] = EXP[i - 255];

  function gfMul(a, b) {
    if (a === 0 || b === 0) return 0;
    return EXP[LOG[a] + LOG[b]];
  }

  function gfPolyMul(p, q) {
    const r = new Uint8Array(p.length + q.length - 1);
    for (let i = 0; i < p.length; i++) {
      for (let j = 0; j < q.length; j++) {
        r[i + j] ^= gfMul(p[i], q[j]);
      }
    }
    return r;
  }

  function rsGenPoly(deg) {
    let g = new Uint8Array([1]);
    for (let i = 0; i < deg; i++) {
      const factor = new Uint8Array([1, EXP[i]]);
      g = gfPolyMul(g, factor);
    }
    return g;
  }

  function rsEncode(data, ecLen) {
    const gen = rsGenPoly(ecLen);
    const msg = new Uint8Array(data.length + ecLen);
    msg.set(data);
    for (let i = 0; i < data.length; i++) {
      const coef = msg[i];
      if (coef !== 0) {
        const logCoef = LOG[coef];
        for (let j = 0; j < gen.length; j++) {
          msg[i + j] ^= EXP[logCoef + LOG[gen[j]]];
        }
      }
    }
    return msg.slice(data.length);
  }

  // Version params for EC level M: [version, size, totalCodewords, ecPerBlock, dataPerBlock, numBlocks]
  const VERSIONS = [
    [1, 21, 26, 10, 16, 1],
    [2, 25, 44, 16, 28, 1],
    [3, 29, 70, 26, 44, 1],
    [4, 33, 100, 18, 64, 2]
  ];

  // Alignment pattern centers for versions 2-4
  const ALIGNMENT = [
    [],
    [6, 18],
    [6, 22],
    [6, 26]
  ];

  // Format info bits for EC level M, masks 0-7 (precomputed)
  const FORMAT_INFO_M = [
    0x5412, 0x5125, 0x5E7C, 0x5B4B, 0x45F9, 0x40CE, 0x4F97, 0x4AA0
  ];

  function bit(val, idx) {
    return (val >>> idx) & 1;
  }

  function createMatrix(size) {
    return Array.from({ length: size }, () => new Array(size).fill(null));
  }

  function addFinderPattern(m, row, col) {
    for (let r = -1; r <= 7; r++) {
      for (let c = -1; c <= 7; c++) {
        const rr = row + r, cc = col + c;
        if (rr < 0 || rr >= m.length || cc < 0 || cc >= m.length) continue;
        const dist = Math.max(Math.abs(r - 3), Math.abs(c - 3));
        m[rr][cc] = dist !== 2 && dist !== 4 ? 1 : 0;
      }
    }
  }

  function addAlignmentPattern(m, row, col) {
    for (let r = -2; r <= 2; r++) {
      for (let c = -2; c <= 2; c++) {
        m[row + r][col + c] = Math.max(Math.abs(r), Math.abs(c)) !== 1 ? 1 : 0;
      }
    }
  }

  function addTimingPatterns(m) {
    const size = m.length;
    for (let i = 8; i < size - 8; i++) {
      if (m[i][6] === null) m[i][6] = i % 2 === 0 ? 1 : 0;
      if (m[6][i] === null) m[6][i] = i % 2 === 0 ? 1 : 0;
    }
  }

  function reserveFormatArea(m) {
    const size = m.length;
    for (let i = 0; i < 9; i++) {
      if (m[8][i] === null) m[8][i] = 0;
      if (m[i][8] === null) m[i][8] = 0;
    }
    for (let i = 0; i < 8; i++) {
      if (m[8][size - 1 - i] === null) m[8][size - 1 - i] = 0;
    }
    for (let i = 0; i < 8; i++) {
      if (m[size - 1 - i][8] === null) m[size - 1 - i][8] = 0;
    }
    m[size - 8][8] = 1;
  }

  function placeData(m, data, ecPerBlock) {
    const size = m.length;
    const ver = VERSIONS.find(v => v[1] === size);
    if (!ver) throw new Error("Unsupported version");
    const [, , , , dataPerBlock, numBlocks] = ver;

    const dataBlocks = [];
    const ecBlocks = [];
    for (let i = 0; i < numBlocks; i++) {
      const start = i * dataPerBlock;
      const end = Math.min(start + dataPerBlock, data.length);
      const block = data.slice(start, end);
      dataBlocks.push(block);
      ecBlocks.push(rsEncode(block, ecPerBlock));
    }

    const maxLen = Math.max(...dataBlocks.map(b => b.length));
    const interleaved = [];
    for (let i = 0; i < maxLen; i++) {
      for (let j = 0; j < numBlocks; j++) {
        if (i < dataBlocks[j].length) interleaved.push(dataBlocks[j][i]);
      }
    }
    for (let i = 0; i < ecPerBlock; i++) {
      for (let j = 0; j < numBlocks; j++) {
        if (i < ecBlocks[j].length) interleaved.push(ecBlocks[j][i]);
      }
    }

    let bitIdx = 0;
    for (let right = size - 1; right >= 1; right -= 2) {
      if (right === 6) right = 5;
      for (let vert = 0; vert < size; vert++) {
        for (let j = 0; j < 2; j++) {
          const col = right - j;
          const upward = ((right + 1) & 2) === 0;
          const row = upward ? size - 1 - vert : vert;
          if (m[row][col] === null) {
            const byte = interleaved[bitIdx >> 3];
            const mask = 1 << (bitIdx & 7);
            m[row][col] = byte & mask ? 1 : 0;
            bitIdx++;
          }
        }
      }
    }
  }

  function applyMask(m, maskPattern) {
    const size = m.length;
    for (let row = 0; row < size; row++) {
      for (let col = 0; col < size; col++) {
        if (m[row][col] === null) continue;
        let invert = false;
        switch (maskPattern) {
          case 0: invert = (row + col) % 2 === 0; break;
          case 1: invert = row % 2 === 0; break;
          case 2: invert = col % 3 === 0; break;
          case 3: invert = (row + col) % 3 === 0; break;
          case 4: invert = (Math.floor(row / 2) + Math.floor(col / 3)) % 2 === 0; break;
          case 5: invert = ((row * col) % 2) + ((row * col) % 3) === 0; break;
          case 6: invert = (((row * col) % 2) + ((row * col) % 3)) % 2 === 0; break;
          case 7: invert = (((row + col) % 2) + ((row * col) % 3)) % 2 === 0; break;
        }
        if (invert) m[row][col] ^= 1;
      }
    }
  }

  function drawFormatBits(m, maskPattern) {
    const size = m.length;
    const formatInfo = FORMAT_INFO_M[maskPattern & 7];

    for (let i = 0; i < 15; i++) {
      const b = bit(formatInfo, i);
      if (i < 6) m[8][i] = b;
      else if (i < 8) m[8][i + 1] = b;
      else if (i === 8) m[8][8] = b;
      else if (i < 9) m[i + 7][8] = b;
      else m[size - 15 + i][8] = b;

      if (i < 8) m[8][size - 1 - i] = b;
      else m[size - 15 + i][8] = b;
    }
    m[size - 8][8] = 1;
  }

  function generate(text) {
    const bytes = new TextEncoder().encode(text);
    const len = bytes.length;

    let ver = null;
    for (const v of VERSIONS) {
      const [, , , , dataPerBlock, numBlocks] = v;
      const countBits = v[0] <= 9 ? 8 : 16;
      const neededBits = 4 + countBits + len * 8;
      const capacityBits = dataPerBlock * numBlocks * 8;
      if (neededBits <= capacityBits) { ver = v; break; }
    }
    if (!ver) throw new Error("Data too long for QR versions 1-4");

    const [, size, , ecPerBlock, dataPerBlock, numBlocks] = ver;
    const m = createMatrix(size);

    addFinderPattern(m, 0, 0);
    addFinderPattern(m, 0, size - 7);
    addFinderPattern(m, size - 7, 0);
    reserveFormatArea(m);

    if (ver[0] >= 2) {
      const align = ALIGNMENT[ver[0] - 1];
      for (const r of align) {
        for (const c of align) {
          if ((r < 9 && c < 9) || (r < 9 && c > size - 10) || (r > size - 10 && c < 9)) continue;
          addAlignmentPattern(m, r, c);
        }
      }
    }

    addTimingPatterns(m);

    const data = [];
    data.push(0x40);
    if (ver[0] <= 9) {
      data.push(len);
    } else {
      data.push((len >> 8) & 0xff, len & 0xff);
    }
    for (const b of bytes) data.push(b);

    const totalData = dataPerBlock * numBlocks;
    data.push(0);
    while (data.length < totalData) {
      data.push(0xec, 0x11);
    }
    data.length = totalData;

    placeData(m, new Uint8Array(data), ecPerBlock);
    applyMask(m, 0);
    drawFormatBits(m, 0);

    return m;
  }

  function toDataURL(matrix, scale, margin) {
    scale = scale || 6; margin = margin || 4;
    const size = matrix.length;
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = (size + margin * 2) * scale;
    const ctx = canvas.getContext("2d");
    ctx.fillStyle = "#ffffff";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    ctx.fillStyle = "#000000";
    for (let r = 0; r < size; r++) {
      for (let c = 0; c < size; c++) {
        if (matrix[r][c]) {
          ctx.fillRect((c + margin) * scale, (r + margin) * scale, scale, scale);
        }
      }
    }
    return canvas.toDataURL();
  }

  return { generate, toDataURL };
})();

function showShareQR(contact) {
  if (!contact || !contact.key) return;
  const payload = `meshcore://contact/add?public_key=${contact.key}&name=${encodeURIComponent(contact.name || "")}&type=1`;
  try {
    const matrix = MeshtopQR.generate(payload);
    const url = MeshtopQR.toDataURL(matrix, 6, 4);
    const win = window.open("", "_blank", "width=420,height=520");
    if (win) {
      win.document.write(
        '<html><head><title>Share Contact — MESHtop</title></head>' +
        '<body style="display:flex;align-items:center;justify-content:center;height:100vh;margin:0;background:#f5f5f5;font-family:system-ui,sans-serif">' +
        '<div style="text-align:center">' +
        '<img src="' + url + '" style="border:16px solid #fff;box-shadow:0 2px 12px rgba(0,0,0,.15);max-width:90vw;max-height:80vh">' +
        '<p style="margin-top:12px;color:#333">Scan to add: <b>' + (contact.name || contact.key.slice(0, 16) + "…") + '</b></p>' +
        '</div></body></html>'
      );
      win.document.close();
    }
  } catch (e) {
    console.error("QR generation failed:", e);
    alert("Could not generate QR code: " + e.message);
  }
}
