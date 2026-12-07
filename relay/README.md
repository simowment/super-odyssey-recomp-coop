# Super Odyssey Co-op Room Relay

Optional zero-port-forwarding WebSocket relay that gives players **6-character Room Codes** (like `K7M4P2`) working through any router, firewall, or CGNAT over standard HTTPS/WSS port 443.

Choose either deployment option below — both speak the exact same binary WebSocket protocol.

---

## Option 1: Cloudflare Workers (Free Tier, ~60 Seconds)

1. Install Wrangler (or use `npx`) and sign in to a free Cloudflare account:
   ```bash
   cd relay/cloudflare
   npx wrangler login
   npx wrangler deploy
   ```
2. Wrangler prints your live relay URL, e.g.:
   ```text
   https://odyssey-coop-relay.<your-subdomain>.workers.dev
   ```
3. Paste `wss://odyssey-coop-relay.<your-subdomain>.workers.dev` into **Relay URL** in the in-game `F2` menu (or set `relay_url=` in `odyssey_coop.ini`).
4. Click **Create Online Room** — your 6-character code is copied to your clipboard automatically.

---

## Option 2: Self-Host with Node.js (Zero Dependencies)

Requires Node.js 18+ (`npm install` is NOT needed):

```bash
node relay/node/server.mjs 8787
```

Then set **Relay URL** to `ws://<your-server-ip>:8787` (or `wss://...` behind Caddy/nginx/Cloudflare Tunnel).
