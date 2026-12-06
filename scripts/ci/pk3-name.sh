#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# pk3-name.sh — the ONE place (for shell and CI) that turns a release
# version into the file name of the mod pk3, and back.
#
#   scripts/ci/pk3-name.sh token   <version>   v0.15.1      -> v000.015.001
#   scripts/ci/pk3-name.sh tag     <token>     v000.015.001 -> v0.15.1
#   scripts/ci/pk3-name.sh main    <version>   v0.15.1      -> vanguard_v000.015.001.pk3
#   scripts/ci/pk3-name.sh modules <version>   v0.15.1      -> zzz_vanguard_modules_v000.015.001.pk3
#   scripts/ci/pk3-name.sh legacy  <version>   v0.15.1      -> vanguard_v0.15.1.pk3
#
# Or source it and call vg_pk3_token / vg_pk3_tag / vg_pk3_main /
# vg_pk3_modules / vg_pk3_legacy directly.
#
# WHY THE NUMBERS ARE ZERO-PADDED (v0.15.1 and later)
#   ETLegacy puts every *.pk3 of the mod folder on the search path in
#   name order (src/qcommon/files.c, FS_AddGameDirectory: qsort with
#   paksort -> FS_PathCmp, a byte compare that only folds a-z to A-Z), and
#   a pk3 added LATER is searched FIRST. So when several VanguardMod pk3s
#   lie in a player's vanguard/ folder - which is the normal case, the
#   client keeps every pk3 it ever auto-downloaded - the one whose NAME
#   sorts last wins for every file they share (cgame, ui, menus, ...)
#   whenever sv_pure does not filter, i.e. in the main menu and on
#   sv_pure 0 servers. With plain version numbers that is wrong:
#   "vanguard_v0.8.0.pk3" sorts AFTER "vanguard_v0.15.0.pk3" ('8' > '1'),
#   so a player who once downloaded v0.8.0 sees the v0.8.0 menus (and
#   "v0.8.0" in the corner) forever. Every v0.9.x beats every v0.1x.
#
#   Three digits per number make byte order equal version order, and the
#   new names sort after EVERY old one: old names have a '.' right after
#   "vanguard_v0", new ones a '0' ('0' > '.'). Release candidates keep
#   sorting before their release ("v000.016.000-rc1" < "v000.016.000",
#   '-' < '.'). The version string shown in game (ui/version_generated.h)
#   is NOT affected; only the file name changes.
#
#   The padded name still matches every consumer we ship or shipped:
#   the "vanguard_v*.pk3" globs (egg, docs), the updater's regex
#   ^vanguard_v(\d+(?:\.\d+){1,3}(?:-...)?)\.pk3$ (\d+ accepts leading
#   zeros, and the updater compares int() values), `sort -V`, and
#   fastdl.sh's MOD_RE. Places that build the name FROM a tag call this
#   script; places that read a tag FROM a name call `tag`.
#
#   Releases up to v0.15.0 keep their published (unpadded) names forever:
#   their pk3 checksums are on the servers. Tools that handle an
#   arbitrary release therefore accept BOTH names (vg_pk3_main first,
#   vg_pk3_legacy as the fallback) instead of hard-coding a cut-over
#   version.
#
#   cmake/VanguardPk3Name.cmake implements the same rule for the build;
#   tests/pk3name/run_tests.sh checks that both agree.
#
# Input that is not "v<number>[.<number>...][suffix]" (e.g. a non-git
# "2.83-dirty" fallback version) is passed through unchanged, like cmake.

# vg_pk3_token VERSION: print the zero-padded version token.
vg_pk3_token() {
	local v="$1" suffix out="" part parts
	if [[ ! "${v}" =~ ^v([0-9]+(\.[0-9]+)*)(.*)$ ]]; then
		printf '%s\n' "${v}"
		return 0
	fi
	IFS=. read -ra parts <<<"${BASH_REMATCH[1]}"
	suffix="${BASH_REMATCH[3]}"
	for part in "${parts[@]}"; do
		# 10# : "010" must not be read as octal. A number above 999 would
		# need a fourth digit and break the byte order - refuse it.
		part=$((10#${part}))
		if [ "${part}" -gt 999 ]; then
			echo "pk3-name.sh: version number ${part} in '${v}' has more than 3 digits" >&2
			return 1
		fi
		out+="${out:+.}$(printf '%03d' "${part}")"
	done
	printf 'v%s%s\n' "${out}" "${suffix}"
}

# vg_pk3_tag TOKEN: undo the padding (v000.015.001 -> v0.15.1). Old,
# unpadded names come back unchanged, so this is safe on any pk3 name.
vg_pk3_tag() {
	local v="$1" suffix out="" part parts
	if [[ ! "${v}" =~ ^v([0-9]+(\.[0-9]+)*)(.*)$ ]]; then
		printf '%s\n' "${v}"
		return 0
	fi
	IFS=. read -ra parts <<<"${BASH_REMATCH[1]}"
	suffix="${BASH_REMATCH[3]}"
	for part in "${parts[@]}"; do
		out+="${out:+.}$((10#${part}))"
	done
	printf 'v%s%s\n' "${out}" "${suffix}"
}

# vg_pk3_main VERSION: the main mod pk3 of a release (v0.15.1 and later).
vg_pk3_main() {
	local t
	t="$(vg_pk3_token "$1")" || return 1
	printf 'vanguard_%s.pk3\n' "${t}"
}

# vg_pk3_modules VERSION: the macOS backfill pk3 (scripts/ci/backfill-macos.sh).
vg_pk3_modules() {
	local t
	t="$(vg_pk3_token "$1")" || return 1
	printf 'zzz_vanguard_modules_%s.pk3\n' "${t}"
}

# vg_pk3_legacy VERSION: the name releases up to v0.15.0 were published
# with (unpadded). Only for finding the pk3 of such an old release.
vg_pk3_legacy() {
	printf 'vanguard_%s.pk3\n' "$1"
}

# Executed (not sourced): dispatch the subcommand.
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
	set -euo pipefail
	[ "$#" -eq 2 ] || { echo "usage: $0 token|tag|main|modules|legacy <version>" >&2; exit 2; }
	case "$1" in
		token)   vg_pk3_token "$2" ;;
		tag)     vg_pk3_tag "$2" ;;
		main)    vg_pk3_main "$2" ;;
		modules) vg_pk3_modules "$2" ;;
		legacy)  vg_pk3_legacy "$2" ;;
		*) echo "usage: $0 token|tag|main|modules|legacy <version>" >&2; exit 2 ;;
	esac
fi
