#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# mod-platforms.sh — single source of truth for "which platforms does a
# VanguardMod release ship, and what are the module files called there".
#
# Sourced (not executed) by scripts/ci/verify-mod-libs.sh and
# scripts/ci/verify-release-layout.sh, and indirectly by the
# build-all.yml workflow. Keep this file, the matrix in
# .github/workflows/build-all.yml and the platform table in
# docs/BUILDING.md in sync: adding a platform means touching all three.
#
# WHY these exact names: the engine does not scan the mod directory, it
# asks for exactly one file name per module, built by Sys_GetDLLName()
# in src/qcommon/qcommon.h:
#
#   Windows : x "_mp_" ARCH_STRING DLL_EXT   -> cgame_mp_x64.dll
#   macOS   : x DLL_EXT                      -> cgame_mac  (no arch, no ext)
#   other   : x ".mp." ARCH_STRING DLL_EXT   -> cgame.mp.x86_64.so
#
# with ARCH_STRING / DLL_EXT from src/qcommon/q_platform.h
# (Linux: __i386__ "i386", __x86_64__ "x86_64", __aarch64__ "aarch64",
# __arm__ "arm"; Windows: _WIN64 "x64", _WIN32 "x86"; macOS DLL_EXT
# "_mac"). A module with any other name is simply never loaded, so the
# CI checks the names, not just "some .so exists".

# Every platform a COMPLETE release carries, in a stable order (used for
# the "is anything missing" check in the packaging job and for log
# output). Which of them may be missing temporarily: VG_OPTIONAL_PLATFORMS
# below.
#
# Deliberately NOT listed (see docs/BUILDING.md "Platform matrix"):
#   windows-arm64 — q_platform.h maps every _WIN64 target to
#     ARCH_STRING "x64", so an ARM64 engine would ask for
#     cgame_mp_x64.dll (name clash with x86_64), and ET: Legacy ships no
#     Windows ARM64 engine anyway. Windows-on-ARM runs the x64 engine
#     under emulation, which loads our x64 DLLs.
#   android — ET: Legacy's Android client loads
#     libcgame.mp.android.arm64-v8a.so; not built yet (needs the NDK),
#     tracked as an open item.
#   *BSD — no official ET: Legacy builds.
# shellcheck disable=SC2034  # used by the scripts that source this file
VG_PLATFORMS=(
	linux-x86_64
	linux-i386
	linux-aarch64
	linux-armv7
	windows-x64
	windows-x86
	macos
)

# Platforms a release may ship WITHOUT (subset of VG_PLATFORMS).
#
# macos only: GitHub-hosted macOS runners can sit in the queue until the
# job is cancelled (it cost the v0.8.0 tag run its release), so macOS is
# built by the separate, non-blocking .github/workflows/build-macos.yml
# and packaging goes ahead without it after a bounded wait. Every other
# platform stays REQUIRED: the verification scripts reject a pk3/ZIP that
# lacks one of them, and only the platforms listed here can be skipped
# (VG_SKIP_PLATFORMS in verify-release-layout.sh). A release without
# macOS is completed later by scripts/ci/backfill-macos.sh.
# shellcheck disable=SC2034  # used by the scripts that source this file
VG_OPTIONAL_PLATFORMS=(
	macos
)

# vg_is_optional <platform>
# Exit 0 if <platform> is listed in VG_OPTIONAL_PLATFORMS.
vg_is_optional() {
	local p
	for p in "${VG_OPTIONAL_PLATFORMS[@]}"; do
		[ "${p}" = "$1" ] && return 0
	done
	return 1
}

# vg_mod_file <platform> <module>
# Print the file name the engine looks for, for module
# cgame|ui|qagame|tvgame on <platform>. Returns 1 for an unknown platform.
vg_mod_file() {
	local platform="$1" module="$2"
	case "${platform}" in
		linux-x86_64)  echo "${module}.mp.x86_64.so" ;;
		linux-i386)    echo "${module}.mp.i386.so" ;;
		linux-aarch64) echo "${module}.mp.aarch64.so" ;;
		# "arm", not "armv7"/"armv7l": q_platform.h uses ARCH_STRING "arm"
		# for every 32-bit __arm__ Linux build (cmake/ETLPlatform.cmake
		# carries a matching VANGUARDMOD patch).
		linux-armv7)   echo "${module}.mp.arm.so" ;;
		windows-x64)   echo "${module}_mp_x64.dll" ;;
		windows-x86)   echo "${module}_mp_x86.dll" ;;
		# One universal (x86_64 + arm64) Mach-O, extension-less. See
		# Sys_TryLibraryLoad() in src/sys/sys_main.c, case 2
		# "extension-less dylib".
		macos)         echo "${module}_mac" ;;
		*) return 1 ;;
	esac
}

# vg_file_regex <platform>
# Extended regex that `file -b <module>` must match. Kept loose on the
# wording that differs between libmagic versions (e.g. "Intel 80386" vs
# "Intel i386", "PE32+ executable (DLL)" vs "PE32+ executable for MS
# Windows ... (DLL)"), strict on bitness + instruction set, which is
# the thing that actually goes wrong (a wrong toolchain still produces
# a correctly *named* file).
vg_file_regex() {
	case "$1" in
		linux-x86_64)  echo '^ELF 64-bit LSB shared object, x86-64' ;;
		linux-i386)    echo '^ELF 32-bit LSB shared object, Intel (80386|i386)' ;;
		linux-aarch64) echo '^ELF 64-bit LSB shared object, ARM aarch64' ;;
		linux-armv7)   echo '^ELF 32-bit LSB shared object, ARM, EABI5' ;;
		windows-x64)   echo '^PE32\+ executable.*\(DLL\).*x86-64' ;;
		windows-x86)   echo '^PE32 executable.*\(DLL\).*Intel (80386|i386)' ;;
		macos)         echo '^Mach-O universal binary with 2 architectures' ;;
		*) return 1 ;;
	esac
}

# vg_has_omnibot <platform>
# Exit 0 if the release builds qagame with FEATURE_OMNIBOT on this
# platform. The criterion is "does the Omni-bot runtime tarball
# (mirror.etlegacy.com/omnibot/omnibot-linux-latest.tar.gz) contain a
# bot library this qagame can dlopen" — see Omnibot_LoadLibrary() in
# vendor/Omnibot/Common/BotLoadLibrary.cpp for the names it tries:
#   omnibot_et.so (i386), omnibot_et.x86_64.so, omnibot_et.aarch64.so,
#   omnibot_et.dll, omnibot_et_x64.dll, omnibot_et_mac.so (universal).
# There is no 32-bit ARM bot library, so armv7 is built without it
# (otherwise qagame would try to dlopen the i386 omnibot_et.so).
vg_has_omnibot() {
	case "$1" in
		linux-armv7) return 1 ;;
		*) return 0 ;;
	esac
}
