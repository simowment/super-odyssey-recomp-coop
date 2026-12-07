import { DurableObject } from "cloudflare:workers";

// Binary WebSocket room relay for Super Odyssey PC Recomp Co-op.
// One Durable Object per 6-character room code (e.g. /room/K7M4P2?role=host|client).
// Envelope:
//   Client -> Relay: [raw ODCP packet]
//   Relay -> Host:   [slot (1..4)] [raw ODCP packet]
//   Host -> Relay:   [target_slot (0=all, 1..4=specific)] [raw ODCP packet]
//   Relay -> Client: [raw ODCP packet]

const MAX_CLIENTS = 4;
const BYE_HEADER = new Uint8Array([0x4f, 0x44, 0x43, 0x50, 0x01, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00]);

export class RoomRelay extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
  }

  async fetch(request) {
    if (request.headers.get("Upgrade") !== "websocket") {
      return new Response("Super Odyssey Co-op Relay OK\n", { status: 200 });
    }

    const url = new URL(request.url);
    const role = url.searchParams.get("role") === "host" ? "host" : "client";

    const existing = this.ctx.getWebSockets();
    let slot = 0;

    if (role === "host") {
      // Replace any stale host socket in the same room
      for (const ws of existing) {
        const meta = ws.deserializeAttachment();
        if (meta && meta.role === "host") {
          try { ws.close(1000, "Host replaced"); } catch {}
        }
      }
    } else {
      const used = new Set();
      let hasHost = false;
      for (const ws of existing) {
        const meta = ws.deserializeAttachment();
        if (!meta) continue;
        if (meta.role === "host") hasHost = true;
        else if (meta.slot) used.add(meta.slot);
      }
      if (!hasHost) {
        return new Response("Room not found", { status: 404 });
      }
      for (let cand = 1; cand <= MAX_CLIENTS; cand++) {
        if (!used.has(cand)) { slot = cand; break; }
      }
      if (slot === 0) {
        return new Response("Room full", { status: 409 });
      }
    }

    const pair = new WebSocketPair();
    const [clientWs, serverWs] = Object.values(pair);
    this.ctx.acceptWebSocket(serverWs);
    serverWs.serializeAttachment({ role, slot });

    return new Response(null, { status: 101, webSocket: clientWs });
  }

  async webSocketMessage(ws, message) {
    if (!(message instanceof ArrayBuffer)) return;
    const data = new Uint8Array(message);
    if (data.byteLength < 12 || data.byteLength > 1024) return;

    const meta = ws.deserializeAttachment();
    if (!meta) return;

    const sockets = this.ctx.getWebSockets();

    if (meta.role === "host") {
      if (data.byteLength < 13) return;
      const targetSlot = data[0];
      const payload = data.subarray(1);
      for (const peer of sockets) {
        if (peer === ws) continue;
        const pm = peer.deserializeAttachment();
        if (!pm || pm.role !== "client") continue;
        if (targetSlot === 0 || pm.slot === targetSlot) {
          try { peer.send(payload); } catch {}
        }
      }
    } else {
      const wrapped = new Uint8Array(1 + data.byteLength);
      wrapped[0] = meta.slot & 0xff;
      wrapped.set(data, 1);
      for (const peer of sockets) {
        const pm = peer.deserializeAttachment();
        if (pm && pm.role === "host") {
          try { peer.send(wrapped); } catch {}
          break;
        }
      }
    }
  }

  async webSocketClose(ws) {
    const meta = ws.deserializeAttachment();
    if (!meta) return;
    const sockets = this.ctx.getWebSockets();

    if (meta.role === "host") {
      for (const peer of sockets) {
        if (peer === ws) continue;
        try {
          peer.send(BYE_HEADER);
          peer.close(1000, "Host left");
        } catch {}
      }
    } else if (meta.slot) {
      const bye = new Uint8Array(1 + BYE_HEADER.length);
      bye[0] = meta.slot & 0xff;
      bye.set(BYE_HEADER, 1);
      for (const peer of sockets) {
        const pm = peer.deserializeAttachment();
        if (pm && pm.role === "host") {
          try { peer.send(bye); } catch {}
          break;
        }
      }
    }
  }

  async webSocketError(ws) {
    await this.webSocketClose(ws);
  }
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const m = url.pathname.match(/^\/room\/([A-Z0-9]{4,12})$/i);
    if (!m) {
      return new Response("Super Odyssey Co-op Relay\nConnect via WebSocket: /room/<CODE>?role=host|client\n", {
        status: 200,
        headers: { "content-type": "text/plain" },
      });
    }
    const roomCode = m[1].toUpperCase();
    const stub = env.ROOM_RELAY.getByName(roomCode);
    return stub.fetch(request);
  },
};
