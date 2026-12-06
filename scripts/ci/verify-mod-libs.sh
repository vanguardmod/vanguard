#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# verify-mod-libs.sh — sanity-check the mod modules of ONE platform.
#
# Usage:
#   scripts/ci/verify-mod-libs.sh <platform> <dir> [module ...]
#
#   <platform>  one of VG_PLATFORMS in scripts/ci/mod-platforms.sh
#   <dir>       directory holding the modules (e.g. build/vanguard)
#   [module]    modules to check; default: cgame ui qagame tvgame
#
# For every module it checks:
#   1. the file exists under the exact name the engine asks for
#      (Sys_GetDLLName, see mod-platforms.sh) — a wrong name is never
#      loaded, so this is the most important check;
#   2. `file` reports the right bitness + instruction set (catches a
#      host compiler sneaking in instead of the cross toolchain);
#   3. the two entry points the engine resolves after loading,
#      dllEntry and vmMain (Sys_LoadGameDll in src/sys/sys_main.c), are
#      exported — for macOS in BOTH slices of the universal binary;
#   4. qagame only, on platforms with an Omni-bot runtime: the Omni-bot
#      glue is compiled in (the v0.5.2-rc1 regression, where a build
#      flag silently dropped every #ifdef FEATURE_OMNIBOT block).
#   5. since v0.15.0, qagame and tvgame: the vendored SQLite (qagame)
#      and Lua (both) are compiled in, linked STATICALLY (no sqlite/lua
#      entry in the module's dynamic dependencies — server owners must
#      not need to install anything) and NOT exported (no sqlite3_* /
#      lua_* / luaL_* in the export table; an exported copy could be
#      interposed with the engine's own SQLite on Linux). See
#      cmake/VanguardBundledLibs.cmake.
#
# Runs on the Linux and macOS CI runners. Tool lookup prefers LLVM
# (llvm-nm/llvm-objdump read ELF, PE and Mach-O alike on any host) and
# falls back to the native binutils / Xcode tools.
#
# Exit status: 0 = all good, 1 = at least one check failed (every
# failure is printed as a GitHub ::error:: annotation first, so one run
# shows all problems instead of only the first).

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/ci/mod-platforms.sh
. "${SCRIPT_DIR}/mod-platforms.sh"

if [ $# -lt 2 ]; then
	echo "usage: $0 <platform> <dir> [module ...]" >&2
	exit 2
fi

PLATFORM="$1"
DIR="$2"
shift 2
MODULES=("$@")
if [ ${#MODULES[@]} -eq 0 ]; then
	MODULES=(cgame ui qagame tvgame)
fi

if ! vg_mod_file "${PLATFORM}" cgame >/dev/null; then
	echo "::error::verify-mod-libs: unknown platform '${PLATFORM}'" >&2
	exit 2
fi

# first_tool <candidate ...> — print the first candidate found on PATH.
# Versioned names cover Ubuntu runners where only llvm-nm-NN exists.
first_tool() {
	local t
	for t in "$@"; do
		if command -v "${t}" >/dev/null 2>&1; then
			echo "${t}"
			return 0
		fi
	done
	return 1
}
NM="$(first_tool llvm-nm llvm-nm-19 llvm-nm-18 llvm-nm-17 llvm-nm-16 llvm-nm-15 llvm-nm-14 nm || true)"
OBJDUMP="$(first_tool llvm-objdump llvm-objdump-19 llvm-objdump-18 llvm-objdump-17 llvm-objdump-16 llvm-objdump-15 llvm-objdump-14 x86_64-w64-mingw32-objdump i686-w64-mingw32-objdump || true)"

FAILED=0
fail() {
	echo "::error::[${PLATFORM}] $*"
	FAILED=1
}

# exported_symbols <file>
# Print the exported (defined, global) symbol names of <file>, one per
# line, without the leading underscore Mach-O adds. For a universal
# Mach-O it prints the symbols of the slice given in $SLICE.
exported_symbols() {
	local f="$1"
	case "${PLATFORM}" in
		windows-*)
			# What the engine's GetProcAddress() sees is the PE export
			# directory, not a symbol table (which a DLL may or may not
			# carry, and which strip-mod-libs.sh may have thinned) — so
			# read the export directory. llvm-objdump and GNU objdump both print one
			# "<ordinal> <hint> <name>"-ish line per export; the name is
			# always the last field.
			[ -n "${OBJDUMP}" ] || { echo "::error::no objdump found" >&2; return 1; }
			"${OBJDUMP}" -p "${f}" | awk '{print $NF}'
			;;
		macos)
			if command -v lipo >/dev/null 2>&1; then
				# On the macOS runner: thin the slice out, then Apple nm.
				local tmp
				tmp="$(mktemp)"
				lipo "${f}" -thin "${SLICE}" -output "${tmp}" &&
					nm -gU "${tmp}" | awk '{print $NF}' | sed 's/^_//'
				rm -f "${tmp}"
			else
				# On Linux (packaging job): llvm-nm understands fat Mach-O.
				"${NM}" -g --defined-only --arch="${SLICE}" "${f}" | awk '{print $NF}' | sed 's/^_//'
			fi
			;;
		*)
			# ELF: the dynamic symbol table is what dlsym() sees.
			"${NM}" -D --defined-only "${f}" | awk '{print $NF}'
			;;
	esac
}

# dynamic_deps <file> — the libraries the loader must find for <file>,
# one per line (ELF NEEDED, PE "DLL Name", Mach-O load commands).
dynamic_deps() {
	local f="$1"
	case "${PLATFORM}" in
		windows-*)
			"${OBJDUMP}" -p "${f}" | awk '/DLL Name:/ {print $NF}'
			;;
		macos)
			if command -v otool >/dev/null 2>&1; then
				otool -L "${f}" | awk 'NR > 1 {print $1}'
			else
				"${OBJDUMP}" --macho --dylibs-used --arch=all "${f}" | awk '/^\t/ {print $1}'
			fi
			;;
		*)
			if [ -n "${OBJDUMP}" ] && "${OBJDUMP}" -p "${f}" >/dev/null 2>&1; then
				"${OBJDUMP}" -p "${f}" | awk '/NEEDED/ {print $2}'
			else
				readelf -d "${f}" | awk '/NEEDED/ {gsub(/[][]/, "", $NF); print $NF}'
			fi
			;;
	esac
}

# check_bundled <file> <label> <module> — check 5 (see header).
check_bundled() {
	local f="$1" label="$2" module="$3" deps syms bad
	# Compiled in: strings that only the library itself contains.
	# "SQLite format 3" is SQLite's database file header magic,
	# "$LuaVersion: Lua 5.4" is Lua's lua_ident; both survive stripping.
	# grep -a on the file itself, not `strings | grep -q`: with pipefail
	# the early exit of grep -q kills strings with SIGPIPE and the
	# pipeline reports failure even on a match.
	if [ "${module}" = qagame ]; then
		grep -aqF "SQLite format 3" "${f}" ||
			fail "${label}: SQLite is not compiled in (FEATURE_DBMS/BUNDLED_SQLITE3 off?) - XP save, prestige and skill rating would do nothing"
	fi
	grep -aqF 'LuaVersion: Lua 5.4' "${f}" ||
		fail "${label}: Lua 5.4 is not compiled in (FEATURE_LUA/BUNDLED_LUA off?) - lua_modules would do nothing"

	# Statically linked: no sqlite/lua library among the dependencies.
	deps="$(dynamic_deps "${f}")"
	echo "   ${label}: depends on: $(tr '\n' ' ' <<<"${deps}")"
	bad="$(grep -Ei 'sqlite|lua' <<<"${deps}" || true)"
	[ -z "${bad}" ] || fail "${label}: links a shared SQLite/Lua (${bad//$'\n'/ }) - must be static"

	# Not exported.
	if [ "${PLATFORM}" = macos ]; then
		syms=""
		for SLICE in x86_64 arm64; do
			syms+="$(exported_symbols "${f}")"$'\n'
		done
	else
		syms="$(exported_symbols "${f}")"
	fi
	bad="$(grep -E '^(sqlite3_|lua_|luaL_|luaopen_)' <<<"${syms}" | head -5 || true)"
	[ -z "${bad}" ] || fail "${label}: exports SQLite/Lua symbols (${bad//$'\n'/ } ...) - they must stay hidden"
}

check_exports() {
	local f="$1" label="$2" syms sym
	syms="$(exported_symbols "${f}")"
	for sym in dllEntry vmMain; do
		if ! grep -qx "${sym}" <<<"${syms}"; then
			fail "${label}: entry point '${sym}' is not exported — the engine cannot call into this module"
		fi
	done
}

FILE_RE="$(vg_file_regex "${PLATFORM}")"
echo "== ${PLATFORM}: checking ${MODULES[*]} in ${DIR}"

for module in "${MODULES[@]}"; do
	name="$(vg_mod_file "${PLATFORM}" "${module}")"
	f="${DIR}/${name}"

	# 1. exact file name
	if [ ! -f "${f}" ]; then
		fail "missing ${name} in ${DIR} (the engine only ever asks for this exact name)"
		continue
	fi

	# 2. file type / architecture
	desc="$(file -b "${f}")"
	echo "   ${name}: ${desc}"
	if ! grep -Eq "${FILE_RE}" <<<"${desc}"; then
		fail "${name}: wrong binary type, expected /${FILE_RE}/"
	fi
	if [ "${PLATFORM}" = macos ]; then
		# Universal = Intel Macs AND Apple Silicon, from one file. ET:
		# Legacy's own macOS engine is universal too, so a single-arch
		# module would fail to load on half the Macs.
		for slice in x86_64 arm64; do
			grep -q "${slice}" <<<"${desc}" || fail "${name}: universal binary lacks the ${slice} slice"
		done
	fi

	# 3. exported entry points
	if [ "${PLATFORM}" = macos ]; then
		for SLICE in x86_64 arm64; do
			check_exports "${f}" "${name} (${SLICE})"
		done
	else
		check_exports "${f}" "${name}"
	fi

	# 4. Omni-bot glue in qagame
	if [ "${module}" = qagame ] && vg_has_omnibot "${PLATFORM}"; then
		count="$(strings -a "${f}" | grep -ic omni || true)"
		echo "   ${name}: Omni-bot string count ${count}"
		if [ "${count}" -lt 5 ]; then
			fail "${name}: FEATURE_OMNIBOT missing (only ${count} 'omni' strings, expect 30+). Check FEATURE_OMNIBOT/FORCE_OMNIBOT in the configure step."
		fi
	fi

	# 5. vendored SQLite/Lua: compiled in, static, hidden (v0.15.0)
	if [ "${module}" = qagame ] || [ "${module}" = tvgame ]; then
		check_bundled "${f}" "${name}" "${module}"
	fi
done

if [ "${FAILED}" -ne 0 ]; then
	echo "== ${PLATFORM}: FAILED"
	exit 1
fi
echo "== ${PLATFORM}: OK"
