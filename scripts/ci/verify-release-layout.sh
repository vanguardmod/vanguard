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
# architecture and exported entry points, not only for presence. Each
# ELF/PE module must also be free of DWARF (.debug_* sections): release
# files are stripped, the unstripped copies live in the separate
# "debug-symbols" CI artifact (scripts/ci/strip-mod-libs.sh).
#
# Optional platforms: by default EVERY platform must be present. Set
#   VG_SKIP_PLATFORMS="macos"
# to accept an archive that lacks the listed platforms. Only platforms in
# VG_OPTIONAL_PLATFORMS (scripts/ci/mod-platforms.sh) may be skipped;
# naming a required platform there is itself an error, so the required
# set (Linux x86_64/i386/aarch64/armv7, Windows x64/x86) can never be
# waived by accident. build-all.yml sets it only when the macOS job did
# not deliver in time. A skipped platform that IS present is still fully
# verified.
#
# Bundled manual: set
#   VG_EXPECT_MANUAL="v0.5.0"
# (the tag scripts/ci/fetch-manual.sh fetched) to require
# manual/vanguardmod-manual-<tag>.pdf and the German
# manual/vanguardmod-manual-<tag>-de.pdf (PDF only) in the SERVER ZIP. The
# client ZIP must never contain manual/ (owner decision: manual goes to
# admins in the server ZIP and is a separate release asset; the client
# ZIP stays minimal) — checked always, independent of this variable. build-all.yml sets it whenever the manual was fetched, so a
# packaging step that forgot to copy it fails here. Unset/empty = no
# manual check (rc/CI runs packaged without manual, and
# backfill-macos.sh, which re-packs a published ZIP with its contents
# unchanged).
#
# Needs: unzip, file, readelf (binutils), and llvm-nm/llvm-objdump (apt
# package "llvm") to read the Mach-O and PE files on a Linux runner.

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

# Parse VG_SKIP_PLATFORMS (comma or space separated) into SKIP[]. A
# required platform in the list is a hard error, see the header.
SKIP=()
VG_SKIP_PLATFORMS="${VG_SKIP_PLATFORMS:-}"
for p in ${VG_SKIP_PLATFORMS//,/ }; do
	if ! vg_mod_file "${p}" cgame >/dev/null; then
		echo "::error::VG_SKIP_PLATFORMS: unknown platform '${p}'"
		exit 2
	fi
	if ! vg_is_optional "${p}"; then
		echo "::error::VG_SKIP_PLATFORMS: '${p}' is a required platform and cannot be skipped"
		exit 2
	fi
	SKIP+=("${p}")
done

# check_manual — require the bundled manual when VG_EXPECT_MANUAL is set.
VG_EXPECT_MANUAL="${VG_EXPECT_MANUAL:-}"
check_manual() {
	[ -n "${VG_EXPECT_MANUAL}" ] || return 0
	has_entry "manual/vanguardmod-manual-${VG_EXPECT_MANUAL}.pdf" ||
		fail "no manual/vanguardmod-manual-${VG_EXPECT_MANUAL}.pdf (VG_EXPECT_MANUAL)"
	# German manual too (bilingual since the release after v0.9.0).
	has_entry "manual/vanguardmod-manual-${VG_EXPECT_MANUAL}-de.pdf" ||
		fail "no manual/vanguardmod-manual-${VG_EXPECT_MANUAL}-de.pdf (VG_EXPECT_MANUAL)"
}

# is_skipped <platform> — exit 0 if the platform may be absent.
is_skipped() {
	local p
	for p in ${SKIP[@]+"${SKIP[@]}"}; do
		[ "${p}" = "$1" ] && return 0
	done
	return 1
}

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

# Entry list of the archive, one path per line.
unzip -Z1 "${ARCHIVE}" >"${WORK}/list" || { fail "not a readable zip"; exit 1; }

# has_entry <path> — exact match against the entry list.
has_entry() { grep -qxF "$1" "${WORK}/list"; }

# assert_no_debug_info <platform> <file>
# Release modules must be stripped (scripts/ci/strip-mod-libs.sh, owner
# decision for v0.8.0): DWARF only bloats every client download and
# belongs in the separate "debug-symbols" CI artifact. This is the
# safety net that catches a strip step that was skipped or ran on the
# wrong file (e.g. the pk3 zipped before the x86_64 strip). ELF: readelf
# reads every architecture; PE: llvm-objdump lists the sections. Mach-O
# is skipped: the linker never puts DWARF into the module itself.
assert_no_debug_info() {
	local platform="$1" f="$2" tool="" secs=""
	case "${platform}" in
		linux-*)   tool="$(command -v readelf || command -v llvm-readelf || true)"; [ -n "${tool}" ] && secs="$("${tool}" -S -W "${f}" | grep -o '\.debug_[a-z_]*' | sort -u)" ;;
		windows-*) tool="$(command -v llvm-objdump || true)"; [ -n "${tool}" ] && secs="$("${tool}" -h "${f}" | grep -o '\.debug_[a-z_]*' | sort -u)" ;;
		*)         return 0 ;;
	esac
	if [ -z "${tool}" ]; then
		fail "cannot check $(basename "${f}") for debug info (no readelf/llvm-objdump)"
	elif [ -n "${secs}" ]; then
		fail "$(basename "${f}") (${platform}) is not stripped: $(tr '\n' ' ' <<<"${secs}")— see scripts/ci/strip-mod-libs.sh"
	fi
}

# check_modules <prefix-in-archive> <module ...>
# For every platform: assert <prefix><file> exists for each module,
# extract them into one dir per platform and run verify-mod-libs.sh.
check_modules() {
	local prefix="$1"
	shift
	local platform module name missing
	for platform in "${VG_PLATFORMS[@]}"; do
		missing=0
		# An allowed-to-be-missing platform that is completely absent is
		# reported, not failed. If even one of its modules is present, it
		# is checked like any other platform (half a platform is a bug).
		if is_skipped "${platform}"; then
			local any=0
			for module in "$@"; do
				has_entry "${prefix}$(vg_mod_file "${platform}" "${module}")" && any=1
			done
			if [ "${any}" -eq 0 ]; then
				echo "::warning::${KIND} $(basename "${ARCHIVE}"): ${platform} not included (optional platform, VG_SKIP_PLATFORMS)"
				continue
			fi
		fi
		mkdir -p "${WORK}/${platform}"
		for module in "$@"; do
			name="$(vg_mod_file "${platform}" "${module}")"
			if has_entry "${prefix}${name}"; then
				# -j: flatten, the verifier wants plain file names in one dir.
				unzip -q -j -o "${ARCHIVE}" "${prefix}${name}" -d "${WORK}/${platform}"
				assert_no_debug_info "${platform}" "${WORK}/${platform}/${name}"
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
		# and they would only bloat every client download (~2 MB per
		# platform). Catches a regression of the v0.8.0 pk3 layout.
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
		check_manual
		;;
	client-zip)
		grep -Eq '^vanguard/vanguard_.*\.pk3$' "${WORK}/list" || fail "no vanguard/vanguard_*.pk3"
		has_entry "vanguard/description.txt" || fail "no vanguard/description.txt (mod menu brand string)"
		has_entry "INSTALL.md" || fail "no INSTALL.md"
		# The manual belongs to the server ZIP only (see header).
		if grep -q '^manual/' "${WORK}/list"; then
			fail "contains manual/ (the manual PDF belongs in the server ZIP only)"
		fi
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
echo "== ${KIND} ${ARCHIVE}: OK (platforms: ${VG_PLATFORMS[*]}${SKIP[0]+; allowed to be missing: ${SKIP[*]}})"
