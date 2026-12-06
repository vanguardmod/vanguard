#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# backfill-macos.sh — complete a GitHub Release that was published
# WITHOUT the optional macOS modules.
#
# Usage:
#   scripts/ci/backfill-macos.sh [--dry-run] [--from-dir <dir>] <tag> <mac-dir> [<workdir>]
#
#   <tag>       existing release tag, e.g. v0.8.1
#   <mac-dir>   directory with the four stripped macOS modules built AT
#               THAT TAG (cgame_mac, ui_mac, qagame_mac, tvgame_mac; the
#               "mod-macos" artifact of build-macos.yml)
#   <workdir>   scratch directory (default: a mktemp dir)
#   --from-dir  take vanguard-<tag>-{server,client}.zip from <dir> instead
#               of downloading them from the release (local testing)
#   --dry-run   build and verify everything, but do not upload or edit
#               the release; the finished ZIPs stay in <workdir>/out/
#
# Called by release.yml, job "complete": either the macOS job of the tag
# run finished after packaging had stopped waiting for it, or a manual
# workflow_dispatch backfill with an existing tag built it. Needs gh (GH_TOKEN,
# GH_REPO), unzip, zip, sha256sum and what verify-release-layout.sh
# needs.
#
# WHAT IT DOES
#   1. Downloads the release's server + client ZIP.
#   2. Stops (exit 0) if they already carry macOS (either the main pk3
#      has cgame_mac, or the modules pk3 below is already there).
#   3. Builds zzz_vanguard_modules_<tag>.pk3 (since v0.15.1 with the
#      zero-padded tag of scripts/ci/pk3-name.sh, e.g.
#      zzz_vanguard_modules_v000.015.001.pk3) = cgame + ui of EVERY
#      platform: the six required platforms are copied byte-for-byte out
#      of the published main pk3, macOS comes from <mac-dir>.
#   4. Adds that pk3 to both ZIPs and qagame_mac/tvgame_mac to the server
#      ZIP. The main vanguard_<tag>.pk3 inside the ZIPs is NOT touched:
#      the script asserts it is byte-identical (sha256) before and after.
#   5. Verifies everything strictly (all 7 platforms), then replaces the
#      two ZIP assets (--clobber) and rewrites the macOS paragraph of the
#      release body (between the <!-- vg-macos --> markers that
#      release.yml writes).
#
# WHY A SEPARATE PK3 INSTEAD OF REBUILDING vanguard_<tag>.pk3
# (full reasoning: docs/RELEASE_PROCESS.md "macOS backfill")
#   * A rebuilt main pk3 has the SAME name but a NEW checksum. Servers
#     that already installed the release keep the old one, updated
#     servers have the new one, and every client switching between them
#     re-downloads vanguard_<tag>.pk3 each time (same name, different
#     checksum). The published file must stay immutable.
#   * A pk3 with ONLY cgame_mac/ui_mac does not work on sv_pure 1
#     servers: SV_VerifyPaks_f (src/server/sv_client.c) requires the
#     client's cgame/ui pk3 checksum to equal the checksum of the pk3 in
#     which the SERVER finds cgame/ui of its own platform
#     (FS_FileIsInPAK(Sys_GetDLLName("cgame"))). A Mac client would load
#     cgame_mac from the mac-only pk3, report that pk3's checksum, and be
#     dropped as unpure.
#   * So the extra pk3 carries cgame + ui for ALL platforms and sorts
#     after vanguard_<tag>.pk3 ("zzz_" prefix): pk3s are searched in
#     reverse alphabetical order, so server and every client resolve
#     cgame/ui from this same pk3, and the pure check matches for
#     everybody. Servers that do not install it behave exactly as before
#     (it is never used if the server does not list it on sv_pure 1).
#   * Known limit of the "zzz_" scheme: a modules pk3 of an OLDER
#     backfilled release still sorts after the main pk3 of a NEWER one,
#     so outside sv_pure it would shadow it on a client that kept both.
#     No release has needed a backfill so far; if one does, its release
#     note should tell players to delete the modules pk3 after the next
#     release. (Main pk3s among themselves sort correctly since the
#     padded names of v0.15.1.)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/ci/mod-platforms.sh
. "${SCRIPT_DIR}/mod-platforms.sh"
# shellcheck source=scripts/ci/pk3-name.sh
. "${SCRIPT_DIR}/pk3-name.sh"

DRY_RUN=0
FROM_DIR=""
while [ $# -gt 0 ]; do
	case "$1" in
		--dry-run) DRY_RUN=1; shift ;;
		--from-dir) FROM_DIR="$2"; shift 2 ;;
		--) shift; break ;;
		-*) echo "unknown option $1" >&2; exit 2 ;;
		*) break ;;
	esac
done
if [ $# -lt 2 ] || [ $# -gt 3 ]; then
	echo "usage: $0 [--dry-run] [--from-dir <dir>] <tag> <mac-dir> [<workdir>]" >&2
	exit 2
fi
TAG="$1"
MAC_DIR="$(cd "$2" && pwd)"
WORK="${3:-$(mktemp -d)}"
mkdir -p "${WORK}"
WORK="$(cd "${WORK}" && pwd)"

# The tag ends up in file names and in the release body.
[[ "${TAG}" =~ ^v[0-9A-Za-z.+-]+$ ]] || { echo "::error::invalid tag '${TAG}'"; exit 2; }

SERVER_ZIP="vanguard-${TAG}-server.zip"
CLIENT_ZIP="vanguard-${TAG}-client.zip"
# pk3 names: zero-padded since v0.15.1 (scripts/ci/pk3-name.sh explains
# why). A backfill may run for an OLDER release that was published with
# the plain names; which one applies is decided below from what the
# published ZIP really contains, not from a hard-coded cut-over version.
MAIN_PK3="$(vg_pk3_main "${TAG}")"
MODS_PK3="$(vg_pk3_modules "${TAG}")"

# --- 0. macOS modules present and valid? -------------------------------
# Same checks as the build leg (name, universal Mach-O, exports, Omni-bot).
for m in cgame ui qagame tvgame; do
	test -f "${MAC_DIR}/$(vg_mod_file macos "${m}")" \
		|| { echo "::error::${MAC_DIR}/$(vg_mod_file macos "${m}") missing"; exit 1; }
done
"${SCRIPT_DIR}/verify-mod-libs.sh" macos "${MAC_DIR}"

# --- 1. get the published ZIPs -----------------------------------------
ORIG="${WORK}/orig"
rm -rf "${ORIG}" "${WORK}/server" "${WORK}/client" "${WORK}/out" "${WORK}/pk3"
mkdir -p "${ORIG}" "${WORK}/out" "${WORK}/pk3"
if [ -n "${FROM_DIR}" ]; then
	cp "${FROM_DIR}/${SERVER_ZIP}" "${FROM_DIR}/${CLIENT_ZIP}" "${ORIG}/"
else
	gh release download "${TAG}" -p "${SERVER_ZIP}" -p "${CLIENT_ZIP}" -D "${ORIG}"
fi
unzip -q "${ORIG}/${SERVER_ZIP}" -d "${WORK}/server"
unzip -q "${ORIG}/${CLIENT_ZIP}" -d "${WORK}/client"

if [ ! -f "${WORK}/server/vanguard/${MAIN_PK3}" ] && [ -f "${WORK}/server/vanguard/$(vg_pk3_legacy "${TAG}")" ]; then
	# Release up to v0.15.0: keep its naming for the modules pk3 too, so
	# the pair still sorts main -> modules like when it was published.
	MAIN_PK3="$(vg_pk3_legacy "${TAG}")"
	MODS_PK3="zzz_vanguard_modules_${TAG}.pk3"
fi
SPK3="${WORK}/server/vanguard/${MAIN_PK3}"
CPK3="${WORK}/client/vanguard/${MAIN_PK3}"
test -f "${SPK3}" || { echo "::error::${SERVER_ZIP} has no vanguard/${MAIN_PK3}"; exit 1; }
test -f "${CPK3}" || { echo "::error::${CLIENT_ZIP} has no vanguard/${MAIN_PK3}"; exit 1; }
MAIN_SHA="$(sha256sum "${SPK3}" | cut -d' ' -f1)"
[ "${MAIN_SHA}" = "$(sha256sum "${CPK3}" | cut -d' ' -f1)" ] \
	|| { echo "::error::server and client ZIP carry different ${MAIN_PK3}"; exit 1; }

# --- 2. already complete? ----------------------------------------------
# (Entry lists are captured first: `unzip | grep -q` under pipefail
# fails when grep exits early and unzip gets SIGPIPE.)
SPK3_LIST="$(unzip -Z1 "${SPK3}")"
if grep -qxF "$(vg_mod_file macos cgame)" <<<"${SPK3_LIST}"; then
	echo "::notice::${MAIN_PK3} already contains the macOS modules - nothing to backfill"
	exit 0
fi
if [ -f "${WORK}/server/vanguard/${MODS_PK3}" ]; then
	echo "::notice::${SERVER_ZIP} already contains ${MODS_PK3} - nothing to backfill"
	exit 0
fi
# The published ZIPs must be exactly the degraded "six required
# platforms" layout; anything else is not ours to patch.
VG_SKIP_PLATFORMS=macos "${SCRIPT_DIR}/verify-release-layout.sh" pk3 "${SPK3}"

# --- 3. modules pk3 ----------------------------------------------------
# Required platforms: copied out of the published pk3 (identical bytes to
# what every client already runs). macOS: the freshly built modules.
for p in "${VG_PLATFORMS[@]}"; do
	for m in cgame ui; do
		f="$(vg_mod_file "${p}" "${m}")"
		if [ "${p}" = macos ]; then
			cp "${MAC_DIR}/${f}" "${WORK}/pk3/"
		else
			unzip -q -j -o "${SPK3}" "${f}" -d "${WORK}/pk3"
		fi
	done
done
# -X: no extra file attributes (uid/gid, timestamps) — only what the
# engine reads. Files at the pk3 root, like in the main pk3.
(cd "${WORK}/pk3" && zip -q -X "${WORK}/${MODS_PK3}" ./*)
"${SCRIPT_DIR}/verify-release-layout.sh" pk3 "${WORK}/${MODS_PK3}"

# --- 4. complete the ZIPs ----------------------------------------------
cp "${WORK}/${MODS_PK3}" "${WORK}/server/vanguard/"
cp "${WORK}/${MODS_PK3}" "${WORK}/client/vanguard/"
chmod 644 "${WORK}/server/vanguard/${MODS_PK3}" "${WORK}/client/vanguard/${MODS_PK3}"
for m in qagame tvgame; do
	cp "${MAC_DIR}/$(vg_mod_file macos "${m}")" "${WORK}/server/vanguard/"
	chmod 755 "${WORK}/server/vanguard/$(vg_mod_file macos "${m}")"
done
(cd "${WORK}/server" && zip -qr "${WORK}/out/${SERVER_ZIP}" .)
(cd "${WORK}/client" && zip -qr "${WORK}/out/${CLIENT_ZIP}" .)

# --- 5. verify (strict: all 7 platforms) --------------------------------
"${SCRIPT_DIR}/verify-release-layout.sh" server-zip "${WORK}/out/${SERVER_ZIP}"
"${SCRIPT_DIR}/verify-release-layout.sh" client-zip "${WORK}/out/${CLIENT_ZIP}"
for z in "${SERVER_ZIP}" "${CLIENT_ZIP}"; do
	# The main pk3 must come out byte-identical: clients that already
	# downloaded it from a server must not have to download it again.
	got="$(unzip -p "${WORK}/out/${z}" "vanguard/${MAIN_PK3}" | sha256sum | cut -d' ' -f1)"
	[ "${got}" = "${MAIN_SHA}" ] \
		|| { echo "::error::${z}: ${MAIN_PK3} changed (${got} != ${MAIN_SHA})"; exit 1; }
	z_list="$(unzip -Z1 "${WORK}/out/${z}")"
	grep -qxF "vanguard/${MODS_PK3}" <<<"${z_list}" \
		|| { echo "::error::${z}: vanguard/${MODS_PK3} missing"; exit 1; }
done
echo "== backfill ${TAG}: ZIPs complete, ${MAIN_PK3} unchanged (sha256 ${MAIN_SHA})"

# --- 6. publish ----------------------------------------------------------
NOTE="**macOS: included** (added after the release by the macOS backfill, $(date -u +%Y-%m-%d)). The server and client ZIPs now also contain \`vanguard/${MODS_PK3}\` (cgame + ui for every platform) and the server ZIP \`vanguard/qagame_mac\` + \`vanguard/tvgame_mac\`. \`${MAIN_PK3}\` is unchanged (same checksum), so clients do not re-download it. Already running this release? Unzip the new server ZIP over your install (it only adds files), or copy those three files into \`vanguard/\`; Mac players can then join, including on \`sv_pure 1\`."

if [ "${DRY_RUN}" -eq 1 ]; then
	echo "dry run: not uploading. Files in ${WORK}/out/. Release note would be:"
	echo "${NOTE}"
	exit 0
fi

gh release upload "${TAG}" "${WORK}/out/${SERVER_ZIP}" "${WORK}/out/${CLIENT_ZIP}" --clobber

# Replace the paragraph between the markers release.yml writes; append it
# if the body has none (e.g. edited by hand).
gh release view "${TAG}" --json body --jq .body >"${WORK}/body.md"
NOTE="${NOTE}" python3 - "${WORK}/body.md" <<'PY'
import os, re, sys
path = sys.argv[1]
body = open(path, encoding="utf-8").read()
block = "<!-- vg-macos -->\n" + os.environ["NOTE"] + "\n<!-- /vg-macos -->"
new, n = re.subn(r"<!-- vg-macos -->.*?<!-- /vg-macos -->", lambda _m: block, body, flags=re.S)
if n == 0:
    new = body.rstrip("\n") + "\n\n" + block + "\n"
open(path, "w", encoding="utf-8").write(new)
PY
gh release edit "${TAG}" --notes-file "${WORK}/body.md"
echo "== backfill ${TAG}: release assets replaced and body updated"
