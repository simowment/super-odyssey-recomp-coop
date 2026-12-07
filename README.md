# Super Odyssey PC Recomp — Online Co-op & Cutscene Skip Mod

Native Windows x64 **Online Co-op** + **Cutscene Skip** mods for **Super Odyssey PC Recomp (v1.3.1)** running **Super Mario Odyssey v1.4.1**.

No Switch server, no external relay, no extra launcher required — drop `winmm.dll` and the `mods/SkipCutscenes` folder into your Super Odyssey PC Recomp directory, launch the game, and press **`F2`** to host or join a co-op session.

---

## Features

### Online Co-op (`winmm.dll` native PC plugin)
- **Up to 5 Players (Host + 4 Remote 3D Mario Puppets):** Renders real in-engine 3D Mario actors (full lighting, shadows, animations, and poses) using `PlayerFunction::initMarioModelActor`.
- **Smooth 20 Hz UDP Netcode + Interpolation:** Star-topology UDP networking (`default port 47910`) with 80 ms linear + quaternion slerp interpolation so remote Marios glide smoothly at 60/120+ FPS.
- **Easy Joining:**
  - **10-Character Typo-Forgiving Join Codes** (`XXXX-XXXX-XX`, Crockford Base32 encoding IPv4 + Port + checksum, one-click Copy to Clipboard).
  - **Automatic LAN Discovery:** Hosting broadcasts on UDP `47911`; LAN hosts appear in the `F2` menu with a 1-click **Join** button.
  - **Automatic UPnP Port Forwarding:** Uses Windows `HNetCfg.NATUPnP` to map the UDP port automatically when supported by your router (and unmaps it cleanly on exit).
  - **Direct `IP:Port` Join:** Works over localhost, LAN, Tailscale/ZeroTier, Hamachi, or port-forwarded internet connections.
- **Shared Co-op World Events (Reliable Channel):**
  - **Power Moons (`GameDataFunction::setGotShine`):** Collecting a Power Moon shares it reliably to connected peers and removes the collected Moon in their world.
  - **Checkpoints (`CheckpointFlag::exeGet`):** Activating a Checkpoint Flag syncs it to peers in the same stage.
- **Live HUD & `F2` Co-op / Debug Menu:**
  - Unobtrusive top-left HUD badge showing session status, player count, Join Code / ping, stage name, and toast notifications.
  - Press **`F2`** anytime to open the Co-op & Debug menu: Host/Join controls, LAN browser, connected player list with **TP to Peer**, live coordinates & animation readout, and Save/Load Position + Hop debug tools.

### Cutscene Skip Mod (`mods/SkipCutscenes/exefs/1.4.1.pchtxt`)
- Skips the slow opening sequence on a new save (Joy-Con splash timer, `FirstSequenceScene`, Bowser Airship intro, post-opening black hold, and Cap Kingdom wake-up demo) — lands directly in playable Cap Kingdom in ~4 seconds.
- Makes cutscenes immediately skippable (`WorldIntro`, `DemoOpening`, etc.) via clean ARM64 ExeFS patches targeting Super Mario Odyssey **v1.4.1** (`build ID b424be150a8e7d78701cbe7a439d9ebf`).

---

## Compatibility

- **Host Executable:** `SuperOdysseyRecomp.exe` v1.3.1 (Windows x64)
- **Game Version:** Super Mario Odyssey **v1.4.1** (`main` NSO build ID `b424be150a8e7d78701cbe7a439d9ebf`)

---

## Installation

1. Build from source (see below) or download the latest release archive.
2. Copy **`winmm.dll`** into your `Super Odyssey PC Recomp` folder (next to `SuperOdysseyRecomp.exe`).
3. *(Optional, recommended for fast starts)* Copy **`mods/SkipCutscenes/exefs/1.4.1.pchtxt`** into `<Super Odyssey PC Recomp>/mods/SkipCutscenes/exefs/1.4.1.pchtxt`.
4. Launch `SuperOdysseyRecomp.exe`. You will see the **`Odyssey Co-op | ... | F2 Menu`** badge in the top-left corner.

> **Uninstall:** Simply delete `winmm.dll` (and `mods/SkipCutscenes/` if installed). Your saves and game files are never modified.

---

## How to Play Co-op

1. Press **`F2`** in-game to open the **Super Odyssey Co-op & Debug** menu.
2. **Host:**
   - Enter your player name and click **Host Game (UPnP + LAN)** (or **Host LAN Only**).
   - Click **Copy Code** and send the 10-character Join Code (`XXXX-XXXX-XX`) to your friends.
   - If your router does not support UPnP, forward UDP port `47910` (or use a virtual LAN such as Tailscale / ZeroTier and share the Join Code or `IP:47910`).
3. **Join:**
   - If you are on the same LAN, click **Join** next to your friend's session under **LAN Games Found**.
   - Otherwise, paste the **Join Code** (or `IP:Port`) into **Code / IP:Port** and click **Join Session**.
4. **Same Kingdom:** When two players are in the same stage, each player's 3D Mario puppet appears automatically. Use **TP to Peer** in the `F2` menu to teleport straight to a friend in the same stage.

### Command-Line / Environment Variables (Quick Launch & Testing)

You can also auto-host or auto-join on launch using environment variables:

| Variable | Example | Description |
| :--- | :--- | :--- |
| `ODYSSEY_COOP_MODE` | `host` or `join` | Automatically host or join on startup |
| `ODYSSEY_COOP_PORT` | `47910` | Host UDP port (default `47910`) |
| `ODYSSEY_COOP_ADDR` | `R2M0-30NV-4S` or `127.0.0.1:47910` | Join Code or `IP:Port` when `MODE=join` |
| `ODYSSEY_COOP_NAME` | `Mario` | Player display name |
| `ODYSSEY_COOP_UPNP` | `0` | Disable UPnP port mapping when hosting |
| `ODYSSEY_COOP_LOG` | `coop.log` | Override log file path (default `odyssey_coop.log`) |

---

## Building from Source

Requires **MinGW-w64 (`gcc`)** on Windows x64 (tested with MinGW-w64 GCC 15.2.0) and PowerShell.

```powershell
# Build winmm.dll and run the offline netcode unit tests (no install)
.\build.ps1 -NoInstall -Test

# Build, run tests, and install into your Super Odyssey PC Recomp folder
.\build.ps1 -GameDir "C:\Path\To\Super Odyssey PC Recomp" -Test
```

### Project Layout

```text
odyssey-recomp-coop/
├── build.ps1                         # Build, test, and install script (MinGW-w64 gcc)
├── mods/SkipCutscenes/exefs/
│   └── 1.4.1.pchtxt                  # ExeFS cutscene-skip patches for SMO v1.4.1
├── src/
│   ├── winmm_proxy.c / winmm.def     # Clean winmm.dll proxy loader & bootstrap thread
│   ├── hook.h / hook.c               # Near-allocated x86-64 trampoline detour engine + gamelib resolver
│   ├── guest_cpu.h                   # Recompiled ARM64 guest CPU register context & module tables
│   ├── game_v141.h / game_v141.c     # SMO v1.4.1 hooks, 3D Mario puppet pool, Moon & Checkpoint sync
│   ├── net.h / net.c                 # UDP star netcode, 80ms interpolation, reliable events, Join Codes, LAN
│   ├── upnp.h / upnp.c               # Async Windows COM UPnP UDP port mapper
│   ├── ui_imgui.h / ui_imgui.c       # Per-frame ImGui HUD pill & interactive F2 Co-op/Debug menu
│   └── coop_log.h / coop_log.c       # Thread-safe runtime logger
└── tests/
    └── test_net.c                    # Offline unit tests (Join Codes, IP parsing, loopback UDP handshake/sync)
```

---

## Known Limitations & Roadmap

- Puppet models currently spawn in Mario's standard outfit (`"Mario"`). Syncing custom costumes, thrown Cappy position, and captured enemies is planned for future updates.
- Power Moon and Checkpoint Flag sync applies immediately when both players are in the same stage; cross-stage warp-to-friend is planned next.

---

## Legal Disclaimer & Credits

- This repository contains **only original C source code and small IPS/pchtxt offset patches**. It contains **zero** Nintendo game files, ROMs, assets, binaries, or extracted data. You must legally own Super Mario Odyssey (v1.4.1) and use it with [Super Odyssey PC Recomp](https://github.com/Simon3Sarkis/super-odyssey-pc-recomp).
- Not affiliated with or endorsed by Nintendo.
- **AI Disclosure:** This mod (reverse-engineering v1.4.1 offsets, C proxy/hook/netcode/UI implementation, cutscene-skip patches, and automated two-instance verification) was created collaboratively with AI assistance.
- Licensed under the [MIT License](LICENSE).
