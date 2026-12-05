#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# fetch-manual.sh — download the pinned VanguardMod manual PDFs (English
# and German) from a
# published release of vanguardmod/docs, so the packaging job can put it
# into the server release ZIP under manual/ (the client ZIP gets none) and
# release.yml can attach it as a separate asset.
#
# Only the PDFs (owner decision): one file per language that opens
# everywhere and prints well. Both languages (since the release after
# v0.9.0, owner decision 2026-12-05: everything bilingual EN+DE): the
# docs release has vanguardmod-manual-<mv>.pdf (English) and
# vanguardmod-manual-<mv>-de.pdf (German), and both are required — a
# manual bundle with only one language counts as missing (all or
# nothing, same failure policy as below). The docs release also has a single-file HTML and a -web.zip;
# those are for hosting the manual online and are not bundled.
#
# Usage:
#   TAG=<mod tag or empty> scripts/ci/fetch-manual.sh <out-dir>
#
#   <out-dir>   created if missing; receives exactly
#               vanguardmod-manual-<mv>.pdf and
#               vanguardmod-manual-<mv>-de.pdf (original asset names,
#               <mv> = the pinned manual tag) or nothing at all.
#
# Environment:
#   TAG                  the mod release tag being built (vX.Y.Z,
#                        vX.Y.Z-rcN) or empty for PR/main CI runs.
#   GH_TOKEN             token for `gh` (CI: github.token; the docs repo
#                        is public, so read access to public repos is
#                        all it needs).
#   VG_MANUAL_VERSION_FILE  default docs/MANUAL_VERSION
#   VG_MANUAL_REPO       default vanguardmod/docs
#   GITHUB_OUTPUT        if set, `manual=<mv>` (or `manual=` when no
#                        manual was fetched) is appended there; it is
#                        always printed on stdout too.
#
# WHY pinned (docs/MANUAL_VERSION) and not "latest": reproducible builds.
# Re-running the same tag packs the same manual, and a manual written for
# a newer mod can never slip into an older mod's download.
#
# Failure policy (decided for the bundled-manual change):
#   * final tag (vX.Y.Z, no "-"):  anything wrong — manual release not
#     published, asset missing, empty file, PDF without %PDF magic —
#     FAILS the job. A final release is what players download; shipping
#     it without (or with a broken) manual must be a deliberate bump of
#     docs/MANUAL_VERSION, not an accident.
#   * rc tag (contains "-") and PR/main CI (empty TAG): the same problems
#     only WARN and the ZIPs are built without manual/. Release
#     candidates are cut while the matching manual is still being
#     written, and a docs-repo hiccup must not block every PR.
#   * a malformed docs/MANUAL_VERSION always fails: that is a bug in
#     this repo and should be caught by the PR that introduces it.
#
# Exit status: 0 = manual fetched, or skipped with a warning (see
# policy); 1 = failure; 2 = usage error.

set -euo pipefail

if [ $# -ne 1 ]; then
	echo "usage: TAG=<tag> $0 <out-dir>" >&2
	exit 2
fi
OUT="$1"
TAG="${TAG:-}"
VERSION_FILE="${VG_MANUAL_VERSION_FILE:-docs/MANUAL_VERSION}"
REPO="${VG_MANUAL_REPO:-vanguardmod/docs}"

# emit <value> — publish the result for later workflow steps.
emit() {
	echo "manual=$1"
	if [ -n "${GITHUB_OUTPUT:-}" ]; then
		echo "manual=$1" >>"${GITHUB_OUTPUT}"
	fi
}

# First line that is neither blank nor a comment = the pinned tag.
if [ ! -f "${VERSION_FILE}" ]; then
	echo "::error::${VERSION_FILE} not found (it pins the manual release bundled into the ZIPs)"
	exit 1
fi
# (`|| true`: an all-comment file must reach the format check below
# instead of silently killing the script via set -e/pipefail.)
MV="$(grep -Ev '^[[:space:]]*(#|$)' "${VERSION_FILE}" | head -n1 | tr -d '[:space:]' || true)"
if ! [[ "${MV}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$ ]]; then
	echo "::error::${VERSION_FILE}: '${MV}' is not a manual tag like v0.5.0"
	exit 1
fi

# Decide how strict to be (see "Failure policy" above).
if [ -n "${TAG}" ] && [[ "${TAG}" != *-* ]]; then
	STRICT=1
	WHAT="final release ${TAG}"
else
	STRICT=0
	WHAT="${TAG:-CI run (no tag)}"
fi

# problem <message> — fail (final tag) or warn and ship without manual.
problem() {
	rm -rf "${OUT}"
	if [ "${STRICT}" -eq 1 ]; then
		echo "::error::manual ${MV} for ${WHAT}: $1 — publish manual ${MV} (${REPO}) first or bump docs/MANUAL_VERSION"
		exit 1
	fi
	echo "::warning::manual ${MV}: $1 — ${WHAT} is packaged WITHOUT manual/ (allowed for pre-releases and CI only)"
	emit ""
	exit 0
}

# English + German PDF (see header). Both are checked the same way.
PDFS=("vanguardmod-manual-${MV}.pdf" "vanguardmod-manual-${MV}-de.pdf")

if ! gh release view "${MV}" -R "${REPO}" --json tagName >/dev/null 2>&1; then
	problem "release ${MV} not found in ${REPO} (not published yet?)"
fi

rm -rf "${OUT}"
mkdir -p "${OUT}"
for PDF in "${PDFS[@]}"; do
	if ! gh release download "${MV}" -R "${REPO}" -D "${OUT}" -p "${PDF}" --clobber; then
		problem "download of ${PDF} failed"
	fi
	[ -s "${OUT}/${PDF}" ] || problem "${PDF} missing or empty in release ${MV}"
	[ "$(head -c 4 "${OUT}/${PDF}")" = "%PDF" ] || problem "${PDF} does not start with %PDF"
done

ls -l "${OUT}"
emit "${MV}"
