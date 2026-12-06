#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# tests/pk3name/run_tests.sh - the mod pk3 naming of v0.15.1+.
#
# Checks that
#   1. scripts/ci/pk3-name.sh (CI, release tooling) and
#      cmake/VanguardPk3Name.cmake (the build) give the same names;
#   2. the padding round-trips (tag -> token -> tag);
#   3. with the ENGINE's own pk3 order, the newest release wins: the
#      names are sorted with FS_PathCmp compiled straight out of
#      src/qcommon/files.c (the comparator FS_AddGameDirectory's qsort
#      uses; the pk3 added last is searched first), next to every pk3
#      name ever published. This is the bug the padding fixes: with plain
#      numbers "vanguard_v0.8.0.pk3" sorted after "vanguard_v0.15.0.pk3"
#      and a stale v0.8.0 download shadowed every newer release.
#   4. numbers above 999 are refused (they would need a 4th digit).
#
# Needs bash, cmake and a C compiler; no network, a few seconds.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/ci/pk3-name.sh
. "${ROOT}/scripts/ci/pk3-name.sh"
T="$(mktemp -d)"
trap 'rm -rf "${T}"' EXIT

PASS=0
FAIL=0
ok()  { PASS=$((PASS + 1)); echo "  [ok]   $*"; }
bad() { FAIL=$((FAIL + 1)); echo "  [FAIL] $*"; }
eq()  { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got '$2', want '$3'"; fi; }

echo "== 1. shell and cmake agree, expected tokens"
while read -r v want; do
	got="$(vg_pk3_token "${v}")"
	eq "sh   ${v}" "${got}" "${want}"
	got="$(cmake -DVG_PK3_TEST_VERSION="${v}" -P "${ROOT}/cmake/VanguardPk3Name.cmake" 2>&1)"
	eq "cmake ${v}" "${got}" "${want}"
done <<'TABLE'
v0.15.1 v000.015.001
v0.16.0-rc1 v000.016.000-rc1
v0.7.2.3 v000.007.002.003
v0.15.0-3-gabc1234 v000.015.000-3-gabc1234
v0.15.0_dirty v000.015.000_dirty
v1.0.0 v001.000.000
v0.100.12 v000.100.012
v010.1.0 v010.001.000
2.83-dirty 2.83-dirty
TABLE
eq "main name"    "$(vg_pk3_main v0.15.1)"    "vanguard_v000.015.001.pk3"
eq "modules name" "$(vg_pk3_modules v0.15.1)" "zzz_vanguard_modules_v000.015.001.pk3"
eq "legacy name"  "$(vg_pk3_legacy v0.15.0)"  "vanguard_v0.15.0.pk3"
eq "CLI main"     "$("${ROOT}/scripts/ci/pk3-name.sh" main v0.15.1)" "vanguard_v000.015.001.pk3"

echo "== 2. round trip"
for v in v0.15.1 v0.16.0-rc1 v0.7.2.3 v1.2.3 v0.15.0_dirty v0.8.0; do
	eq "tag(token(${v}))" "$(vg_pk3_tag "$(vg_pk3_token "${v}")")" "${v}"
done
eq "tag of an old unpadded name is unchanged" "$(vg_pk3_tag v0.9.0)" "v0.9.0"

echo "== 3. engine pk3 order (FS_PathCmp from src/qcommon/files.c)"
# Cut the real comparator out of the engine source so the test follows
# any upstream change to it.
awk '/^int FS_PathCmp\(const char \*s1, const char \*s2\)/{f=1} f{print} f&&/^}/{exit}' \
	"${ROOT}/src/qcommon/files.c" > "${T}/pathcmp.inc"
if ! grep -q 'return 0;' "${T}/pathcmp.inc"; then
	bad "could not extract FS_PathCmp from src/qcommon/files.c"
else
	cat > "${T}/order.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pathcmp.inc"
static int paksort(const void *a, const void *b) { return FS_PathCmp(*(char *const *)a, *(char *const *)b); }
int main(void)
{
	static char buf[512][128];
	char *p[512];
	int n = 0, i;
	while (n < 512 && fgets(buf[n], sizeof(buf[n]), stdin)) { buf[n][strcspn(buf[n], "\n")] = 0; p[n] = buf[n]; n++; }
	qsort(p, n, sizeof(p[0]), paksort); /* same call as FS_AddGameDirectory */
	for (i = 0; i < n; i++) puts(p[i]);
	return 0;
}
C
	cc -std=c99 -I"${T}" -o "${T}/order" "${T}/order.c"
	order() { "${T}/order"; }

	# Every main pk3 name published up to v0.15.0 (plain numbers).
	OLD="$(printf 'vanguard_%s.pk3\n' v0.4.3 v0.4.4 v0.5.0 v0.5.1 v0.5.2 v0.5.2-rc2 v0.5.2-rc3 \
		v0.5.2.1 v0.5.2.2 v0.5.2.3 v0.5.2.4 v0.6.0 v0.6.1 v0.6.2 v0.7.0 v0.7.0.1 v0.7.1 \
		v0.7.1.1 v0.7.2 v0.7.2.1 v0.7.2.2 v0.7.2.3 v0.7.4 v0.8.0 v0.8.0-rc1 v0.8.1 v0.9.0 \
		v0.9.0-rc1 v0.9.0-rc2 v0.10.0 v0.11.0 v0.11.1 v0.12.0 v0.13.0 v0.13.1 v0.14.0 v0.15.0)"

	# The bug, reproduced: among the old names v0.9.0 wins, not v0.15.0.
	eq "old naming: last loaded (= wins) is NOT the newest" "$(order <<<"${OLD}" | tail -n1)" "vanguard_v0.9.0.pk3"

	# New releases in version order; each must win against all old names
	# and all earlier new ones.
	NEW_IN_ORDER="v0.15.1 v0.16.0-rc1 v0.16.0-rc2 v0.16.0 v0.16.1 v0.99.0 v0.100.0 v1.0.0 v1.9.0 v1.10.0"
	have="${OLD}"
	for v in ${NEW_IN_ORDER}; do
		have+=$'\n'"$(vg_pk3_main "${v}")"
		eq "after adding ${v}: it is loaded last (wins)" "$(order <<<"${have}" | tail -n1)" "$(vg_pk3_main "${v}")"
	done
	# Whole new block sorted = version order.
	want="$(for v in ${NEW_IN_ORDER}; do vg_pk3_main "${v}"; done)"
	got="$(for v in ${NEW_IN_ORDER}; do vg_pk3_main "${v}"; done | sort -R | order)"
	eq "new names sort in version order" "${got}" "${want}"
	# Case-insensitive like the engine: an upper-case download name
	# (some Windows tools) does not change the order.
	eq "case does not matter" "$(printf '%s\n' VANGUARD_V000.015.001.PK3 vanguard_v0.9.0.pk3 | order | tail -n1)" "VANGUARD_V000.015.001.PK3"
	# The macOS backfill pk3 still sorts right after its own main pk3.
	eq "modules pk3 after its main pk3" \
		"$(printf '%s\n' "$(vg_pk3_modules v0.16.0)" "$(vg_pk3_main v0.16.0)" | order | tail -n1)" "$(vg_pk3_modules v0.16.0)"
fi

echo "== 4. limits"
if vg_pk3_token v0.1000.0 >/dev/null 2>&1; then bad "sh accepted 1000"; else ok "sh refuses 1000"; fi
if cmake -DVG_PK3_TEST_VERSION=v0.1000.0 -P "${ROOT}/cmake/VanguardPk3Name.cmake" >/dev/null 2>&1; then
	bad "cmake accepted 1000"
else
	ok "cmake refuses 1000"
fi

echo
echo "pk3name tests: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
