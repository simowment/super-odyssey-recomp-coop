#!/usr/bin/env node
// Zero-dependency Node.js RFC 6455 WebSocket Room Relay for Super Odyssey PC Recomp Co-op.
// Usage: node server.mjs [port]   (default port: 8787, or PORT env var)
// Protocol matches relay/cloudflare/worker.js identically.

import http from "node:http";
import crypto from "node:crypto";

const PORT = Number(process.argv[2] || process.env.PORT || 8787);
const MAX_CLIENTS = 4;
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
const BYE_HEADER = Buffer.from([0x4f, 0x44, 0x43, 0x50, 0x01, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00]);

// rooms: Map<roomCode, { host: Peer | null, clients: Map<slot, Peer> }>
const rooms = new Map();

function encodeWsFrame(opcode, payload) {
  const len = payload.length;
  let hdr;
  if (len < 126) {
    hdr = Buffer.alloc(2);
    hdr[0] = 0x80 | opcode;
    hdr[1] = len;
  } else if (len < 65536) {
    hdr = Buffer.alloc(4);
    hdr[0] = 0x80 | opcode;
    hdr[1] = 126;
    hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.alloc(10);
    hdr[0] = 0x80 | opcode;
    hdr[1] = 127;
    hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  return Buffer.concat([hdr, payload]);
}

function sendBinary(socket, buf) {
  if (!socket || socket.destroyed) return;
  try { socket.write(encodeWsFrame(0x02, buf)); } catch {}
}

function sendClose(socket) {
  if (!socket || socket.destroyed) return;
  try { socket.write(encodeWsFrame(0x08, Buffer.alloc(0))); } catch {}
  try { socket.end(); } catch {}
}

function attachWsPeer(socket, roomCode, role) {
  let room = rooms.get(roomCode);
  if (role === "host") {
    if (!room) {
      room = { host: null, clients: new Map() };
      rooms.set(roomCode, room);
    } else if (room.host) {
      sendClose(room.host.socket);
    }
  } else {
    if (!room || !room.host) {
      socket.write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\nRoom not found");
      socket.destroy();
      return false;
    }
  }

  let slot = 0;
  if (role === "client") {
    for (let cand = 1; cand <= MAX_CLIENTS; cand++) {
      if (!room.clients.has(cand)) { slot = cand; break; }
    }
    if (slot === 0) {
      socket.write("HTTP/1.1 409 Conflict\r\nConnection: close\r\n\r\nRoom full");
      socket.destroy();
      return false;
    }
  }

  const peer = { socket, roomCode, role, slot, buf: Buffer.alloc(0), closed: false };
  if (role === "host") room.host = peer;
  else room.clients.set(slot, peer);

  console.log(`[relay] room=${roomCode} ${role}${slot ? "#" + slot : ""} joined (clients=${room.clients.size})`);

  const cleanup = () => {
    if (peer.closed) return;
    peer.closed = true;
    const r = rooms.get(roomCode);
    if (!r) return;
    if (role === "host" && r.host === peer) {
      r.host = null;
      for (const c of r.clients.values()) {
        sendBinary(c.socket, BYE_HEADER);
        sendClose(c.socket);
      }
      r.clients.clear();
      rooms.delete(roomCode);
      console.log(`[relay] room=${roomCode} closed (host left)`);
    } else if (role === "client" && r.clients.get(slot) === peer) {
      r.clients.delete(slot);
      if (r.host) {
        sendBinary(r.host.socket, Buffer.concat([Buffer.from([slot]), BYE_HEADER]));
      }
      console.log(`[relay] room=${roomCode} client#${slot} left (clients=${r.clients.size})`);
    }
  };

  socket.on("data", (chunk) => {
    peer.buf = Buffer.concat([peer.buf, chunk]);
    while (peer.buf.length >= 2) {
      const b0 = peer.buf[0];
      const b1 = peer.buf[1];
      const opcode = b0 & 0x0f;
      const masked = (b1 & 0x80) !== 0;
      let plen = b1 & 0x7f;
      let off = 2;
      if (plen === 126) {
        if (peer.buf.length < 4) break;
        plen = peer.buf.readUInt16BE(2);
        off = 4;
      } else if (plen === 127) {
        if (peer.buf.length < 10) break;
        plen = Number(peer.buf.readBigUInt64BE(2));
        off = 10;
      }
      const need = off + (masked ? 4 : 0) + plen;
      if (plen > 4096) { socket.destroy(); return; }
      if (peer.buf.length < need) break;

      let payload;
      if (masked) {
        const mask = peer.buf.subarray(off, off + 4);
        payload = Buffer.allocUnsafe(plen);
        for (let i = 0; i < plen; i++) {
          payload[i] = peer.buf[off + 4 + i] ^ mask[i & 3];
        }
      } else {
        payload = peer.buf.subarray(off, off + plen);
      }
      peer.buf = peer.buf.subarray(need);

      if (opcode === 0x08) {
        sendClose(socket);
        cleanup();
        return;
      } else if (opcode === 0x09) {
        try { socket.write(encodeWsFrame(0x0a, payload)); } catch {}
      } else if (opcode === 0x02) {
        const r = rooms.get(roomCode);
        if (!r) continue;
        if (role === "host") {
          if (payload.length < 13) continue;
          const targetSlot = payload[0];
          const inner = payload.subarray(1);
          if (targetSlot === 0) {
            for (const c of r.clients.values()) sendBinary(c.socket, inner);
          } else {
            const c = r.clients.get(targetSlot);
            if (c) sendBinary(c.socket, inner);
          }
        } else if (r.host) {
          sendBinary(r.host.socket, Buffer.concat([Buffer.from([slot]), payload]));
        }
      }
    }
  });

  socket.on("close", cleanup);
  socket.on("error", cleanup);
  return true;
}

const server = http.createServer((req, res) => {
  res.writeHead(200, { "content-type": "text/plain" });
  res.end(`Super Odyssey Co-op Relay OK (active rooms: ${rooms.size})\n`);
});

server.on("upgrade", (req, socket) => {
  const url = new URL(req.url || "/", `http://${req.headers.host || "localhost"}`);
  const m = url.pathname.match(/^\/room\/([A-Z0-9]{4,12})$/i);
  const key = req.headers["sec-websocket-key"];
  if (!m || !key) {
    socket.write("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
    socket.destroy();
    return;
  }

  const roomCode = m[1].toUpperCase();
  const role = url.searchParams.get("role") === "host" ? "host" : "client";

  // Check room availability before sending 101 Switching Protocols
  const room = rooms.get(roomCode);
  if (role === "client" && (!room || !room.host)) {
    socket.write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\nRoom not found");
    socket.destroy();
    return;
  }

  const accept = crypto.createHash("sha1").update(key + WS_GUID).digest("base64");
  socket.write(
    "HTTP/1.1 101 Switching Protocols\r\n" +
    "Upgrade: websocket\r\n" +
    "Connection: Upgrade\r\n" +
    `Sec-WebSocket-Accept: ${accept}\r\n\r\n`
  );
  socket.setNoDelay(true);
  attachWsPeer(socket, roomCode, role);
});

server.listen(PORT, "0.0.0.0", () => {
  console.log(`[relay] Super Odyssey Co-op WebSocket relay listening on ws://0.0.0.0:${PORT}`);
});
