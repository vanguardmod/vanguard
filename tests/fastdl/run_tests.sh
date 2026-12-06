#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# tests/fastdl/run_tests.sh — scripts/ci/fastdl.sh against real SSH servers.
#
# WHY a real sshd: the script's correctness is mostly about what OpenSSH
# really does (sftp batch error handling, "ls -ln" output, posix-rename
# onto existing files, host key pinning, remote command quoting). A mock
# would only test our assumptions about it. OpenSSH's sshd runs fine as an
# unprivileged user on a high port with its own host key, so the test
# needs no root and no network, only openssh-server + openssh-client.
#
# Two servers:
#   good    Subsystem sftp internal-sftp — a normal server
#   broken  Subsystem sftp /bin/false    — login and shell commands work,
#           the SFTP subsystem dies at once. That is what a Plesk chrooted
#           shell with a stale sftp-server looks like from the client
#           ("OpenSSL version mismatch", subsystem exit 255).
#
# Every web space is a temp directory; FASTDL_PATH points at it with an
# absolute path, FASTDL_USER is the current user.
#
# Cases run once:
#   1. secrets missing          -> notice, exit 0, nothing touched
#   2. invalid FASTDL_PATH      -> error before connecting
#   2b. invalid FASTDL_TRANSPORT -> error before connecting
#   2c. auto on the good server -> picks sftp, no fallback notice
#   2d. sftp forced on broken   -> fails, names the broken subsystem case
# Suite, run three times — sftp on good, shell on good, auto on broken
# (must fall back to shell with a notice) — so every check below holds for
# both transports:
#   3. wrong host key           -> refused (pinning works), nothing touched
#   4. mod dry run              -> prints the plan, changes nothing
#   5. mod upload + prune       -> new pk3 uploaded, old versions outside the
#                                  keep list deleted, kept ones and foreign
#                                  files untouched, temp leftovers removed,
#                                  a leftover with shell metacharacters in
#                                  its name left alone and never executed
#   6. mod re-run               -> "already on the web space", no change
#   7. mod upload, broken copy  -> a remote pk3 with the wrong size is replaced
#   8. maps first run           -> maps.txt = sha256sum of the valid maps,
#                                  bad names / stock paks left out, a map
#                                  name with metacharacters never executed
#   9. maps re-run              -> unchanged, nothing downloaded again (cache)
#  10. maps changed + removed   -> new checksum, removed map dropped
#  11. maps output accepted by sha256sum -c on the web space
# Cases run once after the suites:
#  12. relative and "~/" FASTDL_PATH land in the login folder, the same
#      folder for both transports
#  13. a maps cache written by one transport is valid for the other

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="${HERE}/../../scripts/ci/fastdl.sh"
SSHD="${SSHD:-$(command -v sshd || echo /usr/sbin/sshd)}"
[ -x "${SSHD}" ] || { echo "SKIP: sshd not found (install openssh-server)"; exit 0; }

T="$(mktemp -d)"
# Case 12 needs a web space inside the login folder ($HOME), because that
# is what a relative FASTDL_PATH (the owner's real setup:
# "dl.vanguardmod.com") resolves against. A unique hidden name, removed
# again on exit.
HOMEWEB="$(mktemp -d "${HOME}/.fastdl-test.XXXXXX")"
SSHD_PIDS=()
cleanup() {
	local p
	for p in "${SSHD_PIDS[@]}"; do kill "${p}" 2>/dev/null || true; done
	rm -rf -- "${T:?}" "${HOMEWEB:?}"
}
trap cleanup EXIT

PASS=0; FAIL=0
ok()  { echo "  [ok]   $*"; PASS=$((PASS + 1)); }
bad() { echo "  [FAIL] $*"; FAIL=$((FAIL + 1)); }
check() { local w="$1"; shift; if "$@"; then ok "$w"; else bad "$w"; fi; }
has()   { grep -qF -- "$1" "${T}/out.txt"; }
hasnt() { ! grep -qF -- "$1" "${T}/out.txt"; }

# --- local sshds -------------------------------------------------------------
mkdir -p "${T}/ssh"
ssh-keygen -q -t ed25519 -N '' -f "${T}/ssh/host" -C fastdl-test-host
ssh-keygen -q -t ed25519 -N '' -f "${T}/ssh/user" -C fastdl-test-user
ssh-keygen -q -t ed25519 -N '' -f "${T}/ssh/other" -C fastdl-test-other
cp "${T}/ssh/user.pub" "${T}/ssh/authorized_keys"
chmod 600 "${T}/ssh/authorized_keys"

# start_sshd NAME SUBSYSTEM: start an sshd with the given sftp subsystem;
# its port ends up in PORT_<NAME>. Both servers share the host key, so one
# FASTDL_KNOWN_HOSTS entry per port pins them.
start_sshd() {
	local name="$1" subsys="$2" port cfg="${T}/ssh/sshd_$1.conf"
	port="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')"
	cat > "${cfg}" <<EOF
Port ${port}
ListenAddress 127.0.0.1
HostKey ${T}/ssh/host
PidFile ${T}/ssh/sshd_${name}.pid
AuthorizedKeysFile ${T}/ssh/authorized_keys
PasswordAuthentication no
KbdInteractiveAuthentication no
PubkeyAuthentication yes
UsePAM no
StrictModes no
Subsystem sftp ${subsys}
EOF
	# OpenSSH 9.8+ penalises a source address after a connection that
	# closes before authentication (PerSourcePenalties). Case 3 does exactly
	# that on purpose, which would block every later case from 127.0.0.1.
	# Older sshd versions do not know the option, so add it only where it
	# is accepted.
	if "${SSHD}" -t -f "${cfg}" -o PerSourcePenalties=no 2>/dev/null; then
		echo "PerSourcePenalties no" >> "${cfg}"
	fi
	"${SSHD}" -D -e -f "${cfg}" 2> "${T}/sshd_${name}.log" &
	SSHD_PIDS+=("$!")
	for _ in $(seq 1 50); do
		(exec 3<>"/dev/tcp/127.0.0.1/${port}") 2>/dev/null && break
		sleep 0.1
	done
	printf -v "PORT_${name}" '%s' "${port}"
}
start_sshd good internal-sftp
# /bin/false: sshd authenticates, starts the subsystem, it exits non-zero
# at once; sftp reports "Connection closed". Shell commands still work.
start_sshd broken /bin/false

HOSTKEY="$(cut -d' ' -f1-2 "${T}/ssh/host.pub")"
OTHERKEY="$(cut -d' ' -f1-2 "${T}/ssh/other.pub")"
FASTDL_USER="$(id -un)"
FASTDL_SSH_KEY="$(cat "${T}/ssh/user")"
export FASTDL_HOST=127.0.0.1 FASTDL_USER FASTDL_SSH_KEY
export RUNNER_TEMP="${T}"

# use_server NAME: point FASTDL_PORT / FASTDL_KNOWN_HOSTS at that sshd.
use_server() {
	local v="PORT_$1"
	export FASTDL_PORT="${!v}"
	export FASTDL_KNOWN_HOSTS="[127.0.0.1]:${FASTDL_PORT} ${HOSTKEY}"
}

# run ARGS...: the script with output in out.txt, exit code in RC.
run() {
	set +e
	"$@" > "${T}/out.txt" 2>&1
	RC=$?
	set -e
}

# A fake release: pk3 contents do not matter, only names and sizes.
REL="${T}/rel"
mkdir -p "${REL}"
head -c 5000 /dev/urandom > "${REL}/vanguard_v0.3.0.pk3"
head -c 3000 /dev/urandom > "${REL}/zzz_vanguard_modules_v0.3.0.pk3"
# A release with the zero-padded names of v0.15.1 and later
# (scripts/ci/pk3-name.sh): tag v0.4.0 -> vanguard_v000.004.000.pk3.
REL2="${T}/rel2"
mkdir -p "${REL2}"
head -c 6000 /dev/urandom > "${REL2}/vanguard_v000.004.000.pk3"

use_server good
mkdir -p "${T}/web0"
export FASTDL_PATH="${T}/web0"

echo "== 1. secrets missing"
run env -u FASTDL_SSH_KEY bash "${SCRIPT}" mod "${REL}" v0.3.0
check "exit 0" test "${RC}" -eq 0
check "notice names the missing secret" has "::notice::fastdl: skipped, secrets not set: FASTDL_SSH_KEY"
check "nothing uploaded" test ! -e "${T}/web0/vanguard"

echo "== 2. invalid FASTDL_PATH"
run env FASTDL_PATH='/tmp/x"; rm -rf /' bash "${SCRIPT}" maps
check "refused" test "${RC}" -ne 0
check "error message" has "FASTDL_PATH may only contain"

echo "== 2b. invalid FASTDL_TRANSPORT"
run env FASTDL_TRANSPORT=rsync bash "${SCRIPT}" maps
check "refused" test "${RC}" -ne 0
check "error message" has "FASTDL_TRANSPORT must be auto, sftp or shell"
check "no connection made (no transport chosen)" hasnt "transport:"

echo "== 2c. auto on a normal server picks sftp"
run env FASTDL_TRANSPORT=auto bash "${SCRIPT}" maps
check "exit 0" test "${RC}" -eq 0
check "sftp chosen" has "fastdl: transport: sftp"
check "no fallback notice" hasnt "SFTP subsystem not usable"

echo "== 2d. sftp forced on a server with a broken SFTP subsystem"
use_server broken
run env FASTDL_TRANSPORT=sftp bash "${SCRIPT}" maps
check "refused" test "${RC}" -ne 0
check "error points at the transport" has "try auto or shell"

# suite LABEL SERVER TRANSPORT EXPECTED: cases 3-11 on a fresh web space.
suite() {
	local label="$1" server="$2" transport="$3" expect="$4"
	local W="${T}/web-${label}" E
	use_server "${server}"
	export FASTDL_TRANSPORT="${transport}" FASTDL_PATH="${W}"
	echo
	echo "######## suite ${label}: FASTDL_TRANSPORT=${transport} on the ${server} server"

	echo "== 3. wrong host key"
	run env FASTDL_KNOWN_HOSTS="[127.0.0.1]:${FASTDL_PORT} ${OTHERKEY}" \
		bash "${SCRIPT}" mod "${REL}" v0.3.0
	check "refused" test "${RC}" -ne 0
	check "because of the host key" has "Host key verification failed"
	check "no transport chosen with a wrong key" hasnt "transport: shell"
	check "nothing uploaded" test ! -e "${W}/vanguard"

	# Web space state before the first real run: older versions, foreign
	# files, a temp leftover of an interrupted earlier upload, and a
	# leftover-looking name with shell metacharacters (must neither be
	# deleted nor ever reach a remote command line).
	mkdir -p "${W}/vanguard" "${W}/etmain"
	for v in v0.1.0 v0.2.0 v0.2.1; do echo "$v" > "${W}/vanguard/vanguard_${v}.pk3"; done
	echo old > "${W}/vanguard/zzz_vanguard_modules_v0.1.0.pk3"
	echo foreign > "${W}/vanguard/readme.txt"
	echo foreign > "${W}/vanguard/other_mod.pk3"
	echo partial > "${W}/vanguard/.vanguard_v0.2.1.pk3.tmp"
	# shellcheck disable=SC2016  # literal $( ) on purpose: it must stay text
	echo evil > "${W}/vanguard/"'.vanguard_$(touch pwned)'"'"'x.pk3.tmp'

	echo "== 4. mod dry run"
	run env DRY_RUN=1 bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
	check "exit 0" test "${RC}" -eq 0
	check "transport ${expect} chosen" has "fastdl: transport: ${expect}"
	check "plan shows the upload" has "upload ${REL}/vanguard_v0.3.0.pk3 -> ${W}/vanguard/.vanguard_v0.3.0.pk3.tmp"
	check "plan shows the rename" has "rename ${W}/vanguard/.vanguard_v0.3.0.pk3.tmp -> ${W}/vanguard/vanguard_v0.3.0.pk3"
	check "plan shows the prune" has "delete ${W}/vanguard/vanguard_v0.1.0.pk3"
	check "nothing uploaded" test ! -e "${W}/vanguard/vanguard_v0.3.0.pk3"
	check "nothing deleted" test -e "${W}/vanguard/vanguard_v0.1.0.pk3"

	echo "== 5. mod upload + prune (keep v0.3.0 v0.2.1 v0.2.0)"
	run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
	check "exit 0" test "${RC}" -eq 0
	if [ "${transport}" = auto ] && [ "${expect}" = shell ]; then
		check "fallback notice" has "::notice::fastdl: SFTP subsystem not usable on the server"
	fi
	check "main pk3 uploaded" cmp -s "${REL}/vanguard_v0.3.0.pk3" "${W}/vanguard/vanguard_v0.3.0.pk3"
	check "modules pk3 uploaded" cmp -s "${REL}/zzz_vanguard_modules_v0.3.0.pk3" "${W}/vanguard/zzz_vanguard_modules_v0.3.0.pk3"
	check "uploaded pk3 world-readable" test "$(stat -c %a "${W}/vanguard/vanguard_v0.3.0.pk3" | cut -c3)" -ge 4
	check "v0.1.0 deleted" test ! -e "${W}/vanguard/vanguard_v0.1.0.pk3"
	check "v0.1.0 modules pk3 deleted" test ! -e "${W}/vanguard/zzz_vanguard_modules_v0.1.0.pk3"
	check "v0.2.0 kept" test -e "${W}/vanguard/vanguard_v0.2.0.pk3"
	check "v0.2.1 kept" test -e "${W}/vanguard/vanguard_v0.2.1.pk3"
	check "foreign readme.txt kept" test -e "${W}/vanguard/readme.txt"
	check "foreign other_mod.pk3 kept" test -e "${W}/vanguard/other_mod.pk3"
	check "temp leftover removed" test ! -e "${W}/vanguard/.vanguard_v0.2.1.pk3.tmp"
	check "metacharacter leftover left alone" test -e "${W}/vanguard/"'.vanguard_$(touch pwned)'"'"'x.pk3.tmp'
	check "no new temp files left" test -z "$(find "${W}" -name '.*.tmp' ! -name '*pwned*')"

	echo "== 6. mod re-run"
	run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
	check "exit 0" test "${RC}" -eq 0
	check "reported as already there" has "vanguard/vanguard_v0.3.0.pk3: already on the web space"
	check "nothing to change" has "mod pk3s: nothing to change"

	echo "== 7. broken remote copy is replaced"
	echo broken > "${W}/vanguard/vanguard_v0.3.0.pk3"
	run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
	check "exit 0" test "${RC}" -eq 0
	check "size mismatch warned" has "bytes on the web space"
	check "replaced with the release file" cmp -s "${REL}/vanguard_v0.3.0.pk3" "${W}/vanguard/vanguard_v0.3.0.pk3"

	# The keep list holds TAGS (v0.4.0), the file name the padded token
	# (v000.004.000). Without mapping the name back to its tag the new
	# pk3 was "not among the kept releases" and deleted right away.
	echo "== 7b. padded pk3 name (v0.15.1+ naming) next to old names"
	run bash "${SCRIPT}" mod "${REL2}" v0.4.0 v0.3.0 v0.2.1
	check "exit 0" test "${RC}" -eq 0
	check "padded pk3 uploaded" cmp -s "${REL2}/vanguard_v000.004.000.pk3" "${W}/vanguard/vanguard_v000.004.000.pk3"
	check "padded pk3 not pruned" hasnt "vanguard_v000.004.000.pk3: delete"
	check "old-name v0.3.0 kept" test -e "${W}/vanguard/vanguard_v0.3.0.pk3"
	check "old-name v0.2.1 kept" test -e "${W}/vanguard/vanguard_v0.2.1.pk3"
	check "old-name v0.2.0 deleted" test ! -e "${W}/vanguard/vanguard_v0.2.0.pk3"
	echo "== 7c. padded pk3 is kept by a later run that only lists its tag"
	run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.4.0
	check "exit 0" test "${RC}" -eq 0
	check "padded pk3 still there" test -e "${W}/vanguard/vanguard_v000.004.000.pk3"
	check "v0.2.1 now pruned" test ! -e "${W}/vanguard/vanguard_v0.2.1.pk3"

	# Maps on the web space: two good ones, names the game servers refuse.
	E="${W}/etmain"
	head -c 7000 /dev/urandom > "${E}/map_one.pk3"
	head -c 9000 /dev/urandom > "${E}/map-two.pk3"
	echo x > "${E}/Bad Name.pk3"
	echo x > "${E}/pak0.pk3"
	echo x > "${E}/notes.txt"
	echo x > "${E}/x;touch pwned2.pk3"

	echo "== 8. maps first run"
	run bash "${SCRIPT}" maps
	check "exit 0" test "${RC}" -eq 0
	check "maps.txt matches sha256sum" diff -q <(cd "${E}" && LC_ALL=C sha256sum map-two.pk3 map_one.pk3 | LC_ALL=C sort -k2) "${E}/maps.txt"
	check "bad name warned, not listed" has "etmain/Bad Name.pk3: name not allowed"
	check "metacharacter name warned, not listed" has "etmain/x;touch pwned2.pk3: name not allowed"
	check "stock pak warned, not listed" has "etmain/pak0.pk3: stock or mod pk3"
	check "notes.txt ignored silently" hasnt "notes.txt"
	check "cache written" test -s "${E}/.maps-cache"
	check "no temp files left" test -z "$(find "${W}" -name '.*.tmp' ! -name '*pwned*')"

	echo "== 9. maps re-run (cache)"
	run bash "${SCRIPT}" maps
	check "exit 0" test "${RC}" -eq 0
	check "nothing downloaded" hasnt "downloading"
	check "unchanged" has "maps.txt: 2 map(s), unchanged"
	check "nothing to change" has "maps manifest: nothing to change"

	echo "== 10. map changed, map removed, map added"
	head -c 11000 /dev/urandom > "${E}/map_one.pk3"
	rm -f "${E}/map-two.pk3"
	head -c 4000 /dev/urandom > "${E}/map3.pk3"
	run bash "${SCRIPT}" maps
	check "exit 0" test "${RC}" -eq 0
	check "two maps hashed (changed + new)" has "downloading 2 new or changed map(s)"
	check "maps.txt updated" diff -q <(cd "${E}" && LC_ALL=C sha256sum map3.pk3 map_one.pk3 | LC_ALL=C sort -k2) "${E}/maps.txt"
	check "removed map dropped" bash -c "! grep -q map-two '${E}/maps.txt'"

	echo "== 11. sha256sum -c accepts the manifest"
	check "sha256sum -c" bash -c "cd '${E}' && sha256sum -c --quiet maps.txt"

	# No name from the server was ever run as a command: neither in the
	# web space, nor in the login folder (where remote commands start),
	# nor in the test's working directory.
	check "no injected command ran" test -z "$(find "${W}" "${HOME}" "${PWD}" -maxdepth 1 -name 'pwned*' 2>/dev/null)"
}

suite sftp good sftp sftp
suite shell good shell shell
suite fallback broken auto shell

echo
echo "== 12. relative and ~/ FASTDL_PATH resolve against the login folder"
# Both transports must land in the same folder for the same FASTDL_PATH,
# or switching transports would upload to a second, unseen web space.
use_server good
rel="${HOMEWEB#"${HOME}/"}"
for tp in sftp shell; do
	# Literal "~/": it is the script that must handle it, not this shell.
	# shellcheck disable=SC2088
	for fp in "${rel}/${tp}-rel" "~/${rel}/${tp}-tilde"; do
		run env FASTDL_TRANSPORT="${tp}" FASTDL_PATH="${fp}" bash "${SCRIPT}" mod "${REL}" v0.3.0
		check "${tp}, FASTDL_PATH ${fp%%/*}/...: exit 0" test "${RC}" -eq 0
		check "${tp}, FASTDL_PATH ${fp%%/*}/...: pk3 under the login folder" \
			cmp -s "${REL}/vanguard_v0.3.0.pk3" "${HOME}/${fp#"~/"}/vanguard/vanguard_v0.3.0.pk3"
	done
done

echo "== 13. switching the transport keeps the maps cache"
# The shell transport lists with LC_ALL=C ls, the same columns sftp
# prints, so a cache written by one transport is valid for the other and
# a switch does not re-download every map.
run env FASTDL_TRANSPORT=sftp FASTDL_PATH="${T}/web-shell" bash "${SCRIPT}" maps
check "exit 0" test "${RC}" -eq 0
check "nothing downloaded after shell -> sftp" hasnt "downloading"
check "unchanged" has "maps.txt: 2 map(s), unchanged"

echo
echo "fastdl tests: ${PASS} passed, ${FAIL} failed"
if [ "${FAIL}" -ne 0 ]; then
	echo "--- sshd logs ---"
	tail -n 20 "${T}"/sshd_*.log
	exit 1
fi
