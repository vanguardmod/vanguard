#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# rcon.py <command...> — send one rcon command to the local test server
# and print the reply (the "print\n" prefix of each packet stripped).
#
# Settings come from the environment (defaults = scripts/testserver/
# rig-env.sh): VG_HOST, VG_PORT, VG_RCON_PASSWORD. Pure stdlib, so it
# runs anywhere python3 does.
#
# ET answers with one or more UDP packets and no end marker, so we read
# until 2 s of silence. An empty output means "no answer" (server down,
# wrong port or wrong password: ET then answers "Bad rconpassword.").
import os
import socket
import sys

host = os.environ.get("VG_HOST", "127.0.0.1")
port = int(os.environ.get("VG_PORT", "27960"))
password = os.environ.get("VG_RCON_PASSWORD", "vgtest")

if len(sys.argv) < 2:
    sys.exit("usage: rcon.py <command...>")

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(2)
# Out-of-band packet: four 0xff bytes, then "rcon <password> <command>".
s.sendto(b"\xff\xff\xff\xffrcon " + password.encode() + b" "
         + " ".join(sys.argv[1:]).encode(), (host, port))
try:
    while True:
        data, _ = s.recvfrom(65535)
        text = data[4:].decode("latin1")
        if text.startswith("print\n"):
            text = text[len("print\n"):]
        sys.stdout.write(text)
except socket.timeout:
    pass
