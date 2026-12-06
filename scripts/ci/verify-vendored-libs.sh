#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# verify-vendored-libs.sh — prove that vendor/sqlite3/ and vendor/lua/
# are byte-identical to the official upstream release archives.
#
# Usage:
#   scripts/ci/verify-vendored-libs.sh [download-dir]
#
# Why: since v0.15.0 both libraries are compiled into qagame (and Lua
# into tvgame) of every release (cmake/VanguardBundledLibs.cmake). They
# are committed to the repository instead of being downloaded at build
# time, so release builds never depend on sqlite.org / lua.org being
# reachable. This script is the other half of that deal: it downloads
# the pinned archives, checks them against the checksums the projects
# publish, and compares every vendored file with the archive. Any local
# edit, a partial update or a swapped archive fails the check.
#
# Pinned releases (update ALL of: this table, vendor/*/LICENSE*, NOTICE,
# ACKNOWLEDGEMENTS.md, docs/BUILDING.md, the version strings in
# cmake/VanguardBundledLibs.cmake):
#
#   SQLite 3.54.1 amalgamation
#     https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip
#     SHA3-256 92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30
#       (the hash sqlite.org publishes on its download page)
#     SHA-256  0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9
#     vendored: sqlite3.c sqlite3.h sqlite3ext.h (shell.c left out)
#
#   Lua 5.4.9
#     https://www.lua.org/ftp/lua-5.4.9.tar.gz
#     SHA-256  2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6
#       (the hash lua.org publishes on https://www.lua.org/ftp/)
#     vendored: src/*.c src/*.h src/lua.hpp, without the stand-alone
#     programs src/lua.c and src/luac.c and without src/Makefile
#
# Exit status: 0 = identical, 1 = mismatch, 2 = download/tool problem.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="${1:-$(mktemp -d)}"
mkdir -p "${WORK}"

SQLITE_URL="https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip"
SQLITE_SHA256="0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9"
SQLITE_DIR="sqlite-amalgamation-3540100"
LUA_URL="https://www.lua.org/ftp/lua-5.4.9.tar.gz"
LUA_SHA256="2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6"
LUA_DIR="lua-5.4.9"

FAILED=0
fail() {
	echo "::error::verify-vendored-libs: $*"
	FAILED=1
}

fetch() { # <url> <file> <sha256>
	local url="$1" file="$2" want="$3" got
	if [ ! -f "${WORK}/${file}" ]; then
		curl -fsSL --retry 3 -o "${WORK}/${file}" "${url}" || {
			echo "::error::download failed: ${url}"
			exit 2
		}
	fi
	got="$(sha256sum "${WORK}/${file}" | awk '{print $1}')"
	if [ "${got}" != "${want}" ]; then
		echo "::error::${file}: SHA-256 ${got}, expected ${want}"
		exit 1
	fi
	echo "ok  ${file} (SHA-256 matches the pinned value)"
}

fetch "${SQLITE_URL}" sqlite.zip "${SQLITE_SHA256}"
fetch "${LUA_URL}" lua.tar.gz "${LUA_SHA256}"

rm -rf "${WORK}/x" && mkdir -p "${WORK}/x"
(cd "${WORK}/x" && unzip -q ../sqlite.zip && tar xzf ../lua.tar.gz)

# SQLite: exactly the three amalgamation files.
for f in sqlite3.c sqlite3.h sqlite3ext.h; do
	cmp -s "${ROOT}/vendor/sqlite3/${f}" "${WORK}/x/${SQLITE_DIR}/${f}" ||
		fail "vendor/sqlite3/${f} differs from ${SQLITE_DIR}/${f}"
done
extra="$(cd "${ROOT}/vendor/sqlite3" && ls | grep -vx 'sqlite3.c\|sqlite3.h\|sqlite3ext.h\|LICENSE.md' || true)"
[ -z "${extra}" ] || fail "unexpected files in vendor/sqlite3: ${extra}"

# Lua: the vendored file list must be the release's src/ minus the
# programs and the Makefile, and every file identical.
want_list="$(cd "${WORK}/x/${LUA_DIR}/src" && ls | grep -vx 'lua.c\|luac.c\|Makefile' | sort)"
have_list="$(cd "${ROOT}/vendor/lua/src" && ls | sort)"
[ "${want_list}" = "${have_list}" ] || fail "vendor/lua/src file list differs from ${LUA_DIR}/src (minus lua.c, luac.c, Makefile)"
for f in ${have_list}; do
	cmp -s "${ROOT}/vendor/lua/src/${f}" "${WORK}/x/${LUA_DIR}/src/${f}" ||
		fail "vendor/lua/src/${f} differs from ${LUA_DIR}/src/${f}"
done

if [ "${FAILED}" -ne 0 ]; then
	exit 1
fi
echo "vendored SQLite 3.54.1 and Lua 5.4.9 are byte-identical to the upstream releases"
