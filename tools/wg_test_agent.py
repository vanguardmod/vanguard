#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# VanguardMod is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the
# Free Software Foundation, either version 3 of the License, or (at your
# option) any later version. It is distributed WITHOUT ANY WARRANTY; see
# the GNU General Public License (COPYING.txt) for details.

"""wg_test_agent.py — open test agent for the WolfGuard bridge.

A small, dependency-free (Python 3 standard library only) program that
speaks the public bridge protocol of docs/WG_BRIDGE.md from the agent
side. It exists for two reasons:

  * it proves the protocol is generic: anything that implements the
    document can sit on the other end of qagame's bridge provider, the
    closed WolfGuard agent is just one such program (owner decision D1);
  * it makes the mod's bridge testable without closed code — on the
    local rig, in CI (tests/wolfguard/run_bridge_e2e.sh) and by server
    operators who want to see what their server would send.

What it does:

  * listens on a Unix domain socket (Linux/macOS), creating the bridge
    directory (mode 0750) and writing a fresh 32-byte secret to
    <dir>/bridge.secret (mode 0640) at every start, as the real agent
    does — so the mod's secret rotation is exercised too;
  * runs the handshake (HELLO / AUTH / AUTH_OK) and refuses a mod whose
    MAC is wrong, optionally restricting peers to given uids;
  * prints every event, one line each: "<time> <server#> <type> k=v ...";
  * accepts commands on stdin (interactive, or from a FIFO on the rig):
    act, sub, deny, deny-add, deny-remove, deny-clear, status, log,
    reply, players, stall, close, quit (type "help");
  * v0.9.0 (enforcement path): verdicts of every tier with an end time
    ("until=+1h"), the chat-announcement flag ("announce=0|1") and a
    source; real deny_sync full syncs (also split over several frames)
    and deltas; it remembers each slot's guid_sha256 so a slot number can
    name a player after he was kicked (to unban him again).
  * test switches to provoke the failure paths the mod must handle:
    --wrong-secret, --skip-verify, --stall-after, --no-hello.

Windows named pipes are not implemented here (the standard library has
no public named-pipe server API); the protocol over a pipe is byte-for-
byte the same.

Usage examples:

  tools/wg_test_agent.py --socket /tmp/wg/wg.sock
  tools/wg_test_agent.py --socket /tmp/wg/wg.sock --subscribe check,aim,fire,damage,cmd \\
                         --cmd-slot all --quiet-hot
  tools/wg_test_agent.py --selftest
"""

import argparse
import hashlib
import hmac
import os
import queue
import selectors
import socket
import struct
import sys
import threading
import time

PROTO_VERSION = 1
HDR = struct.Struct(">IH")            # u32 payload length, u16 type (big-endian)
MAX_FRAME = 65536                      # header + payload
MAX_PAYLOAD = MAX_FRAME - HDR.size
LABEL_MOD = b"WGB1 mod->agent"         # MAC label, mod -> agent direction
LABEL_AGENT = b"WGB1 agent->mod"       # MAC label, agent -> mod direction

# Frame types (docs/WG_BRIDGE.md, "Frame types").
T = {
    "hello": 0x01, "auth": 0x02, "auth_ok": 0x03, "error": 0x04, "ping": 0x05, "pong": 0x06,
    "server": 0x10, "client_connect": 0x11, "client_begin": 0x12, "client_userinfo": 0x13,
    "client_disconnect": 0x14, "check": 0x15, "aim": 0x16, "fire": 0x17, "damage": 0x18,
    "cmd": 0x19, "console": 0x1a, "act_result": 0x1b, "stats": 0x1c, "map_end": 0x1d,
    "client_rejected": 0x1e, "deny_ack": 0x1f,
    "subscribe": 0x40, "act": 0x41, "deny_sync": 0x42, "status": 0x43, "log": 0x44,
    "console_reply": 0x45,
}
TNAME = {v: k for k, v in T.items()}
HOT = {"aim", "fire", "damage", "cmd"}


# ---------------------------------------------------------------------
# Wire format helpers
# ---------------------------------------------------------------------

def encode(ftype, fields):
    """Build one frame from a list of (key, value) pairs (keys may repeat)."""
    lines = []
    for k, v in fields:
        v = str(v)
        # Same rule as the mod: printable ASCII only, no CR/LF.
        v = "".join(c if " " <= c <= "~" else "?" for c in v)
        lines.append("%s=%s\n" % (k, v))
    payload = "".join(lines).encode("ascii")
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("frame too large")
    return HDR.pack(len(payload), T[ftype]) + payload


def decode_payload(payload):
    """Payload bytes -> list of (key, value); malformed lines skipped."""
    out = []
    for line in payload.decode("ascii", "replace").split("\n"):
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if not k or len(k) > 32 or any(not (c.islower() or c.isdigit() or c == "_") for c in k):
            continue
        out.append((k, v.rstrip("\r")))
    return out


def first(fields, key, default=""):
    for k, v in fields:
        if k == key:
            return v
    return default


def mac(key, label, agent_nonce, mod_nonce):
    return hmac.new(key, label + agent_nonce + mod_nonce, hashlib.sha256).digest()


def parse_until(v):
    """'+90' (seconds), '+15m', '+2h', '+1d' relative to now, an absolute
    Unix time, or 'none'/'0' (no end). Returns the protocol value as str,
    or '' for "do not send the field"."""
    if v in ("none", ""):
        return ""
    if v.startswith("+"):
        mult = {"s": 1, "m": 60, "h": 3600, "d": 86400}
        unit = v[-1] if v[-1] in mult else "s"
        num = v[1:-1] if v[-1] in mult else v[1:]
        return str(int(time.time()) + int(num) * mult[unit])
    return str(int(v))


# ---------------------------------------------------------------------
# One connection from a qagame (one map of one server)
# ---------------------------------------------------------------------

class Conn:
    def __init__(self, agent, sock, num):
        self.agent = agent
        self.sock = sock
        self.num = num                 # running number, printed as "#n"
        self.rbuf = b""
        self.state = "hello"           # hello -> auth -> ready
        self.nonce = os.urandom(32)
        self.mod_nonce = b""
        self.players = {}              # slot -> dict(sid, guid_sha256, bot, team)
        # (the agent-wide Agent.known keeps slot -> last guid_sha256 even
        # after a disconnect, so "deny-remove <slot>" works after a ban)
        self.counts = {}               # event type -> count
        self.stalled_until = 0.0
        self.act_id = 0

    def send(self, ftype, fields):
        data = encode(ftype, fields)
        try:
            self.sock.sendall(data)
        except OSError as e:
            self.agent.say("#%d send failed: %s" % (self.num, e))

    def start(self):
        if self.agent.args.no_hello:
            self.agent.say("#%d connected, NOT sending hello (--no-hello)" % self.num)
            return
        self.send("hello", [("proto", PROTO_VERSION), ("nonce", self.nonce.hex()),
                            ("agent", "wg-test-agent/1.0")])

    def feed(self, data):
        self.rbuf += data
        while len(self.rbuf) >= HDR.size:
            plen, ftype = HDR.unpack_from(self.rbuf)
            if plen > MAX_PAYLOAD:
                self.agent.say("#%d protocol violation: frame of %d bytes" % (self.num, plen))
                return False
            if len(self.rbuf) < HDR.size + plen:
                break
            payload = self.rbuf[HDR.size:HDR.size + plen]
            self.rbuf = self.rbuf[HDR.size + plen:]
            if not self.handle(ftype, decode_payload(payload)):
                return False
        return True

    def handle(self, ftype, f):
        name = TNAME.get(ftype, "type_0x%02x" % ftype)
        self.counts[name] = self.counts.get(name, 0) + 1
        a = self.agent

        if self.state == "hello":
            if name != "auth":
                a.say("#%d expected auth, got %s" % (self.num, name))
                return False
            try:
                self.mod_nonce = bytes.fromhex(first(f, "nonce"))
                got = bytes.fromhex(first(f, "mac"))
            except ValueError:
                got = b""
            want = mac(a.mac_key, LABEL_MOD, self.nonce, self.mod_nonce)
            if not hmac.compare_digest(want, got) and not a.args.skip_verify:
                a.say("#%d REFUSED: mod MAC wrong (secret mismatch)" % self.num)
                self.send("error", [("reason", "bad mac")])
                return False
            self.send("auth_ok", [("mac", mac(a.mac_key, LABEL_AGENT, self.nonce,
                                               self.mod_nonce).hex())])
            self.state = "ready"
            a.say("#%d authenticated: mod %s %s, protocol %s" % (
                self.num, first(f, "mod"), first(f, "mod_version"), first(f, "proto")))
            if a.args.subscribe is not None:
                fields = [("classes", a.args.subscribe), ("cmd_every", a.args.cmd_every)]
                for s in (a.args.cmd_slot or []):
                    fields.append(("cmd_slot", s))
                self.send("subscribe", fields)
            if a.args.stall_after is not None:
                self.stalled_until = -1.0   # armed: set when the timer fires
                threading.Timer(a.args.stall_after, self.stall, (a.args.stall_for,)).start()
            return True

        if name == "error":
            a.say("#%d mod sent error: %s" % (self.num, first(f, "reason")))
            return False

        # Track players so "act <slot>" can fill in the current session id.
        if name == "client_connect":
            self.players[first(f, "slot")] = {"sid": first(f, "sid"),
                                              "guid_sha256": first(f, "guid_sha256"),
                                              "bot": first(f, "bot"), "team": "-"}
            if first(f, "guid_sha256") not in ("", "-"):
                a.known[first(f, "slot")] = first(f, "guid_sha256")
        elif name == "client_rejected":
            if first(f, "guid_sha256") not in ("", "-"):
                a.known[first(f, "slot")] = first(f, "guid_sha256")
        elif name == "client_begin":
            p = self.players.setdefault(first(f, "slot"), {"sid": first(f, "sid")})
            p["team"] = first(f, "team")
        elif name == "client_disconnect":
            self.players.pop(first(f, "slot"), None)
        elif name == "ping":
            self.send("pong", [])

        if name in HOT and a.args.quiet_hot:
            return True
        a.say("#%d %s %s" % (self.num, name, " ".join("%s=%s" % kv for kv in f)))
        return True

    def stall(self, seconds):
        """Stop reading for a while: the mod's queue fills up and it must
        drop hot events (and count them) instead of blocking."""
        self.stalled_until = time.time() + seconds
        self.agent.say("#%d stalling reads for %.0f s" % (self.num, seconds))


# ---------------------------------------------------------------------
# The agent: listener, connections, command input
# ---------------------------------------------------------------------

class Agent:
    def __init__(self, args):
        self.args = args
        self.sel = selectors.DefaultSelector()
        self.conns = []
        self.nconn = 0
        self.cmds = queue.Queue()
        self.lock = threading.Lock()
        self.last_summary = time.time()
        self.known = {}                # slot -> last guid_sha256 seen (any connection)

    def say(self, text):
        with self.lock:
            sys.stdout.write("%s %s\n" % (time.strftime("%H:%M:%S"), text))
            sys.stdout.flush()

    # -- setup ---------------------------------------------------------

    def setup(self):
        path = self.args.socket
        d = os.path.dirname(os.path.abspath(path))
        os.makedirs(d, mode=0o750, exist_ok=True)
        secret_path = self.args.secret or os.path.join(d, "bridge.secret")

        # A fresh secret at every start, like the real agent: the mod
        # re-reads the file on every connection attempt.
        secret = os.urandom(32)
        fd = os.open(secret_path + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o640)
        with os.fdopen(fd, "w") as fh:
            fh.write(secret.hex() + "\n")
        os.chmod(secret_path + ".tmp", 0o640)
        os.replace(secret_path + ".tmp", secret_path)
        self.mac_key = secret
        if self.args.wrong_secret:
            # Use a key that differs from the file: the mod must refuse us
            # (with --skip-verify), or we refuse the mod (default).
            self.mac_key = hashlib.sha256(b"wrong" + secret).digest()
            self.say("using a WRONG secret on purpose (--wrong-secret)")

        if os.path.exists(path):
            os.unlink(path)          # stale socket from a previous run
        self.lsock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.lsock.bind(path)
        os.chmod(path, 0o660)        # connecting needs write permission
        self.lsock.listen(8)
        self.lsock.setblocking(False)
        self.sel.register(self.lsock, selectors.EVENT_READ, None)
        self.say("listening on %s (secret file %s)" % (path, secret_path))

    def peer_uid(self, sock):
        if hasattr(socket, "SO_PEERCRED"):
            creds = sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize("3i"))
            _pid, uid, _gid = struct.unpack("3i", creds)
            return uid
        return None

    def accept(self):
        sock, _ = self.lsock.accept()
        uid = self.peer_uid(sock)
        if self.args.allow_uid and uid not in self.args.allow_uid:
            self.say("REFUSED connection from uid %s (not in --allow-uid)" % uid)
            sock.close()
            return
        sock.setblocking(True)
        self.nconn += 1
        c = Conn(self, sock, self.nconn)
        self.conns.append(c)
        self.sel.register(sock, selectors.EVENT_READ, c)
        self.say("#%d connection from uid %s" % (c.num, uid))
        c.start()

    def drop(self, c, why):
        try:
            self.sel.unregister(c.sock)
        except (KeyError, ValueError):
            pass
        c.sock.close()
        if c in self.conns:
            self.conns.remove(c)
        self.say("#%d closed (%s); events: %s" % (c.num, why, self.fmt_counts(c)))

    @staticmethod
    def fmt_counts(c):
        return " ".join("%s=%d" % kv for kv in sorted(c.counts.items())) or "none"

    # -- commands ------------------------------------------------------

    def stdin_reader(self):
        for line in sys.stdin:
            self.cmds.put(line.strip())
        self.cmds.put(None)   # EOF

    def current(self):
        ready = [c for c in self.conns if c.state == "ready"]
        return ready[-1] if ready else None

    def command(self, line):
        if not line or line.startswith("#"):
            return True
        parts = line.split()
        cmd, rest = parts[0], parts[1:]
        c = self.current()
        if cmd == "help":
            self.say("commands: act <slot> <tier> [ban_id|-] [until=+1h|<unix>|none] [announce=0|1] "
                     "[source=x] [reason...] | act-sid <slot> <sid> <tier> ... | "
                     "sub <classes> [cmd_every] [cmd_slot...] | deny <n> [per_frame] (full sync of n "
                     "synthetic entries) | deny-add <slot|guid_sha256> <TEMP_BAN|GLOBAL_BAN> "
                     "[ban_id|-] [until] [reason...] | deny-remove <slot|guid_sha256> | deny-clear | "
                     "status <agent> [proof] | log <level> <text> | reply <text> | "
                     "players | counts | stall <seconds> | close | quit")
            return True
        if cmd == "quit":
            return False
        if c is None:
            self.say("no authenticated connection")
            return True
        if cmd in ("act", "act-sid"):
            try:
                slot = rest[0]
                if cmd == "act":
                    sid = c.players.get(slot, {}).get("sid", "")
                    rest = rest[1:]
                else:
                    sid, rest = rest[1], rest[2:]
                tier = rest[0]
                ban = rest[1] if len(rest) > 1 and rest[1] != "-" else ""
                words = rest[2:]
                # Optional key=value options before the reason.
                opts = {}
                while words and "=" in words[0] and words[0].split("=", 1)[0] in (
                        "until", "announce", "source"):
                    k, v = words.pop(0).split("=", 1)
                    opts[k] = v
                reason = " ".join(words) if words else "admin decision"
                # A temporary ban needs an end time (the mod refuses one
                # without); default 24 h like the design's local default
                # (D24) unless "until=none" asks to test that refusal.
                until = parse_until(opts.get("until", "+24h" if tier in ("TEMP_BAN", "3") else "none"))
            except (IndexError, ValueError):
                self.say("usage: act <slot> <tier> [ban_id|-] [until=..] [announce=0|1] "
                         "[source=x] [reason...]")
                return True
            c.act_id += 1
            fields = [("id", "t%d" % c.act_id), ("slot", slot), ("sid", sid), ("tier", tier),
                      ("reason", reason)]
            if ban:
                fields.append(("ban_id", ban))
            if until:
                fields.append(("until", until))
            if "announce" in opts:
                fields.append(("announce", opts["announce"]))
            if "source" in opts:
                fields.append(("source", opts["source"]))
            c.send("act", fields)
            self.say("#%d act sent: %s" % (c.num, " ".join("%s=%s" % kv for kv in fields)))
        elif cmd == "sub":
            fields = [("classes", rest[0] if rest else "")]
            if len(rest) > 1:
                fields.append(("cmd_every", rest[1]))
            for s in rest[2:]:
                fields.append(("cmd_slot", s))
            c.send("subscribe", fields)
        elif cmd == "deny":
            # Full sync of n synthetic GLOBAL_BAN entries (GUIDs nobody
            # has), split into frames of per_frame entries with last=0 on
            # all but the final frame — exercises the mod's staging.
            n = int(rest[0]) if rest else 1
            per = int(rest[1]) if len(rest) > 1 else 400
            entries = ["%s,WG-TEST-%04d,GLOBAL_BAN,0,test" % (
                hashlib.sha256(b"guid%d" % i).hexdigest(), i) for i in range(n)]
            chunks = [entries[i:i + per] for i in range(0, len(entries), per)] or [[]]
            for k, chunk in enumerate(chunks):
                fields = [("mode", "full"), ("last", 1 if k == len(chunks) - 1 else 0)]
                fields += [("entry", e) for e in chunk]
                c.send("deny_sync", fields)
            self.say("#%d deny_sync full: %d entries in %d frame(s)" % (c.num, n, len(chunks)))
        elif cmd == "deny-clear":
            # An empty full sync: the mod's cache becomes empty.
            c.send("deny_sync", [("mode", "full"), ("last", 1)])
            self.say("#%d deny_sync full: 0 entries (cache cleared)" % c.num)
        elif cmd in ("deny-add", "deny-remove"):
            try:
                who = rest[0]
                gh = self.known.get(who, who) if len(who) != 64 else who
                if len(gh) != 64:
                    raise ValueError("unknown slot %s" % who)
                if cmd == "deny-remove":
                    c.send("deny_sync", [("mode", "delta"), ("remove", gh)])
                    self.say("#%d deny_sync delta: remove %s..." % (c.num, gh[:16]))
                    return True
                tier = rest[1]
                ban = rest[2] if len(rest) > 2 else "-"
                until = parse_until(rest[3]) if len(rest) > 3 else (
                    parse_until("+24h") if tier == "TEMP_BAN" else "0")
                reason = " ".join(rest[4:]) or "admin decision"
            except (IndexError, ValueError) as e:
                self.say("usage: deny-add <slot|guid_sha256> <TEMP_BAN|GLOBAL_BAN> [ban_id|-] "
                         "[until] [reason...] / deny-remove <slot|guid_sha256> (%s)" % e)
                return True
            c.send("deny_sync", [("mode", "delta"),
                                 ("entry", "%s,%s,%s,%s,%s" % (gh, ban, tier, until or "0", reason))])
            self.say("#%d deny_sync delta: add %s... %s %s" % (c.num, gh[:16], tier, ban))
        elif cmd == "status":
            fields = [("agent", rest[0] if rest else "ok")]
            if len(rest) > 1:
                fields.append(("proof", rest[1]))
            c.send("status", fields)
        elif cmd == "log":
            c.send("log", [("level", rest[0] if rest else "info"), ("text", " ".join(rest[1:]))])
        elif cmd == "reply":
            c.send("console_reply", [("text", " ".join(rest))])
        elif cmd == "players":
            for slot, p in sorted(c.players.items(), key=lambda kv: int(kv[0])):
                self.say("#%d slot %s sid=%s bot=%s team=%s guid_sha256=%s" % (
                    c.num, slot, p.get("sid"), p.get("bot"), p.get("team"),
                    (p.get("guid_sha256") or "-")[:16]))
        elif cmd == "counts":
            self.say("#%d events: %s" % (c.num, self.fmt_counts(c)))
        elif cmd == "stall":
            c.stall(float(rest[0]) if rest else 20.0)
        elif cmd == "close":
            self.drop(c, "closed by command")
        else:
            self.say("unknown command %r (try help)" % cmd)
        return True

    # -- main loop -----------------------------------------------------

    def run(self):
        self.setup()
        threading.Thread(target=self.stdin_reader, daemon=True).start()
        deadline = time.time() + self.args.exit_after if self.args.exit_after else None
        try:
            while deadline is None or time.time() < deadline:
                for key, _ in self.sel.select(timeout=0.2):
                    if key.data is None:
                        self.accept()
                        continue
                    c = key.data
                    if c.stalled_until and (c.stalled_until < 0 or time.time() < c.stalled_until):
                        continue   # stalled (or armed): leave the data in the socket
                    try:
                        data = c.sock.recv(65536)
                    except OSError as e:
                        self.drop(c, "recv error %s" % e)
                        continue
                    if not data:
                        self.drop(c, "mod closed")
                    elif not c.feed(data):
                        self.drop(c, "protocol")
                for c in self.conns:
                    if c.stalled_until > 0 and time.time() >= c.stalled_until:
                        c.stalled_until = 0.0
                        self.say("#%d reading again" % c.num)
                while not self.cmds.empty():
                    line = self.cmds.get()
                    if line is None:
                        if not self.args.keep_running:
                            return
                        continue
                    if not self.command(line):
                        return
                if self.args.quiet_hot and time.time() - self.last_summary >= 10:
                    self.last_summary = time.time()
                    for c in self.conns:
                        self.say("#%d counts: %s" % (c.num, self.fmt_counts(c)))
                # A stalled connection is not selected (its data stays in
                # the socket), so avoid a busy loop.
                if any(c.stalled_until for c in self.conns):
                    time.sleep(0.05)
        finally:
            for c in list(self.conns):
                self.drop(c, "agent exit")
            try:
                os.unlink(self.args.socket)
            except OSError:
                pass


# ---------------------------------------------------------------------
# Self-test (also run in CI)
# ---------------------------------------------------------------------

def selftest():
    """Checks this script's crypto use against RFC 4231 and its codec
    against the documented layout. The C side has its own vector test
    (tests/wolfguard/test_wg_crypto.c); both must agree with the RFC."""
    vectors = [
        (b"\x0b" * 20, b"Hi There",
         "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
        (b"Jefe", b"what do ya want for nothing?",
         "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
        (b"\xaa" * 131, b"Test Using Larger Than Block-Size Key - Hash Key First",
         "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"),
    ]
    for key, msg, want in vectors:
        assert hmac.new(key, msg, hashlib.sha256).hexdigest() == want, want
    frame = encode("act", [("slot", 3), ("reason", "a\nb")])
    plen, ftype = HDR.unpack_from(frame)
    assert ftype == 0x41 and plen == len(frame) - 6
    assert decode_payload(frame[6:]) == [("slot", "3"), ("reason", "a?b")]
    now = int(time.time())
    assert abs(int(parse_until("+1h")) - (now + 3600)) <= 2
    assert parse_until("none") == "" and parse_until("1700000000") == "1700000000"
    print("selftest ok")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--socket", help="socket path to listen on (the mod's wg_bridge value)")
    ap.add_argument("--secret", help="secret file to write (default: bridge.secret next to the socket)")
    ap.add_argument("--allow-uid", type=int, action="append",
                    help="accept only these peer uids (repeatable; default: any)")
    ap.add_argument("--subscribe", help="classes to subscribe after auth, e.g. check,aim,fire,damage,cmd")
    ap.add_argument("--cmd-every", type=int, default=8, help="raw usercmd sampling (every Nth)")
    ap.add_argument("--cmd-slot", action="append", help="slot for raw usercmds, or 'all' (repeatable)")
    ap.add_argument("--quiet-hot", action="store_true",
                    help="do not print aim/fire/damage/cmd lines, print counts every 10 s")
    ap.add_argument("--wrong-secret", action="store_true", help="use a key that differs from the file")
    ap.add_argument("--skip-verify", action="store_true",
                    help="accept the mod even if its MAC is wrong (to test the mod's own check)")
    ap.add_argument("--no-hello", action="store_true", help="never send hello (handshake timeout test)")
    ap.add_argument("--stall-after", type=float, help="stop reading N seconds after auth (overflow test)")
    ap.add_argument("--stall-for", type=float, default=20.0, help="how long to stall (default 20 s)")
    ap.add_argument("--exit-after", type=float, help="exit after N seconds")
    ap.add_argument("--keep-running", action="store_true", help="keep running when stdin ends")
    ap.add_argument("--selftest", action="store_true", help="run the built-in checks and exit")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.socket:
        ap.error("--socket is required")
    if not hasattr(socket, "AF_UNIX"):
        ap.error("this test agent needs Unix domain sockets (Linux/macOS)")
    Agent(args).run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
