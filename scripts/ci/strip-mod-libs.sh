#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# strip-mod-libs.sh — remove debug info from the mod modules of ONE
# platform before they are packed into the release pk3 / server ZIP,
# keeping an unstripped copy for crash debugging.
#
# Usage:
#   scripts/ci/strip-mod-libs.sh <platform> <dir> <debug-dir> [module ...]
#
#   <platform>   one of VG_PLATFORMS in scripts/ci/mod-platforms.sh
#   <dir>        directory holding the modules; stripped IN PLACE
#   <debug-dir>  the untouched original of every module that was
#                actually changed is copied here first (created if
#                missing). CI uploads it as the "debug-symbols" artifact;
#                it must never end up in a release ZIP.
#   [module]     default: cgame ui qagame tvgame
#
# WHY (owner decision for v0.8.0): the Linux modules are compiled with
# -ggdb in every build type (cmake/ETLPlatform.cmake: "attach debug
# symbols to all builds for now"), so roughly three quarters of every
# Linux .so is DWARF. With four Linux architectures in the pk3 that is
# dead weight every player downloads on first connect. The DWARF is only
# useful to a developer with a crash backtrace, so it goes into a
# separate artifact instead.
#
# What is removed, per platform:
#
#   linux-*  `strip --strip-debug`: drops the .debug_* sections only.
#            .dynsym (what dlsym() resolves dllEntry/vmMain through) and
#            .symtab (function names in a backtrace) both stay — this is
#            deliberately NOT a full `strip`, so a crash log from a
#            release build still shows function names.
#   windows-* `<triple>-strip --strip-debug`, but only if the DLL has
#            .debug_* sections. cmake/ETLPlatform.cmake has `-s` link
#            flags for MinGW, yet the first CI run with this script
#            (v0.8.0 prep) found DWARF in every mod DLL (15-55 % of the
#            file), so in practice they are stripped too. The PE export
#            table (dllEntry/vmMain) is not touched by --strip-debug.
#            A DLL without DWARF is left byte-identical.
#   macos    `strip -x` (Apple strip; handles both slices of the
#            universal binary in one go): drops local symbols only;
#            global symbols, including the exported dllEntry/vmMain, stay.
#            The Release build has no -g, and macOS keeps DWARF in the
#            object files anyway, so the gain here is small; it is done
#            for consistency (~3-10 % per module). Stripping invalidates
#            the ad-hoc ("linker-signed") code signature ld64 puts on the
#            arm64 slice — observed on the macos-latest runner — and an
#            unsigned arm64 module would not load on Apple Silicon at
#            all. The script therefore checks `codesign --verify` and
#            re-signs ad-hoc (`codesign --force --sign -`), the same kind
#            of signature the linker made.
#
# Tool choice: the binutils that match the target (they are already on
# every runner because the compiler toolchain depends on them, so no new
# packages): native `strip` for x86_64/i386 (x86-64 binutils read
# elf32-i386) and on the native aarch64 runner, arm-linux-gnueabihf-strip
# for armv7, <triple>-strip for MinGW. llvm-strip, which handles every
# ELF architecture, is the fallback when the matching binutils are
# missing (e.g. running this locally for a platform you did not build).
#
# After stripping, the script asserts that no .debug_* section is left
# (ELF/PE). The caller must run scripts/ci/verify-mod-libs.sh on the
# stripped files afterwards — that is the check that dllEntry/vmMain are
# still exported and the Omni-bot glue is still there.
#
# Exit status: 0 = done, 1 = a module could not be stripped/verified,
# 2 = usage error.

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/ci/mod-platforms.sh
. "${SCRIPT_DIR}/mod-platforms.sh"

if [ $# -lt 3 ]; then
	echo "usage: $0 <platform> <dir> <debug-dir> [module ...]" >&2
	exit 2
fi

PLATFORM="$1"
DIR="$2"
DEBUG_DIR="$3"
shift 3
MODULES=("$@")
if [ ${#MODULES[@]} -eq 0 ]; then
	MODULES=(cgame ui qagame tvgame)
fi

if ! vg_mod_file "${PLATFORM}" cgame >/dev/null; then
	echo "::error::strip-mod-libs: unknown platform '${PLATFORM}'" >&2
	exit 2
fi

# first_tool <candidate ...> — print the first candidate found on PATH.
# Versioned llvm names cover Ubuntu runners where only llvm-strip-NN
# exists (same pattern as verify-mod-libs.sh).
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
LLVM_STRIPS=(llvm-strip llvm-strip-19 llvm-strip-18 llvm-strip-17 llvm-strip-16 llvm-strip-15 llvm-strip-14)

# Pick the strip binary for the platform (see "Tool choice" above).
case "${PLATFORM}" in
	linux-armv7)   STRIP="$(first_tool arm-linux-gnueabihf-strip "${LLVM_STRIPS[@]}" || true)" ;;
	linux-*)       STRIP="$(first_tool strip "${LLVM_STRIPS[@]}" || true)" ;;
	windows-x64)   STRIP="$(first_tool x86_64-w64-mingw32-strip "${LLVM_STRIPS[@]}" || true)" ;;
	windows-x86)   STRIP="$(first_tool i686-w64-mingw32-strip "${LLVM_STRIPS[@]}" || true)" ;;
	# Must be Apple's strip: GNU/llvm strip on a universal Mach-O either
	# refuses it or drops the code signature.
	macos)         STRIP="$(first_tool strip || true)" ;;
esac
if [ -z "${STRIP}" ]; then
	echo "::error::[${PLATFORM}] no strip tool found (need the target's binutils or llvm-strip)"
	exit 1
fi

# debug_sections <file> — print the names of DWARF sections in <file>,
# empty if there are none. readelf (GNU or llvm) reads ELF of every
# architecture, so armv7 needs no cross readelf; for PE the matching
# MinGW objdump (or llvm-objdump) lists the sections.
debug_sections() {
	local f="$1" tool
	case "${PLATFORM}" in
		linux-*)
			tool="$(first_tool readelf llvm-readelf || true)"
			[ -n "${tool}" ] || { echo "::error::no readelf found" >&2; return 1; }
			"${tool}" -S -W "${f}" | grep -o '\.debug_[a-z_]*' | sort -u
			;;
		windows-*)
			case "${PLATFORM}" in
				windows-x64) tool="$(first_tool x86_64-w64-mingw32-objdump llvm-objdump || true)" ;;
				*)           tool="$(first_tool i686-w64-mingw32-objdump llvm-objdump || true)" ;;
			esac
			[ -n "${tool}" ] || { echo "::error::no objdump found" >&2; return 1; }
			"${tool}" -h "${f}" | grep -o '\.debug_[a-z_]*' | sort -u
			;;
		*)
			# Mach-O: DWARF would live in a __DWARF segment, which the
			# linker never writes into the module itself (it stays in the
			# .o files / a .dSYM). Nothing to check.
			;;
	esac
}

# size_of <file> — byte size, portable between GNU (Linux runners) and
# BSD (macOS runner) stat.
size_of() { wc -c <"$1" | tr -d ' '; }

FAILED=0
fail() {
	echo "::error::[${PLATFORM}] $*"
	FAILED=1
}

mkdir -p "${DEBUG_DIR}"
echo "== ${PLATFORM}: stripping ${MODULES[*]} in ${DIR} with ${STRIP}"
printf '   %-24s %12s %12s\n' module before after

for module in "${MODULES[@]}"; do
	name="$(vg_mod_file "${PLATFORM}" "${module}")"
	f="${DIR}/${name}"
	if [ ! -f "${f}" ]; then
		fail "missing ${name} in ${DIR}"
		continue
	fi
	before="$(size_of "${f}")"

	case "${PLATFORM}" in
		linux-*|windows-*)
			secs="$(debug_sections "${f}")"
			if [ -z "${secs}" ]; then
				# Nothing to strip (e.g. a DLL that really was linked
				# with -s): leave the file byte-identical and keep no
				# debug copy, there is nothing to debug with.
				printf '   %-24s %12s %12s  (no DWARF, unchanged)\n' "${name}" "${before}" "${before}"
				continue
			fi
			# Keep the original first: the debug artifact is the full
			# unstripped module, so a developer can drop it in place of
			# the release file (same name) or let gdb pick it up for a
			# core dump via `set solib-search-path` (strip keeps the
			# build-id, so gdb can match the two; docs/BUILDING.md).
			cp -p "${f}" "${DEBUG_DIR}/${name}" || { fail "cannot copy ${name} to ${DEBUG_DIR}"; continue; }
			"${STRIP}" --strip-debug "${f}" || { fail "${STRIP} --strip-debug ${name} failed"; continue; }
			left="$(debug_sections "${f}")"
			if [ -n "${left}" ]; then
				fail "${name}: debug sections survived stripping: $(tr '\n' ' ' <<<"${left}")"
			fi
			;;
		macos)
			cp -p "${f}" "${DEBUG_DIR}/${name}" || { fail "cannot copy ${name} to ${DEBUG_DIR}"; continue; }
			"${STRIP}" -x "${f}" || { fail "strip -x ${name} failed"; continue; }
			# arm64 macOS refuses to map code without a valid signature.
			# Apple strip leaves the linker's ad-hoc signature invalid
			# (seen in CI for all four modules), so this branch is the
			# normal path: re-sign ad-hoc — the same kind of signature
			# the linker produced, so nothing changes for Gatekeeper or
			# the engine's library loading. The check stays conditional
			# in case a future Xcode strip re-signs by itself.
			if ! codesign --verify "${f}" 2>/dev/null; then
				echo "   ${name}: signature invalid after strip, re-signing ad-hoc"
				codesign --force --sign - "${f}" || fail "codesign ${name} failed"
				codesign --verify "${f}" || fail "${name}: still no valid signature"
			fi
			;;
	esac

	printf '   %-24s %12s %12s\n' "${name}" "${before}" "$(size_of "${f}")"
done

if [ "${FAILED}" -ne 0 ]; then
	echo "== ${PLATFORM}: strip FAILED"
	exit 1
fi
echo "== ${PLATFORM}: stripped (originals in ${DEBUG_DIR})"
