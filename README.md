# Super Odyssey PC Recomp — Online Co-op & Cutscene Skip Mod

Native Windows x64 **Online Co-op** + **Cutscene Skip** mods for **Super Odyssey PC Recomp (v1.3.1)** running **Super Mario Odyssey v1.4.1**.

Play with up to **5 players** using 1-click **Copy & Paste Invite Codes**, **6-character Online Room Codes** (zero port forwarding, works through any router/CGNAT), **automatic STUN + UPnP Direct P2P**, or **automatic LAN discovery**.

---

## Quick Install (Average Users — No Compiling!)

1. Download **`SuperOdysseyCoop-v0.4.0-windows-x64.zip`** from [**Releases**](https://github.com/simowment/super-odyssey-recomp-coop/releases/latest).
2. Extract the zip directly into your **`Super Odyssey PC Recomp`** folder (so `winmm.dll` sits next to `SuperOdysseyRecomp.exe`, and `mods/SkipCutscenes/exefs/1.4.1.pchtxt` is inside `mods/`).
3. Launch `SuperOdysseyRecomp.exe` and press **`F2`** anytime to open the Co-op menu!

> **Uninstall:** Delete `winmm.dll` (and `mods/SkipCutscenes/` if desired). Your saves and game files are never modified.

---

## How to Play Online (3 Clicks)

Press **`F2`** in-game to open **Super Odyssey Online Co-op**:

### Option A: Direct Online / LAN (Zero Setup)
1. **Host:** Click **`Host Game (Auto Online UPnP + STUN + LAN)`**.
   - Automatically maps your port via UPnP and discovers your public IP via STUN (`stun.cloudflare.com` / `stun.l.google.com`).
   - Your **Invite Code** (`XXXX-XXXX-XX`) is **automatically copied to your clipboard**. Send it to your friend on Discord/chat!
2. **Friend:** Copy the code, press **`F2`**, and click **`Paste Invite Code & Join`**. (Or on the same Wi-Fi/LAN, just click **`Join`** under **Friends on Local Network**!)

### Option B: 6-Character Online Rooms (Works Behind ANY Router / CGNAT / College Wi-Fi)
If your router blocks direct UDP or uses CGNAT (the `F2` menu will tell you `LAN Ready`), deploy the free 60-second **Cloudflare Workers Relay** included in [`relay/`](relay/README.md):
1. Run `cd relay/cloudflare && npx wrangler login && npx wrangler deploy` (free tier: 100k req/day).
2. Paste your `wss://...workers.dev` URL into **Show Advanced & Debug -> Paste Relay URL** (saved automatically to `odyssey_coop.ini`).
3. Click **`Create Online Room`** — you get a 6-character code like **`MARIO2`**, or click **`Copy Full Link`** so your friend doesn't even need to paste a Relay URL — they just click **`Paste Invite Code & Join`**!

---

## Features

### Online Co-op (`winmm.dll`)
- **Up to 5 Players (Host + 4 Remote 3D Mario & Thrown Cappy Puppets):** Real in-engine 3D Mario actors (`PlayerFunction::initMarioModelActor`) wearing each player's synced **Costume (Body & Cap)**, live **Capture tracking** (`PlayerHackKeeper` follows your captured Frog/T-Rex/Goomba/etc.), plus 4 pooled 3D `"MarioCap"` thrown Cappy puppets.
- **Find Friends Instantly (3D World + In-Game Kingdom Map):**
  - **Floating 3D Name Tags & Off-Screen Direction Arrows:** Live camera-projected name tags above every friend (with `[Capture]` badges and distance in meters), plus edge-of-screen directional arrows when friends are off-camera.
  - **In-Game Kingdom Map Friend Pins:** Open the Kingdom Map (`-` / `M`) to see pulsing color-coded pins with player names locked directly onto the map (tracks panning & zooming in real time via `MapLayout::updateIconPos`), plus a legend for friends in other kingdoms.
- **Seamless Co-op Gameplay & Physics:**
  - **Head-Bounce & Remote Cappy-Bounce:** Bounce off a friend's head or their thrown Cappy mid-air (`al::setVelocity`, toggleable in `F2`).
  - **Auto-Follow Host + Post-Warp Exact TP:** Clients optionally auto-follow the Host into kingdoms/sub-areas with matching `scenarioNo`, and both `Auto-Follow` and manual `Warp to Friend` drop you right beside your friend after the stage loads.
  - **Late-Join Catch-Up:** When a friend joins your stage, already-triggered switches, collected Power Moons, and activated Checkpoints in that stage automatically sync to them.
- **Zero-Typing 1-Click UX:**
  - Auto-saves your name (defaults to Windows username), Relay URL, toggles, and last session in `odyssey_coop.ini`.
  - **Auto-Copy** on Host + **1-Click Paste & Join** from Windows clipboard + **Rejoin Last** button.
  - **Smart Auto-Detect:** Paste a 6-char Room Code (`MARIO2`), a full room link (`wss://.../room/MARIO2`), a 10-char Direct Join Code (`XXXX-XXXX-XX`), or `IP:Port` — the mod automatically picks the right transport.
- **Hybrid Networking (Protocol v3):**
  - **WebSocket Room Relay** (native Windows `winhttp.dll` over HTTPS/WSS port 443 — zero extra DLLs, passes every firewall/CGNAT). Includes both Cloudflare Durable Objects ([`relay/cloudflare/`](relay/cloudflare/worker.js)) and zero-dependency Node.js ([`relay/node/server.mjs`](relay/node/server.mjs)) relays.
  - **Direct UDP P2P** with automatic RFC 5389 **STUN** public IP discovery + NAT keepalive, automatic **UPnP** port mapping, and **LAN** broadcast discovery.
  - Smooth 20 Hz pose updates with 80 ms linear + quaternion slerp interpolation.
- **World State, Enemy, Boss & Progression Sync:**
  - **World State (`al::StageSwitchDirector`):** P-Switches, bridges, doors, gates, platforms, and triggered stage switches sync live across peers.
  - **Enemies & Bosses:** Placed combat enemies and bosses (`al::createPlacementActorFromFactory`) sync kills reliably across all peers. The Host streams 10 Hz authoritative poses for active bosses and nearby enemies, and boss damage/stun/defeat nerve transitions (`Damage`, `BlowDown`, `Dead`, `EndDemo`, `Break`, `Swoon`, `Stun`) sync bidirectionally.
  - **Power Moons, Checkpoints & Coins:** Shared **Power Moons** (`setGotShine`), **Checkpoints** (`CheckpointFlag::exeGet`), **Yellow Coin pickups** (`addCoin`), and **Regional Purple Coins** (`addCoinCollect`).

### Cutscene Skip Mod (`mods/SkipCutscenes/exefs/1.4.1.pchtxt`)
- Skips the slow opening sequence on a new save (Joy-Con splash timer, `FirstSequenceScene`, Bowser Airship intro, post-opening black hold, and Cap Kingdom wake-up demo) — drops you into playable Cap Kingdom in ~4 seconds.
- Makes cutscenes immediately skippable for Super Mario Odyssey **v1.4.1** (`build ID b424be150a8e7d78701cbe7a439d9ebf`).

---

## Compatibility

- **Host Executable:** `SuperOdysseyRecomp.exe` v1.3.1 (Windows x64)
- **Game Version:** Super Mario Odyssey **v1.4.1** (`main` NSO build ID `b424be150a8e7d78701cbe7a439d9ebf`)

---

## Building from Source

Requires **MinGW-w64 (`gcc`)** on Windows x64 and PowerShell:

```powershell
# Build winmm.dll and run the offline unit tests
.\build.ps1 -NoInstall -Test

# Build, test, and install into your Super Odyssey PC Recomp folder
.\build.ps1 -GameDir "C:\Path\To\Super Odyssey PC Recomp" -Test
```

### Environment Variables (Automation & Quick Launch)

| Variable | Example | Description |
| :--- | :--- | :--- |
| `ODYSSEY_COOP_MODE` | `host`, `host_room`, or `join` | Auto-start session on launch |
| `ODYSSEY_COOP_RELAY` | `wss://your-relay.workers.dev` | WebSocket relay base URL |
| `ODYSSEY_COOP_ROOM` | `MARIO2` | Custom room code when `MODE=host_room` |
| `ODYSSEY_COOP_ADDR` | `MARIO2`, `wss://.../room/MARIO2`, `XXXX-XXXX-XX`, or `IP:Port` | Target when `MODE=join` |
| `ODYSSEY_COOP_NAME` | `Mario` | Override player display name |
| `ODYSSEY_COOP_PORT` | `47910` | Direct UDP port (default `47910`) |
| `ODYSSEY_COOP_CONFIG` | `odyssey_coop.ini` | Override settings file path |
| `ODYSSEY_COOP_LOG` | `odyssey_coop.log` | Override log file path |

---

## Project Layout

```text
odyssey-recomp-coop/
├── build.ps1                         # Build, test, and install script (MinGW-w64 gcc)
├── mods/SkipCutscenes/exefs/
│   └── 1.4.1.pchtxt                  # ExeFS cutscene-skip patches for SMO v1.4.1
├── relay/
│   ├── README.md                     # 60-second Cloudflare & Node.js relay deploy guide
│   ├── cloudflare/                   # Free-tier Cloudflare Workers + Durable Objects relay
│   └── node/server.mjs               # Zero-dependency Node.js WebSocket relay
├── src/
│   ├── winmm_proxy.c / winmm.def     # Clean winmm.dll proxy loader & bootstrap thread
│   ├── hook.h / hook.c               # Near-allocated x86-64 trampoline detour engine + gamelib resolver
│   ├── guest_cpu.h                   # Recompiled ARM64 guest CPU register context & module tables
│   ├── game_v141.h / game_v141.c     # SMO v1.4.1 hooks: Mario/Cappy puppets, switches, enemies/bosses, moons/coins, warp
│   ├── net.h / net.c                 # Hybrid UDP + Relay star netcode, 80ms interpolation, reliable events
│   ├── relay.h / relay.c             # Native Windows WinHTTP WebSocket client
│   ├── stun.h / stun.c               # RFC 5389 STUN public IP & mapped port discovery
│   ├── upnp.h / upnp.c               # Async Windows COM UPnP UDP port mapper
│   ├── config.h / config.c           # Persistent odyssey_coop.ini settings
│   ├── ui_imgui.h / ui_imgui.c       # Per-frame ImGui HUD pill & 1-click F2 Co-op menu
│   └── coop_log.h / coop_log.c       # Thread-safe runtime logger
└── tests/
    └── test_net.c                    # Offline unit tests (Join Codes, Room Codes, STUN, loopback UDP)
```

---

## Legal Disclaimer & Credits

- This repository and its releases contain **only original C/JS source code, our compiled `winmm.dll` plugin, and small IPS/pchtxt offset patches**. They contain **zero** Nintendo game files, ROMs, assets, binaries, or extracted data. You must legally own Super Mario Odyssey (v1.4.1) and use it with [Super Odyssey PC Recomp](https://github.com/Simon3Sarkis/super-odyssey-pc-recomp).
- Not affiliated with or endorsed by Nintendo.
- **AI Disclosure:** This mod (v1.4.1 reverse engineering, C proxy/hook/netcode/STUN/relay/UI implementation, cutscene-skip patches, relay servers, and automated two-instance verification) was created collaboratively with AI assistance.
- Licensed under the [MIT License](LICENSE).
