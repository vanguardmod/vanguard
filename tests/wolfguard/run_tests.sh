#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — WolfGuard bridge tests that need no game build:
#
#   1. test_wg_crypto: SHA-256 (NIST vectors), HMAC-SHA-256 (RFC 4231),
#      constant-time compare, hex, and the wire codec.
#   1b. test_wg_enforce (v0.9.0): the player messages (exact texts,
#      length), reason/ban-id/URL checks, UTC formatting, deny cache
#      table, entry syntax and file (round trip, corrupt file refused).
#   2. wg_test_agent.py --selftest: the Python side of the same crypto.
#   3. End-to-end: the real bridge provider (bridge_harness.c + the
#      unchanged src/game/wolfguard/wg_bridge*.c) against the open test
#      agent over a Unix socket, scenario by scenario:
#        off, agent absent, happy path (every event class, verdicts,
#        privacy), agent refuses a wrong secret, mod refuses a wrong
#        secret, handshake timeout, agent restart (reconnect), queue
#        overflow (only hot events dropped), wrong peer uid (needs
#        passwordless sudo; skipped otherwise);
#      v0.9.0 enforcement: every tier carried out with end time /
#        announce / source, serverinfo keys follow the agent, deny cache
#        filled by a ban and by deny_sync (multi-frame full + delta),
#        persisted, enforced at connect without the agent, expired entry
#        allowed again.
#
# Run from anywhere: tests/wolfguard/run_tests.sh. Needs cc and python3.
# CI runs it in the build-linux job. Exit code 0 = everything passed.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WG="${ROOT}/src/game/wolfguard"
AGENT="${ROOT}/tools/wg_test_agent.py"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'kill $(jobs -p) 2>/dev/null || true; [ -n "${KEEP_WORK:-}" ] || rm -rf "${WORK}"' EXIT

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }
# expect <file> <regex> <description>
expect() { if grep -Eq -- "$2" "$1"; then pass "$3"; else fail "$3"; echo "---- $1"; tail -n 40 "$1"; fi; }
# expect_not <file> <regex> <description>
expect_not() { if grep -Eq -- "$2" "$1"; then fail "$3"; grep -E -- "$2" "$1" | head -5; else pass "$3"; fi; }
# expect_count <file> <regex> <n> <description> — patterns for log
# lines are anchored on ^LOG: so the wg_status "Last problem" line,
# which repeats the text, is not counted.
expect_count() {
	local n
	n=$(grep -Ec -- "$2" "$1" || true)
	if [ "${n}" -eq "$3" ]; then pass "$4"; else fail "$4 (got ${n}, want $3)"; fi
}

echo "== unit: crypto + codec"
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${WG}" \
	"${ROOT}/tests/wolfguard/test_wg_crypto.c" "${WG}/wg_sha256.c" "${WG}/wg_bridge_proto.c" \
	-o "${WORK}/test_wg_crypto"
if "${WORK}/test_wg_crypto"; then pass "test_wg_crypto"; else fail "test_wg_crypto"; fi

echo "== unit: enforcement messages + deny cache"
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${WG}" \
	"${ROOT}/tests/wolfguard/test_wg_enforce.c" "${WG}/wg_messages.c" "${WG}/wg_denycache.c" \
	"${WG}/wg_sha256.c" "${WG}/wg_bridge_io.c" -o "${WORK}/test_wg_enforce"
mkdir -p "${WORK}/unit"
if "${WORK}/test_wg_enforce" "${WORK}/unit" > "${WORK}/enforce.log"; then pass "test_wg_enforce"; else fail "test_wg_enforce"; grep -v '^ok' "${WORK}/enforce.log"; fi

echo "== unit: test agent selftest"
if python3 "${AGENT}" --selftest; then pass "agent selftest"; else fail "agent selftest"; fi

echo "== build: bridge harness"
# gnu90, as qagame is built (cmake C_STANDARD 90 with extensions).
"${CC}" -std=gnu90 -Wall -Wextra -Werror -I"${WG}" \
	"${ROOT}/tests/wolfguard/bridge_harness.c" "${WG}/wg_bridge.c" "${WG}/wg_bridge_io.c" \
	"${WG}/wg_bridge_proto.c" "${WG}/wg_sha256.c" "${WG}/wg_messages.c" "${WG}/wg_denycache.c" \
	-o "${WORK}/harness"
# fs_homepath of the fake host: the deny cache file lands in
# ${WG_HOME}/vanguard/wolfguard/denycache.
export WG_HOME="${WORK}/home"
mkdir -p "${WG_HOME}/vanguard"
H="${WORK}/harness"

# Socket in its own directory, owned by us (the peer check compares the
# agent's uid with the directory owner).
SOCKDIR="${WORK}/run"
SOCK="${SOCKDIR}/wg.sock"
mkdir -p "${SOCKDIR}"

# start_agent <log> [agent args...] — commands come from a FIFO so the
# script can issue verdicts while it runs.
start_agent() {
	local log="$1"; shift
	rm -f "${WORK}/cmd.fifo"; mkfifo "${WORK}/cmd.fifo"
	python3 -u "${AGENT}" --socket "${SOCK}" "$@" < "${WORK}/cmd.fifo" > "${log}" 2>&1 &
	AGENT_PID=$!
	exec 9> "${WORK}/cmd.fifo"          # keep the FIFO open for writing
	for _ in $(seq 50); do [ -S "${SOCK}" ] && break; sleep 0.1; done
}
stop_agent() {
	echo quit >&9 2>/dev/null || true
	exec 9>&- || true
	wait "${AGENT_PID}" 2>/dev/null || true
}

echo "== e2e: bridge off (wg_bridge \"\")"
"${H}" "" 1 > "${WORK}/off.log"
expect "${WORK}/off.log" '^STATE:bridge off' "off: state text"
expect_not "${WORK}/off.log" '^LOG:' "off: not a single log line"
expect_not "${WORK}/off.log" '^INFO:' "off: serverinfo keys never touched"
expect "${WORK}/off.log" 'Bridge: .*off' "off: wg_status says bridge off"

echo "== e2e: agent absent"
"${H}" "${SOCKDIR}/absent.sock" 4 > "${WORK}/absent.log"
expect_count "${WORK}/absent.log" '^LOG:.*agent not connected \(agent not running\)' 1 \
	"absent: logged exactly once despite retries"
expect "${WORK}/absent.log" '^STATE:agent not connected' "absent: state text"

echo "== e2e: happy path"
start_agent "${WORK}/agent.log" --subscribe check,aim,fire,damage,cmd --cmd-slot all --cmd-every 4
( sleep 2
  echo "act 0 OBSERVED - cheat detection"
  echo "act 0 KICK - admin decision"
  echo "act 1 OBSERVED"
  echo "act-sid 0 deadbeef OBSERVED"
  echo "act 0 TEMP_BAN WG-BAD-ID x"
  echo "act 0 TEMP_BAN WG-7K2M-Q9XD until=none x"
  echo "deny 3"
  sleep 0.3
  echo "act 0 TEMP_BAN WG-7K2M-Q9XD until=+25 announce=0 source=local cheat ^1detection"
  echo "act 0 GLOBAL_BAN WG-7K2M-Q9XE"
  echo "status ok proven"
  echo "log warn hello from the agent"
  echo "reply first line"
  sleep 20 ) >&9 &
"${H}" "${SOCK}" 12 > "${WORK}/happy.log"
sleep 0.5
stop_agent
expect "${WORK}/happy.log" 'LOG:1:bridge: agent connected \(wg-test-agent/1.0, protocol 1\)' "happy: connected"
for ev in server client_connect client_begin client_userinfo check aim fire damage cmd console act_result stats client_disconnect map_end; do
	expect "${WORK}/agent.log" "#1 ${ev} " "happy: agent saw ${ev}"
done
expect "${WORK}/happy.log" '^ACT:client=0 tier=0 ban=- reason=cheat detection' "happy: OBSERVED reached host->act"
expect "${WORK}/agent.log" 'act_result .*tier=0 result=done' "happy: act_result done"
expect "${WORK}/happy.log" '^ACT:client=0 tier=2 ban=- reason=admin decision until=0 flags=0 src=agent$' "happy: KICK reached host->act_ex"
expect "${WORK}/agent.log" 'act_result .*tier=2 result=done' "happy: KICK carried out"
expect "${WORK}/agent.log" 'act_result .*tier=3 result=invalid detail=TEMP_BAN needs until' "happy: TEMP_BAN without end refused"
expect "${WORK}/happy.log" '^ACT:client=0 tier=3 ban=WG-7K2M-Q9XD reason=cheat detection until=[0-9]+ flags=2 src=agent:local' "happy: TEMP_BAN with end, announce=0, source, reason cleaned"
expect "${WORK}/agent.log" 'act_result .*tier=3 result=done detail=deny cache entry added' "happy: TEMP_BAN cached"
expect "${WORK}/agent.log" 'act_result .*tier=4 result=done detail=deny cache entry added' "happy: GLOBAL_BAN cached (replaces the temp ban of the same GUID)"
expect "${WORK}/agent.log" 'deny_ack mode=full last=1 added=3 removed=0 invalid=0 entries=3' "happy: deny_sync full acknowledged"
expect "${WORK}/happy.log" 'INFO:wg_agent=down' "happy: wg_agent down before the agent"
expect "${WORK}/happy.log" 'INFO:wg_agent=up' "happy: wg_agent up after the handshake"
expect "${WORK}/happy.log" 'INFO:wg_agent=ok' "happy: wg_agent = agent status"
expect "${WORK}/happy.log" 'INFO:wg_proof=proven' "happy: wg_proof published"
expect "${WORK}/happy.log" 'Deny cache:   4 entries' "happy: wg_status shows the deny cache"
expect "${WORK}/agent.log" 'act_result .*result=refused detail=bots are never acted on' "happy: bot refused"
expect "${WORK}/agent.log" 'act_result .*result=stale' "happy: stale session id refused"
expect "${WORK}/agent.log" 'act_result .*result=invalid detail=ban_id' "happy: malformed ban id refused"
expect "${WORK}/happy.log" 'deny_sync full: \+3 -0 invalid=0, cache now 3 entries' "happy: deny_sync logged"
expect "${WORK}/happy.log" 'LOG:2:bridge: agent: hello from the agent' "happy: agent log relayed"
expect "${WORK}/happy.log" '^CON:first line' "happy: console reply printed"
expect "${WORK}/agent.log" 'console line=wg_test_cmd hello agent' "happy: console command forwarded"
expect "${WORK}/agent.log" 'client_userinfo slot=0 sid=5e550000 rate=5000 snaps=20' "happy: userinfo rate/snaps"
expect "${WORK}/agent.log" 'guid_sha256=[0-9a-f]{64}' "happy: GUID only as SHA-256"
expect_not "${WORK}/agent.log" 'SecretName|10\.1\.2\.3|00000000000000000000000000ABCDEF' "happy: no name, IP or raw GUID reaches the agent"
expect "${WORK}/happy.log" 'Agent: .*status ok, proof proven' "happy: status values in wg_status"
expect "${WORK}/happy.log" 'Drops \(hot\):  cmd=0 aim=0 fire=0 damage=0' "happy: no drops"

echo "== e2e: deny cache persisted, enforced without the agent"
"${H}" "${SOCKDIR}/absent.sock" 2 > "${WORK}/dc1.log"
expect "${WORK}/dc1.log" 'deny cache: 4 active entries loaded' "denycache: loaded after restart"
expect "${WORK}/dc1.log" '^REJECT:slot=0' "denycache: banned GUID refused at connect without agent"
expect "${WORK}/dc1.log" '^ACT:client=0 tier=4 ban=WG-7K2M-Q9XE reason=admin decision until=0 flags=2 src=denycache' "denycache: host gets the ban for the reject text"
expect_not "${WORK}/dc1.log" '^REJECT:slot=1' "denycache: bot never checked"
expect "${WORK}/dc1.log" 'INFO:wg_agent=down' "denycache: wg_agent down without agent"
# Corrupt the file: ignored with one warning, nobody refused.
cp "${WG_HOME}/vanguard/wolfguard/denycache" "${WORK}/denycache.good"
sed -i '2s/^./0/' "${WG_HOME}/vanguard/wolfguard/denycache"
"${H}" "${SOCKDIR}/absent.sock" 1 > "${WORK}/dc2.log"
expect_count "${WORK}/dc2.log" '^LOG:2:bridge: deny cache .* ignored: file is corrupt' 1 "denycache: corrupt file ignored, warned once"
expect_not "${WORK}/dc2.log" '^REJECT:' "denycache: corrupt file refuses nobody"
cp "${WORK}/denycache.good" "${WG_HOME}/vanguard/wolfguard/denycache"

echo "== e2e: deny_sync multi-frame full + delta, expiry"
start_agent "${WORK}/agent_dc.log"
( sleep 1.5
  echo "deny 1000 300"
  sleep 0.5
  echo "deny-add 0 TEMP_BAN WG-AAAA-BBBB +3 admin decision"
  sleep 0.5
  echo "deny-remove 0"
  sleep 0.5
  echo "deny-add 0 TEMP_BAN WG-AAAA-BBBB +3 admin decision"
  sleep 10 ) >&9 &
"${H}" "${SOCK}" 5 > "${WORK}/dc3.log"
stop_agent
expect_count "${WORK}/dc3.log" '^LOG:1:bridge: deny_sync full \(part\)' 3 "denycache: 4-frame full sync staged (3 parts)"
expect "${WORK}/dc3.log" 'deny_sync full: \+100 -0 invalid=0, cache now 1000 entries' "denycache: swapped in complete (1000)"
expect "${WORK}/dc3.log" 'deny_sync delta: \+1 -0 invalid=0, cache now 1001 entries' "denycache: delta add"
expect "${WORK}/dc3.log" 'deny_sync delta: \+0 -1 invalid=0, cache now 1000 entries' "denycache: delta remove (unban)"
sleep 3.5
"${H}" "${SOCKDIR}/absent.sock" 1 > "${WORK}/dc4.log"
expect "${WORK}/dc4.log" 'deny cache: 1000 active entries loaded' "denycache: expired temp ban pruned on load"
expect_not "${WORK}/dc4.log" '^REJECT:' "denycache: expired ban lets the player in again"

echo "== e2e: agent refuses a mod with a different secret"
start_agent "${WORK}/agent_ws.log" --wrong-secret
"${H}" "${SOCK}" 4 > "${WORK}/ws.log"
stop_agent
expect "${WORK}/agent_ws.log" 'REFUSED: mod MAC wrong' "wrong secret: agent refuses"
expect_count "${WORK}/ws.log" '^LOG:.*agent refused the connection: bad mac' 1 "wrong secret: mod logs it once"
expect_not "${WORK}/ws.log" 'agent connected' "wrong secret: never connected"

echo "== e2e: mod refuses an agent with a different secret"
start_agent "${WORK}/agent_sv.log" --wrong-secret --skip-verify
"${H}" "${SOCK}" 4 > "${WORK}/sv.log"
stop_agent
expect_count "${WORK}/sv.log" '^LOG:.*agent failed authentication' 1 "wrong secret: mod refuses agent, logged once"
expect_not "${WORK}/sv.log" 'agent connected' "wrong secret: mod never connected"
expect_not "${WORK}/sv.log" "$(tr -d '\n' < "${SOCKDIR}/bridge.secret")" "wrong secret: secret never logged"

echo "== e2e: handshake timeout (peer never says hello)"
start_agent "${WORK}/agent_nh.log" --no-hello
"${H}" "${SOCK}" 7 > "${WORK}/nh.log"
stop_agent
expect "${WORK}/nh.log" 'handshake timed out' "no hello: timeout"

echo "== e2e: agent restart mid-map"
start_agent "${WORK}/agent_r1.log"
"${H}" "${SOCK}" 9 > "${WORK}/restart.log" &
HPID=$!
sleep 3
kill "${AGENT_PID}"; wait "${AGENT_PID}" 2>/dev/null || true; exec 9>&- || true
sleep 1
start_agent "${WORK}/agent_r2.log"
wait "${HPID}"
stop_agent
expect_count "${WORK}/restart.log" '^LOG:.*bridge: agent connected' 2 "restart: connected twice (secret re-read)"
expect "${WORK}/restart.log" 'bridge: agent disconnected' "restart: disconnect logged"
MAXF=$(sed -n 's/^MAXFRAME_MS://p' "${WORK}/restart.log")
if [ "${MAXF:-99}" -le 5 ]; then pass "restart: no hitch (max frame ${MAXF} ms)"; else fail "restart: frame took ${MAXF} ms"; fi

echo "== e2e: overflow while the agent stalls"
start_agent "${WORK}/agent_of.log" --subscribe check,aim,fire,damage,cmd --cmd-slot all --cmd-every 1 \
	--quiet-hot --stall-after 1 --stall-for 5
"${H}" "${SOCK}" 9 flood > "${WORK}/of.log"
stop_agent
if grep -Eq 'Drops \(hot\):  cmd=[1-9]' "${WORK}/of.log"; then pass "overflow: raw usercmds dropped and counted"; else fail "overflow: no cmd drops counted"; grep Drops "${WORK}/of.log" || true; fi
expect "${WORK}/of.log" 'overflow_closes=0' "overflow: lifecycle never dropped (no forced close)"
expect "${WORK}/agent_of.log" '#1 map_end' "overflow: connection survived, map_end delivered"
MAXF=$(sed -n 's/^MAXFRAME_MS://p' "${WORK}/of.log")
if [ "${MAXF:-99}" -le 8 ]; then pass "overflow: no hitch (max frame ${MAXF} ms)"; else fail "overflow: frame took ${MAXF} ms"; fi

echo "== e2e: wrong peer uid"
if command -v sudo >/dev/null && sudo -n true 2>/dev/null; then
	# Directory owned by root but writable for us: our agent (not root)
	# can create the socket, and the mod must refuse it because the
	# peer uid is not the directory owner.
	ODIR="${WORK}/rootdir"
	sudo -n mkdir -m 1777 "${ODIR}"
	SOCK_SAVE="${SOCK}"; SOCK="${ODIR}/wg.sock"
	start_agent "${WORK}/agent_uid.log"
	"${H}" "${SOCK}" 3 > "${WORK}/uid.log"
	stop_agent
	SOCK="${SOCK_SAVE}"
	expect_count "${WORK}/uid.log" '^LOG:.*refused peer: peer uid [0-9]+ is not the bridge directory owner uid 0' 1 "uid: refused and logged once"
	sudo -n rm -rf "${ODIR}"
else
	echo "SKIP: wrong peer uid (needs passwordless sudo)"
fi

echo
if [ "${FAILS}" -eq 0 ]; then echo "== all bridge tests passed"; else echo "== ${FAILS} bridge test(s) FAILED"; fi
exit $(( FAILS > 0 ))
