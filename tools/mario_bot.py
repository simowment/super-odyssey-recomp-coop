#!/usr/bin/env python3
"""
Local Co-op Test Bot ("BotLuigi") for Super Odyssey PC Recomp Co-op (Protocol v3).

Connects over UDP to your running Host session (default 127.0.0.1:47910),
follows you into any stage, runs/jumps around you, and periodically throws
its 3D Cappy so you can test 3D Name Tags, Kingdom Map Pins, Head-Bounce,
Cappy-Bounce, and Costume Sync in-game without opening a second game window.
"""
import argparse
import math
import socket
import struct
import time

COOP_MAGIC = 0x5043444F
COOP_PROTO_V = 3

PKT_HELLO = 1
PKT_WELCOME = 2
PKT_POSE = 3
PKT_EVENT = 4
PKT_ACK = 5
PKT_PING = 6
PKT_PONG = 7
PKT_PEER_INFO = 8
PKT_BYE = 9

EVT_STAGE_CHANGE = 1
EVT_COSTUME_CHANGE = 9

HDR_FMT = "<IBBBBI"
HELLO_FMT = "<IBBBBI24s48sb3s24s24s"
WELCOME_FMT = "<IBBBBIbb2s24s48s24s24s"
POSE_FMT = "<IBBBBII3f4f24sB3s3f4f24s"
EVENT_FMT = "<IBBBBIBBBBI48s48s24s"
ACK_FMT = "<IBBBBII"
PING_FMT = "<IBBBBIQ"
PEER_INFO_FMT = "<IBBBBIBBHb3s24s48s24s24s"


def fnv1a_32(s: str) -> int:
    h = 2166136261
    for b in s.encode("utf-8", errors="ignore"):
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def pack_str(s: str, n: int) -> bytes:
    raw = s.encode("utf-8", errors="ignore")[: n - 1]
    return raw + b"\x00" * (n - len(raw))


def unpack_str(b: bytes) -> str:
    return b.split(b"\x00", 1)[0].decode("utf-8", errors="ignore")


def quat_from_yaw(yaw: float):
    half = yaw * 0.5
    return (0.0, math.sin(half), 0.0, math.cos(half))


def main():
    ap = argparse.ArgumentParser(description="Mario Co-op Test Bot (ODCP v3)")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=47910)
    ap.add_argument("--name", default="BotLuigi")
    ap.add_argument("--body", default="MarioColorLuigi")
    ap.add_argument("--cap", default="MarioColorLuigi")
    ap.add_argument("--radius", type=float, default=95.0)
    ap.add_argument("--face-camera", action="store_true", help="Stand still facing +Z camera for visual inspection")
    ap.add_argument("--test-anim", default="", help="Override animation for visual testing (e.g. Run)")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setblocking(False)
    target = (args.host, args.port)

    connected = False
    peer_id = 0
    stage = ""
    host_pos = [0.0, 0.0, 0.0]
    prev_host_y = None
    has_host_pose = False
    bot_pos = [0.0, 0.0, 0.0]
    bot_yaw = 0.0
    has_bot_pos = False
    trail = []  # ordered queue of grounded Host footprints (x, y, z) so BotLuigi follows terrain slopes!
    last_host_rx = 0.0
    last_hello = 0.0
    last_pose = 0.0
    last_ping = 0.0
    pose_seq = 0
    rel_seq = 0
    t0 = time.monotonic()

    print(
        f"[bot] '{args.name}' (body={args.body}, cap={args.cap}) ready -> waiting for Host on {args.host}:{args.port} "
        "(press F2 in-game and click Host Game)",
        flush=True,
    )

    try:
        while True:
            now = time.monotonic()

            # Drain incoming UDP packets
            for _ in range(32):
                try:
                    data, _ = sock.recvfrom(1024)
                except BlockingIOError:
                    break
                except OSError:
                    break

                if len(data) < 12:
                    continue
                magic, ver, ptype, pid, flags, seq = struct.unpack_from(HDR_FMT, data, 0)
                if magic != COOP_MAGIC or ver != COOP_PROTO_V:
                    continue
                last_host_rx = now

                if ptype == PKT_WELCOME and len(data) >= struct.calcsize(WELCOME_FMT):
                    _, _, _, _, _, _, assigned, hsc, _, hname, hstage, _, _ = struct.unpack_from(
                        WELCOME_FMT, data, 0
                    )
                    was_conn = connected
                    connected = True
                    peer_id = assigned & 0xFF
                    hs = unpack_str(hstage)
                    if hs and hs != stage:
                        stage = hs
                    if not was_conn:
                        print(
                            f"[bot] Connected to '{unpack_str(hname)}' as peer #{peer_id} (stage='{stage}')",
                            flush=True,
                        )
                        rel_seq += 1
                        cev = struct.pack(
                            EVENT_FMT,
                            COOP_MAGIC, COOP_PROTO_V, PKT_EVENT, peer_id, 0, rel_seq,
                            EVT_COSTUME_CHANGE, peer_id, 0, 0, 0,
                            pack_str(args.body, 48), pack_str(args.cap, 48), pack_str(args.name, 24),
                        )
                        sock.sendto(cev, target)
                        if stage:
                            rel_seq += 1
                            ev = struct.pack(
                                EVENT_FMT,
                                COOP_MAGIC, COOP_PROTO_V, PKT_EVENT, peer_id, 0, rel_seq,
                                EVT_STAGE_CHANGE, peer_id, 0, 0, 0xFFFFFFFF,
                                pack_str(stage, 48), b"\x00" * 48, pack_str(args.name, 24),
                            )
                            sock.sendto(ev, target)

                elif ptype == PKT_POSE and len(data) >= struct.calcsize(POSE_FMT):
                    fields = struct.unpack_from(POSE_FMT, data, 0)
                    if pid == 1:
                        hx, hy, hz = fields[7], fields[8], fields[9]
                        hanim = unpack_str(fields[14])
                        host_pos[0], host_pos[1], host_pos[2] = hx, hy, hz
                        has_host_pose = True
                        # Only record grounded footprints (ignore mid-air jumps/falls so BotLuigi never floats!)
                        in_air = any(k in hanim for k in ("Jump", "Fall", "Dive", "Spin", "Fly", "HipDrop", "Throw"))
                        y_stable = (prev_host_y is None) or (abs(hy - prev_host_y) < 14.0)
                        prev_host_y = hy
                        if not has_bot_pos:
                            bot_pos[0], bot_pos[1], bot_pos[2] = hx + args.radius, hy, hz + 10.0
                            bot_yaw = math.atan2(hx - bot_pos[0], hz - bot_pos[2])
                            has_bot_pos = True
                            trail.append((hx, hy, hz))
                        elif not in_air and y_stable:
                            if not trail or math.hypot(hx - trail[-1][0], hz - trail[-1][2]) >= 22.0 or abs(hy - trail[-1][1]) >= 10.0:
                                trail.append((hx, hy, hz))
                                if len(trail) > 160:
                                    trail.pop(0)

                elif ptype == PKT_PEER_INFO and len(data) >= struct.calcsize(PEER_INFO_FMT):
                    fields = struct.unpack_from(PEER_INFO_FMT, data, 0)
                    if fields[6] == 1:  # host
                        hs = unpack_str(fields[12])
                        if hs and hs != stage:
                            stage = hs
                            rel_seq += 1
                            ev = struct.pack(
                                EVENT_FMT,
                                COOP_MAGIC, COOP_PROTO_V, PKT_EVENT, peer_id, 0, rel_seq,
                                EVT_STAGE_CHANGE, peer_id, 0, 0, 0xFFFFFFFF,
                                pack_str(stage, 48), b"\x00" * 48, pack_str(args.name, 24),
                            )
                            sock.sendto(ev, target)
                            print(f"[bot] Followed Host into stage '{stage}'", flush=True)

                elif ptype == PKT_EVENT and len(data) >= struct.calcsize(EVENT_FMT):
                    fields = struct.unpack_from(EVENT_FMT, data, 0)
                    # Always ACK reliable events
                    ack = struct.pack(ACK_FMT, COOP_MAGIC, COOP_PROTO_V, PKT_ACK, peer_id, 0, 0, seq)
                    sock.sendto(ack, target)
                    evt_type = fields[6]
                    if evt_type == EVT_STAGE_CHANGE and fields[7] == 1:
                        hs = unpack_str(fields[11])
                        if hs and hs != stage:
                            stage = hs
                            rel_seq += 1
                            ev = struct.pack(
                                EVENT_FMT,
                                COOP_MAGIC, COOP_PROTO_V, PKT_EVENT, peer_id, 0, rel_seq,
                                EVT_STAGE_CHANGE, peer_id, 0, 0, 0xFFFFFFFF,
                                pack_str(stage, 48), b"\x00" * 48, pack_str(args.name, 24),
                            )
                            sock.sendto(ev, target)
                            print(f"[bot] Followed Host into stage '{stage}'", flush=True)

                elif ptype == PKT_BYE:
                    print("[bot] Host closed session; waiting for next Host...", flush=True)
                    connected = False
                    has_host_pose = False

            # Timeout check
            if connected and (now - last_host_rx) > 6.0:
                print("[bot] Host timed out; waiting to reconnect...", flush=True)
                connected = False
                has_host_pose = False

            # Handshake while disconnected
            if not connected and (now - last_hello) >= 0.4:
                last_hello = now
                pkt = struct.pack(
                    HELLO_FMT,
                    COOP_MAGIC, COOP_PROTO_V, PKT_HELLO, 0, 0, 0,
                    pack_str(args.name, 24),
                    pack_str(stage, 48),
                    -1,
                    b"\x00\x00\x00",
                    pack_str(args.body, 24),
                    pack_str(args.cap, 24),
                )
                try:
                    sock.sendto(pkt, target)
                except OSError:
                    pass

            # Keepalive ping (1 Hz)
            if connected and (now - last_ping) >= 1.0:
                last_ping = now
                ping = struct.pack(
                    PING_FMT,
                    COOP_MAGIC, COOP_PROTO_V, PKT_PING, peer_id, 0, 0,
                    int((now - t0) * 1_000_000),
                )
                sock.sendto(ping, target)

            # 20 Hz Bot: follows Host's walked ground trail so he stays grounded on slopes/hills!
            if connected and has_host_pose and (now - last_pose) >= 0.050:
                last_pose = now
                dt = now - t0
                cap_active = 0
                cx, cy, cz = bot_pos[0], bot_pos[1] + 95.0, bot_pos[2]
                cq = (0.0, 0.0, 0.0, 1.0)

                if args.face_camera:
                    # Stand still beside Host facing the camera (+Z) for clear visual inspection
                    bx = host_pos[0] + args.radius
                    by = host_pos[1]
                    bz = host_pos[2] + 10.0
                    yaw = 0.0
                    anim = args.test_anim if args.test_anim else "Wait"
                else:
                    # Measure distance from BotLuigi to Host; follow grounded trail waypoint-by-waypoint
                    dist_to_host = math.hypot(host_pos[0] - bot_pos[0], host_pos[2] - bot_pos[2])
                    if dist_to_host > 2200.0 and trail:
                        # Catch-up teleport to latest grounded point if Host warped/launched far away
                        bot_pos[0], bot_pos[1], bot_pos[2] = trail[-1]
                        trail = [trail[-1]]
                        dist_to_host = math.hypot(host_pos[0] - bot_pos[0], host_pos[2] - bot_pos[2])

                    # Pop trail points we've already stepped past while leaving ~radius spacing behind Host
                    while len(trail) > 1:
                        wx, wy, wz = trail[0]
                        d_wp = math.hypot(wx - bot_pos[0], wz - bot_pos[2])
                        if d_wp < 32.0:
                            trail.pop(0)
                        else:
                            break

                    if dist_to_host > args.radius + 15.0 and trail:
                        # Advance smoothly along the real walked ground trail at Mario's true running speed (~840 u/s)
                        speed = 42.0 if dist_to_host < 320.0 else min(78.0, 42.0 + (dist_to_host - 320.0) * 0.08)
                        rem = speed
                        while rem > 0.1 and trail:
                            tx, ty, tz = trail[0]
                            dx = tx - bot_pos[0]
                            dy = ty - bot_pos[1]
                            dz = tz - bot_pos[2]
                            seg = math.hypot(dx, dz)
                            if seg < 1e-3:
                                bot_pos[1] = ty
                                if len(trail) > 1:
                                    trail.pop(0)
                                    continue
                                break
                            # Stop once we reach ~radius from Host
                            if len(trail) == 1:
                                stop_dist = max(0.0, dist_to_host - args.radius)
                                step = min(rem, seg, stop_dist)
                            else:
                                step = min(rem, seg)
                            if step <= 0.1:
                                break
                            frac = step / seg
                            bot_pos[0] += dx * frac
                            bot_pos[1] += dy * frac
                            bot_pos[2] += dz * frac
                            bot_yaw = math.atan2(dx, dz)
                            rem -= step
                            dist_to_host = math.hypot(host_pos[0] - bot_pos[0], host_pos[2] - bot_pos[2])
                            if seg - step < 8.0 and len(trail) > 1:
                                trail.pop(0)
                            elif len(trail) == 1:
                                break
                        anim = "Dash" if speed > 52.0 else "Run"
                    else:
                        # Settled right beside Host on ground: face Host, idle, and periodically throw Cappy
                        if trail:
                            bot_pos[1] += (trail[0][1] - bot_pos[1]) * 0.35
                        hdx = host_pos[0] - bot_pos[0]
                        hdz = host_pos[2] - bot_pos[2]
                        if math.hypot(hdx, hdz) > 1.0:
                            bot_yaw = math.atan2(hdx, hdz)
                        cycle = dt % 9.0
                        if 5.5 <= cycle <= 8.2:
                            cap_t = cycle - 5.5
                            anim = "Wait"
                            cap_active = 1
                            reach = min(1.0, cap_t / 0.25) * 110.0
                            dist = math.hypot(hdx, hdz) or 1.0
                            cx = bot_pos[0] + (hdx / dist) * reach
                            cy = bot_pos[1] + 95.0
                            cz = bot_pos[2] + (hdz / dist) * reach
                            cq = quat_from_yaw(dt * 18.0)
                        else:
                            anim = "Wait"

                    bx, by, bz = bot_pos[0], bot_pos[1], bot_pos[2]
                    yaw = bot_yaw

                bq = quat_from_yaw(yaw)
                pose_seq += 1
                pkt = struct.pack(
                    POSE_FMT,
                    COOP_MAGIC, COOP_PROTO_V, PKT_POSE, peer_id, 0, pose_seq,
                    fnv1a_32(stage),
                    bx, by, bz,
                    bq[0], bq[1], bq[2], bq[3],
                    pack_str(anim, 24),
                    cap_active,
                    b"\x00\x00\x00",
                    cx, cy, cz,
                    cq[0], cq[1], cq[2], cq[3],
                    b"\x00" * 24,
                )
                sock.sendto(pkt, target)

            time.sleep(0.015)
    except KeyboardInterrupt:
        if connected:
            bye = struct.pack(HDR_FMT, COOP_MAGIC, COOP_PROTO_V, PKT_BYE, peer_id, 0, 0)
            sock.sendto(bye, target)
        print("[bot] Stopped.", flush=True)


if __name__ == "__main__":
    main()
