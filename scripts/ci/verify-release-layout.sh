#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# verify-release-layout.sh — check that a finished release artefact
# carries every platform listed in scripts/ci/mod-platforms.sh.
#
# Usage:
#   scripts/ci/verify-release-layout.sh pk3        <vanguard_vX.pk3>
#   scripts/ci/verify-release-layout.sh server-zip <vanguard-vX-server.zip>
#   scripts/ci/verify-release-layout.sh client-zip <vanguard-vX-client.zip>
#
# WHY this exists: the pk3 is assembled from whatever prebuilt modules
# cmake finds at configure time (VANGUARD_EXTRA_MOD_DIRS in
# cmake/ETLBuildMod.cmake). A missing artifact therefore does not break
# the build, it silently produces a pk3 without that platform — and the
# first person to notice would be a Mac or Raspberry Pi player who cannot
# join. This script turns that into a hard, clearly named CI failure:
# "::error::pk3 is missing cgame_mac (macos)".
#
# Every module found is extracted to a temp dir and run through
# scripts/ci/verify-mod-libs.sh, so the artefact is checked for name,
# architecture and exported entry points, not only for presence.
#
# Needs: unzip, file, and llvm-nm/llvm-objdump (apt package "llvm") to
# read the Mach-O and PE files on a Linux runner.

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/ci/mod-platforms.sh
. "${SCRIPT_DIR}/mod-platforms.sh"

if [ $# -ne 2 ]; then
	echo "usage: $0 pk3|server-zip|client-zip <archive>" >&2
	exit 2
fi
KIND="$1"
ARCHIVE="$2"
if [ ! -f "${ARCHIVE}" ]; then
	echo "::error::${ARCHIVE} does not exist"
	exit 1
fi

FAILED=0
fail() {
	echo "::error::${KIND} $(basename "${ARCHIVE}"): $*"
	FAILED=1
}

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

# Entry list of the archive, one path per line.
unzip -Z1 "${ARCHIVE}" >"${WORK}/list" || { fail "not a readable zip"; exit 1; }

# has_entry <path> — exact match against the entry list.
has_entry() { grep -qxF "$1" "${WORK}/list"; }

# check_modules <prefix-in-archive> <module ...>
# For every platform: assert <prefix><file> exists for each module,
# extract them into one dir per platform and run verify-mod-libs.sh.
check_modules() {
	local prefix="$1"
	shift
	local platform module name missing
	for platform in "${VG_PLATFORMS[@]}"; do
		missing=0
		mkdir -p "${WORK}/${platform}"
		for module in "$@"; do
			name="$(vg_mod_file "${platform}" "${module}")"
			if has_entry "${prefix}${name}"; then
				# -j: flatten, the verifier wants plain file names in one dir.
				unzip -q -j -o "${ARCHIVE}" "${prefix}${name}" -d "${WORK}/${platform}"
			else
				fail "missing ${prefix}${name} (${platform})"
				missing=1
			fi
		done
		if [ "${missing}" -eq 0 ]; then
			"${SCRIPT_DIR}/verify-mod-libs.sh" "${platform}" "${WORK}/${platform}" "$@" || FAILED=1
		fi
	done
}

case "${KIND}" in
	pk3)
		# Clients extract cgame + ui from the pk3 (FS_CL_ExtractFromPakFile
		# via Sys_LoadGameDll, src/sys/sys_main.c), so the pk3 needs them
		# for every platform a player might use.
		check_modules "" cgame ui
		# Server modules must NOT be in the public pk3: the engine never
		# loads them from there (sv_game.c: VM_Create(..., qfalse, ...)),
		# they would only bloat every client download, and the protected
		# WolfGuard qagame must never be redistributed this way.
		if grep -Eq '^(qagame|tvgame)' "${WORK}/list"; then
			fail "contains server modules: $(grep -E '^(qagame|tvgame)' "${WORK}/list" | tr '\n' ' ')"
		fi
		;;
	server-zip)
		# Server admins unpack this into the ET: Legacy install dir; the
		# server dlopen()s the loose qagame/tvgame of its own platform
		# from fs_game (vanguard/).
		check_modules "vanguard/" qagame tvgame
		grep -Eq '^vanguard/vanguard_.*\.pk3$' "${WORK}/list" || fail "no vanguard/vanguard_*.pk3"
		has_entry "vanguard/description.txt" || fail "no vanguard/description.txt (mod menu brand string)"
		grep -q '^vanguard/omni-bot/' "${WORK}/list" || fail "no vanguard/omni-bot/ runtime"
		has_entry "INSTALL.md" || fail "no INSTALL.md"
		;;
	client-zip)
		grep -Eq '^vanguard/vanguard_.*\.pk3$' "${WORK}/list" || fail "no vanguard/vanguard_*.pk3"
		has_entry "vanguard/description.txt" || fail "no vanguard/description.txt (mod menu brand string)"
		has_entry "INSTALL.md" || fail "no INSTALL.md"
		;;
	*)
		echo "usage: $0 pk3|server-zip|client-zip <archive>" >&2
		exit 2
		;;
esac

if [ "${FAILED}" -ne 0 ]; then
	echo "== ${KIND} ${ARCHIVE}: FAILED"
	exit 1
fi
echo "== ${KIND} ${ARCHIVE}: OK (platforms: ${VG_PLATFORMS[*]})"
