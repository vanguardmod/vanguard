#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# tests/fastdl/run_tests.sh — scripts/ci/fastdl.sh against a real SFTP server.
#
# WHY a real sshd: the script's correctness is mostly about what the
# OpenSSH sftp client really does (batch error handling, "ls -ln" output,
# posix-rename onto existing files, host key pinning). A mock would only
# test our assumptions about it. OpenSSH's sshd runs fine as an
# unprivileged user on a high port with its own host key, so the test
# needs no root and no network, only openssh-server + openssh-client.
#
# The "web space" is a temp directory; FASTDL_PATH points at it with an
# absolute path, FASTDL_USER is the current user.
#
# Cases:
#   1. secrets missing          -> notice, exit 0, nothing touched
#   2. invalid FASTDL_PATH      -> error before connecting
#   3. wrong host key           -> refused (pinning works), nothing touched
#   4. mod dry run              -> prints the plan, changes nothing
#   5. mod upload + prune       -> new pk3 uploaded, old versions outside the
#                                  keep list deleted, kept ones and foreign
#                                  files untouched, temp leftovers removed
#   6. mod re-run               -> "already on the web space", no change
#   7. mod upload, broken copy  -> a remote pk3 with the wrong size is replaced
#   8. maps first run           -> maps.txt = sha256sum of the valid maps,
#                                  bad names / stock paks left out
#   9. maps re-run              -> unchanged, nothing downloaded again (cache)
#  10. maps changed + removed   -> new checksum, removed map dropped
#  11. maps output accepted by sha256sum -c on the web space

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="${HERE}/../../scripts/ci/fastdl.sh"
SSHD="${SSHD:-$(command -v sshd || echo /usr/sbin/sshd)}"
[ -x "${SSHD}" ] || { echo "SKIP: sshd not found (install openssh-server)"; exit 0; }

T="$(mktemp -d)"
SSHD_PID=""
cleanup() {
	[ -n "${SSHD_PID}" ] && kill "${SSHD_PID}" 2>/dev/null || true
	rm -rf -- "${T:?}"
}
trap cleanup EXIT

PASS=0; FAIL=0
ok()  { echo "  [ok]   $*"; PASS=$((PASS + 1)); }
bad() { echo "  [FAIL] $*"; FAIL=$((FAIL + 1)); }
check() { local w="$1"; shift; if "$@"; then ok "$w"; else bad "$w"; fi; }
has()   { grep -qF -- "$1" "${T}/out.txt"; }
hasnt() { ! grep -qF -- "$1" "${T}/out.txt"; }

# --- local sshd --------------------------------------------------------------
mkdir -p "${T}/ssh" "${T}/web"
ssh-keygen -q -t ed25519 -N '' -f "${T}/ssh/host" -C fastdl-test-host
ssh-keygen -q -t ed25519 -N '' -f "${T}/ssh/user" -C fastdl-test-user
ssh-keygen -q -t ed25519 -N '' -f "${T}/ssh/other" -C fastdl-test-other
cp "${T}/ssh/user.pub" "${T}/ssh/authorized_keys"
chmod 600 "${T}/ssh/authorized_keys"
PORT="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')"
cat > "${T}/ssh/sshd_config" <<EOF
Port ${PORT}
ListenAddress 127.0.0.1
HostKey ${T}/ssh/host
PidFile ${T}/ssh/sshd.pid
AuthorizedKeysFile ${T}/ssh/authorized_keys
PasswordAuthentication no
KbdInteractiveAuthentication no
PubkeyAuthentication yes
UsePAM no
StrictModes no
Subsystem sftp internal-sftp
EOF
# OpenSSH 9.8+ penalises a source address after a connection that closes
# before authentication (PerSourcePenalties). Case 3 does exactly that on
# purpose, which would block every later case from 127.0.0.1. Older sshd
# versions do not know the option, so add it only where it is accepted.
if "${SSHD}" -t -f "${T}/ssh/sshd_config" -o PerSourcePenalties=no 2>/dev/null; then
	echo "PerSourcePenalties no" >> "${T}/ssh/sshd_config"
fi
"${SSHD}" -D -e -f "${T}/ssh/sshd_config" 2> "${T}/sshd.log" &
SSHD_PID=$!
for _ in $(seq 1 50); do
	(exec 3<>"/dev/tcp/127.0.0.1/${PORT}") 2>/dev/null && break
	sleep 0.1
done

FASTDL_USER="$(id -un)"
export FASTDL_HOST=127.0.0.1 FASTDL_PORT="${PORT}" FASTDL_USER
FASTDL_SSH_KEY="$(cat "${T}/ssh/user")"
FASTDL_KNOWN_HOSTS="[127.0.0.1]:${PORT} $(cut -d' ' -f1-2 "${T}/ssh/host.pub")"
export FASTDL_SSH_KEY FASTDL_KNOWN_HOSTS
export FASTDL_PATH="${T}/web"
export RUNNER_TEMP="${T}"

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

echo "== 1. secrets missing"
run env -u FASTDL_SSH_KEY bash "${SCRIPT}" mod "${REL}" v0.3.0
check "exit 0" test "${RC}" -eq 0
check "notice names the missing secret" has "::notice::fastdl: skipped, secrets not set: FASTDL_SSH_KEY"
check "nothing uploaded" test ! -e "${T}/web/vanguard"

echo "== 2. invalid FASTDL_PATH"
run env FASTDL_PATH='/tmp/x"; rm -rf /' bash "${SCRIPT}" maps
check "refused" test "${RC}" -ne 0
check "error message" has "FASTDL_PATH may only contain"

echo "== 3. wrong host key"
run env FASTDL_KNOWN_HOSTS="[127.0.0.1]:${PORT} $(cut -d' ' -f1-2 "${T}/ssh/other.pub")" \
	bash "${SCRIPT}" mod "${REL}" v0.3.0
check "refused" test "${RC}" -ne 0
check "connection error reported" has "SFTP connection failed"
check "because of the host key" has "Host key verification failed"
check "nothing uploaded" test ! -e "${T}/web/vanguard"

# Web space state before the first real run: older versions, a foreign
# file, and a temp leftover of an interrupted earlier upload.
mkdir -p "${T}/web/vanguard" "${T}/web/etmain"
for v in v0.1.0 v0.2.0 v0.2.1; do echo "$v" > "${T}/web/vanguard/vanguard_${v}.pk3"; done
echo old > "${T}/web/vanguard/zzz_vanguard_modules_v0.1.0.pk3"
echo foreign > "${T}/web/vanguard/readme.txt"
echo foreign > "${T}/web/vanguard/other_mod.pk3"
echo partial > "${T}/web/vanguard/.vanguard_v0.2.1.pk3.tmp"

echo "== 4. mod dry run"
run env DRY_RUN=1 bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
check "exit 0" test "${RC}" -eq 0
check "plan shows the upload" has "put \"${REL}/vanguard_v0.3.0.pk3\""
check "plan shows the prune" has "-rm \"${T}/web/vanguard/vanguard_v0.1.0.pk3\""
check "nothing uploaded" test ! -e "${T}/web/vanguard/vanguard_v0.3.0.pk3"
check "nothing deleted" test -e "${T}/web/vanguard/vanguard_v0.1.0.pk3"

echo "== 5. mod upload + prune (keep v0.3.0 v0.2.1 v0.2.0)"
run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
check "exit 0" test "${RC}" -eq 0
check "main pk3 uploaded" cmp -s "${REL}/vanguard_v0.3.0.pk3" "${T}/web/vanguard/vanguard_v0.3.0.pk3"
check "modules pk3 uploaded" cmp -s "${REL}/zzz_vanguard_modules_v0.3.0.pk3" "${T}/web/vanguard/zzz_vanguard_modules_v0.3.0.pk3"
check "v0.1.0 deleted" test ! -e "${T}/web/vanguard/vanguard_v0.1.0.pk3"
check "v0.1.0 modules pk3 deleted" test ! -e "${T}/web/vanguard/zzz_vanguard_modules_v0.1.0.pk3"
check "v0.2.0 kept" test -e "${T}/web/vanguard/vanguard_v0.2.0.pk3"
check "v0.2.1 kept" test -e "${T}/web/vanguard/vanguard_v0.2.1.pk3"
check "foreign readme.txt kept" test -e "${T}/web/vanguard/readme.txt"
check "foreign other_mod.pk3 kept" test -e "${T}/web/vanguard/other_mod.pk3"
check "temp leftover removed" test ! -e "${T}/web/vanguard/.vanguard_v0.2.1.pk3.tmp"
check "no new temp files left" test -z "$(find "${T}/web" -name '.*.tmp')"

echo "== 6. mod re-run"
run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
check "exit 0" test "${RC}" -eq 0
check "reported as already there" has "vanguard/vanguard_v0.3.0.pk3: already on the web space"
check "nothing to change" has "mod pk3s: nothing to change"

echo "== 7. broken remote copy is replaced"
echo broken > "${T}/web/vanguard/vanguard_v0.3.0.pk3"
run bash "${SCRIPT}" mod "${REL}" v0.3.0 v0.2.1 v0.2.0
check "exit 0" test "${RC}" -eq 0
check "size mismatch warned" has "bytes on the web space"
check "replaced with the release file" cmp -s "${REL}/vanguard_v0.3.0.pk3" "${T}/web/vanguard/vanguard_v0.3.0.pk3"

# Maps on the web space: two good ones, names the game servers refuse.
E="${T}/web/etmain"
head -c 7000 /dev/urandom > "${E}/map_one.pk3"
head -c 9000 /dev/urandom > "${E}/map-two.pk3"
echo x > "${E}/Bad Name.pk3"
echo x > "${E}/pak0.pk3"
echo x > "${E}/notes.txt"

echo "== 8. maps first run"
run bash "${SCRIPT}" maps
check "exit 0" test "${RC}" -eq 0
check "maps.txt matches sha256sum" diff -q <(cd "${E}" && LC_ALL=C sha256sum map-two.pk3 map_one.pk3 | LC_ALL=C sort -k2) "${E}/maps.txt"
check "bad name warned, not listed" has "etmain/Bad Name.pk3: name not allowed"
check "stock pak warned, not listed" has "etmain/pak0.pk3: stock or mod pk3"
check "notes.txt ignored silently" hasnt "notes.txt"
check "cache written" test -s "${E}/.maps-cache"
check "no temp files left" test -z "$(find "${T}/web" -name '.*.tmp')"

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

echo
echo "fastdl tests: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ] || { echo "--- sshd log ---"; tail -20 "${T}/sshd.log"; exit 1; }
