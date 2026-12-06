#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# fastdl.sh — keep the FastDL web space in sync (SFTP only).
#
# Usage:
#   scripts/ci/fastdl.sh mod  <pk3-dir> <keep-tag>...
#       Upload every vanguard_<tag>.pk3 / zzz_vanguard_modules_<tag>.pk3 in
#       <pk3-dir> to <FASTDL_PATH>/vanguard/, then delete the mod pk3s
#       there whose tag is not in <keep-tag>... (the newest N published
#       releases plus the uploaded tag, computed by .github/workflows/fastdl.yml).
#   scripts/ci/fastdl.sh maps
#       Rewrite <FASTDL_PATH>/etmain/maps.txt (sha256sum format) from the
#       map pk3s in <FASTDL_PATH>/etmain/.
#
# Environment (GitHub Actions secrets, see docs/FASTDL.md):
#   FASTDL_HOST, FASTDL_PORT (default 22), FASTDL_USER, FASTDL_SSH_KEY
#   (private key, OpenSSH format), FASTDL_PATH (web space root, absolute or
#   relative to the SFTP login directory), FASTDL_KNOWN_HOSTS (known_hosts
#   line(s) of the server; host key pinning, there is no trust-on-first-use).
#   DRY_RUN=1   connect and list (read-only), print the changes, change nothing
#   REHASH=1    maps: ignore the checksum cache and hash every map again
#
# Exit codes: 0 = done or skipped (secrets missing: a notice, not a failure,
# so forks and fresh clones stay green); 1 = error.
#
# WHY plain sftp (and not rsync or a marketplace action):
#   * a Plesk subscription user often gets a chrooted shell or SFTP only;
#     rsync needs an rsync binary and a shell on the server, sftp needs
#     neither, so this works on every SSH-capable web space;
#   * no third-party action handles our key or host; the runner's own
#     OpenSSH client is the only thing that sees the secrets.
#
# WHY these safety rules:
#   * only files matching our own naming patterns are ever deleted
#     (vanguard_v*.pk3, zzz_vanguard_modules_v*.pk3 and our temp files), so
#     a wrong FASTDL_PATH can at worst fail, never wipe someone's site;
#   * uploads go to a temp name and are renamed into place (OpenSSH's sftp
#     uses the atomic posix-rename extension), so a client never downloads
#     a half-uploaded pk3 and a game server never reads half a manifest;
#   * old mod versions are kept for N releases: a game server that has not
#     been updated yet still points its clients at its (older) pk3.

set -euo pipefail

log()  { printf 'fastdl: %s\n' "$*"; }
warn() { printf '::warning::fastdl: %s\n' "$*"; }
die()  { printf '::error::fastdl: %s\n' "$*" >&2; exit 1; }

# Name rules, shared with the egg's start script (vanguardmod/pterodactyl,
# egg/vanguard-start.sh) so the manifest never lists a name the game
# servers would refuse: plain characters, lowercase .pk3, no leading dot.
MAP_RE='^[A-Za-z0-9_+-][A-Za-z0-9_.+-]{0,63}[.]pk3$'
# Mod pk3s: our release naming (scripts/ci/backfill-macos.sh).
MOD_RE='^(vanguard_|zzz_vanguard_modules_)(v[0-9A-Za-z.+-]+)[.]pk3$'
TAG_RE='^v[0-9A-Za-z.+-]+$'

# is_stock_or_mod NAME: true for names that are not custom maps.
is_stock_or_mod() {
	case "$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]')" in
		pak[0-9]*.pk3|mp_bin*.pk3|vanguard*|zzz_vanguard*) return 0 ;;
	esac
	return 1
}

# --- secrets + ssh setup ---------------------------------------------------
check_secrets() {
	local missing=() v
	for v in FASTDL_HOST FASTDL_USER FASTDL_SSH_KEY FASTDL_PATH FASTDL_KNOWN_HOSTS; do
		[ -n "${!v:-}" ] || missing+=("$v")
	done
	if [ "${#missing[@]}" -gt 0 ]; then
		# ::notice:: and exit 0: the workflow must not fail on forks or
		# before the owner has created the secrets.
		printf '::notice::fastdl: skipped, secrets not set: %s (see docs/FASTDL.md)\n' "${missing[*]}"
		exit 0
	fi
	FASTDL_PORT="${FASTDL_PORT:-22}"
	[[ "${FASTDL_PORT}" =~ ^[0-9]{1,5}$ ]] || die "FASTDL_PORT must be a number"
	# Everything below ends up in an sftp batch file between double quotes
	# or on the ssh command line: allow plain characters only, so neither a
	# typo nor a crafted secret can inject a batch command.
	[[ "${FASTDL_PATH}" =~ ^[A-Za-z0-9._/~-]+$ ]] || die "FASTDL_PATH may only contain letters, digits and . _ / ~ -"
	[[ "${FASTDL_HOST}" =~ ^[A-Za-z0-9.:-]+$ ]] || die "FASTDL_HOST is not a plain host name or IP address"
	[[ "${FASTDL_USER}" =~ ^[A-Za-z0-9._-]+$ ]] || die "FASTDL_USER may only contain letters, digits and . _ -"
	REMOTE="${FASTDL_PATH%/}"
	# "/" alone would mean the server's root: never a web space.
	[ -n "${REMOTE}" ] || die "FASTDL_PATH must not be /"
}

setup_ssh() {
	WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/fastdl.XXXXXX")"
	trap 'rm -rf -- "${WORK:?}"' EXIT
	local key="${WORK}/id" kh="${WORK}/known_hosts"
	# umask 077: the key file must not be readable by others, or ssh refuses it.
	(
		umask 077
		# Secrets pasted from Windows may carry CRs; ssh rejects such keys.
		printf '%s\n' "${FASTDL_SSH_KEY}" | tr -d '\r' > "${key}"
		printf '%s\n' "${FASTDL_KNOWN_HOSTS}" | tr -d '\r' > "${kh}"
	)
	# BatchMode: never prompt (a passphrase-protected key fails instead of
	# hanging). StrictHostKeyChecking=yes + our own known_hosts file only:
	# a server whose host key is not pinned in FASTDL_KNOWN_HOSTS is refused.
	# No -q: it would also hide ssh's diagnostics such as "Host key
	# verification failed", the most useful line when the setup is wrong.
	SFTP=(sftp -P "${FASTDL_PORT}"
		-o BatchMode=yes
		-o StrictHostKeyChecking=yes
		-o UserKnownHostsFile="${kh}"
		-o GlobalKnownHostsFile=/dev/null
		-o IdentitiesOnly=yes
		-o IdentityFile="${key}"
		-o ConnectTimeout=20
		-o ServerAliveInterval=15
		-o ServerAliveCountMax=4)
	# Kept apart from the options: sftp wants every option (also -b)
	# before the destination.
	SFTP_DEST="${FASTDL_USER}@${FASTDL_HOST}"
}

# sftp_batch FILE: run an sftp batch (abort on the first failing command
# unless it starts with "-"). Output without sftp's echoed "sftp>" lines.
sftp_batch() {
	local rc=0
	# Output to a file first: in a pipe, grep's exit status would hide a
	# failed connection.
	"${SFTP[@]}" -b "$1" "${SFTP_DEST}" > "${WORK}/sftp.out" 2>&1 || rc=$?
	grep -v '^sftp>' "${WORK}/sftp.out" || true
	return "${rc}"
}

# remote_ls DIR: "size name" per regular file in DIR (empty if DIR does not
# exist). Parsed from "ls -ln": perms links uid gid size mon day time name.
# Names with spaces are skipped by the callers' name checks anyway.
remote_ls() {
	local b="${WORK}/ls.batch" out
	printf -- '-ls -lna "%s"\n' "$1" > "${b}"
	# On failure show sftp's own message (it names the cause, e.g. "Host
	# key verification failed"; it never contains the key).
	out="$(sftp_batch "${b}")" || { printf '%s\n' "${out}" >&2
		die "SFTP connection failed (host, port, user, key or FASTDL_KNOWN_HOSTS wrong?)"; }
	# The name is everything after the 8th field (so "Bad Name.pk3" stays
	# whole and is refused by the name checks, instead of turning into
	# "Name.pk3"); a directory prefix, if the server sends one, is cut off.
	printf '%s\n' "${out}" | awk 'NF >= 9 && substr($1, 1, 1) == "-" {
		n = $0
		for (i = 0; i < 8; i++) sub(/^[ \t]*[^ \t]+[ \t]+/, "", n)
		sub(".*/", "", n)
		print $5, $6 "-" $7 "-" $8, n }'
}

# Change staging. Every run collects its changes first and sends them in
# ONE sftp session, ordered: mkdir, all uploads (to temp names), all
# renames into place, all deletions. Renames come after every upload, so a
# failed upload leaves the live files untouched.
stage_init() {
	: > "${WORK}/st.mkdir"; : > "${WORK}/st.put"; : > "${WORK}/st.mv"; : > "${WORK}/st.rm"
}
# stage_mkdir DIR / stage_rm PATH: "-" prefix = an error is ignored (the
# folder exists already / the file is gone already).
stage_mkdir() { printf -- '-mkdir "%s"\n' "$1" >> "${WORK}/st.mkdir"; }
stage_rm()    { printf -- '-rm "%s"\n' "$1" >> "${WORK}/st.rm"; }
# stage_put LOCAL REMOTE_DIR NAME: upload as REMOTE_DIR/.NAME.tmp, then
# rename to REMOTE_DIR/NAME.
stage_put() {
	printf 'put "%s" "%s/.%s.tmp"\n' "$1" "$2" "$3" >> "${WORK}/st.put"
	printf '%s\n' "$2/.$3.tmp $2/$3" >> "${WORK}/st.mv"
}

# commit_changes WHAT: run (or, with DRY_RUN=1, print) the staged changes.
commit_changes() {
	local b="${WORK}/commit.batch" fb="${WORK}/fallback.batch" tmp dst
	if ! [ -s "${WORK}/st.put" ] && ! [ -s "${WORK}/st.rm" ]; then
		log "$1: nothing to change"
		return 0
	fi
	{
		cat "${WORK}/st.mkdir" "${WORK}/st.put"
		while read -r tmp dst; do printf 'rename "%s" "%s"\n' "${tmp}" "${dst}"; done < "${WORK}/st.mv"
		cat "${WORK}/st.rm"
	} > "${b}"
	if [ "${DRY_RUN:-0}" = 1 ]; then
		log "$1: DRY RUN, would run:"
		sed 's/^/    /' "${b}"
		return 0
	fi
	if sftp_batch "${b}" >/dev/null; then
		log "$1: done"
		return 0
	fi
	# OpenSSH's sftp renames with the posix-rename extension, which
	# replaces an existing file atomically. A server without it refuses to
	# rename onto an existing file; then delete the old file first (a
	# moment without the file instead of no update at all). The uploads
	# are not repeated: they finished before the first rename was tried.
	warn "$1: rename onto existing files refused (server without posix-rename?); retrying with delete + rename"
	{
		while read -r tmp dst; do printf -- '-rm "%s"\nrename "%s" "%s"\n' "${dst}" "${tmp}" "${dst}"; done < "${WORK}/st.mv"
		cat "${WORK}/st.rm"
	} > "${fb}"
	sftp_batch "${fb}" >/dev/null || die "$1: SFTP commands failed (see the log above)"
	log "$1: done"
}

# --- mod -------------------------------------------------------------------
cmd_mod() {
	local dir="$1"; shift
	local keep=" $* " f name size tag rsize
	[ -d "${dir}" ] || die "no such directory: ${dir}"
	compgen -G "${dir}/*.pk3" >/dev/null || die "no pk3 in ${dir}"
	local dst="${REMOTE}/vanguard"
	declare -A remote_size=()
	# Into a file first: a "die" inside a process substitution would only
	# end the subshell, not the script.
	remote_ls "${dst}" > "${WORK}/vanguard.ls"
	while read -r size _ name; do
		remote_size["${name}"]="${size}"
	done < "${WORK}/vanguard.ls"

	local uploads=0
	stage_init
	stage_mkdir "${REMOTE}"; stage_mkdir "${dst}"
	for f in "${dir}"/*.pk3; do
		[ -f "${f}" ] || continue
		name="$(basename "${f}")"
		[[ "${name}" =~ ${MOD_RE} ]] || die "not a VanguardMod release pk3: ${name}"
		keep+="${BASH_REMATCH[2]} "
		size="$(wc -c < "${f}")"
		rsize="${remote_size[${name}]:-}"
		if [ "${rsize}" = "${size}" ]; then
			log "vanguard/${name}: already on the web space (${size} bytes)"
			continue
		fi
		# Release pk3s are immutable (a backfill adds a NEW pk3 instead of
		# changing the main one), so a size difference means a broken
		# earlier upload: replace it.
		[ -z "${rsize}" ] || warn "vanguard/${name}: ${rsize} bytes on the web space, ${size} in the release; replacing"
		stage_put "${f}" "${dst}" "${name}"
		log "vanguard/${name}: upload (${size} bytes)"
		uploads=$((uploads + 1))
	done
	log "${uploads} pk3(s) to upload"

	# Prune: only our own release pk3s and leftovers of our temp names.
	if [ "$#" -eq 0 ]; then
		warn "no keep list given; old versions are NOT deleted"
	else
		for name in "${!remote_size[@]}"; do
			if [[ "${name}" =~ ^[.](vanguard_|zzz_vanguard_modules_).*[.]pk3[.]tmp$ ]]; then
				stage_rm "${dst}/${name}"
				continue
			fi
			[[ "${name}" =~ ${MOD_RE} ]] || continue
			tag="${BASH_REMATCH[2]}"
			case "${keep}" in *" ${tag} "*) continue ;; esac
			stage_rm "${dst}/${name}"
			log "vanguard/${name}: delete (not among the kept releases:${keep% })"
		done
	fi
	commit_changes "mod pk3s"
}

# --- maps ------------------------------------------------------------------
# Cache: <FASTDL_PATH>/etmain/.maps-cache, one "sha256 size mon-day-time
# name" line per map, so a run only downloads maps that are new or whose
# size or modification time changed. Without it every hourly run would
# download every map just to hash it.
cmd_maps() {
	local dst="${REMOTE}/etmain" size stamp name sha line
	declare -A cache=()
	local listing="${WORK}/etmain.ls"
	remote_ls "${dst}" > "${listing}"
	if ! [ -s "${listing}" ]; then
		log "etmain/ is empty or missing on the web space; nothing to list"
	fi

	# Old manifest and cache (absent on the first run: "-get" ignores that).
	local b="${WORK}/get.batch"
	printf -- '-get "%s/maps.txt" "%s/maps.old"\n-get "%s/.maps-cache" "%s/cache.old"\n' \
		"${dst}" "${WORK}" "${dst}" "${WORK}" > "${b}"
	sftp_batch "${b}" >/dev/null || true
	if [ -f "${WORK}/cache.old" ] && [ "${REHASH:-0}" != 1 ]; then
		while read -r sha size stamp name; do
			[ -n "${name:-}" ] && cache["${name}"]="${sha} ${size} ${stamp}"
		done < "${WORK}/cache.old"
	fi

	# Pass 1: decide which maps need hashing.
	local need="${WORK}/need.batch" dl="${WORK}/dl"
	mkdir -p "${dl}"
	: > "${need}"
	while read -r size stamp name; do
		[[ "${name}" == *.pk3 || "${name}" == *.PK3 ]] || continue
		if ! [[ "${name}" =~ ${MAP_RE} ]]; then
			warn "etmain/${name}: name not allowed (letters, digits, _ . + -, lowercase .pk3); not listed in maps.txt"
			continue
		fi
		if is_stock_or_mod "${name}"; then
			warn "etmain/${name}: stock or mod pk3, not a custom map; not listed in maps.txt"
			continue
		fi
		line="${cache[${name}]:-}"
		if [ -n "${line}" ] && [ "${line#* }" = "${size} ${stamp}" ]; then
			continue
		fi
		printf 'get "%s/%s" "%s/%s"\n' "${dst}" "${name}" "${dl}" "${name}" >> "${need}"
	done < "${listing}"
	if [ -s "${need}" ]; then
		log "downloading $(wc -l < "${need}") new or changed map(s) to hash them"
		sftp_batch "${need}" >/dev/null || die "downloading maps for hashing failed"
	fi

	# Pass 2: write the new manifest and cache, sorted by name.
	local new="${WORK}/maps.txt" newcache="${WORK}/maps-cache" count=0
	: > "${new}"; : > "${newcache}"
	while read -r size stamp name; do
		[[ "${name}" =~ ${MAP_RE} ]] || continue
		is_stock_or_mod "${name}" && continue
		if [ -f "${dl}/${name}" ]; then
			sha="$(sha256sum "${dl}/${name}" | cut -d' ' -f1)"
			log "etmain/${name}: hashed (${sha})"
		else
			sha="${cache[${name}]%% *}"
		fi
		printf '%s  %s\n' "${sha}" "${name}" >> "${new}"
		printf '%s %s %s %s\n' "${sha}" "${size}" "${stamp}" "${name}" >> "${newcache}"
		count=$((count + 1))
	done < <(LC_ALL=C sort -k3 "${listing}")

	stage_init
	stage_mkdir "${REMOTE}"; stage_mkdir "${dst}"
	if ! cmp -s "${new}" "${WORK}/maps.old" 2>/dev/null; then
		log "maps.txt: ${count} map(s), changed"
		stage_put "${new}" "${dst}" maps.txt
		if [ "${DRY_RUN:-0}" = 1 ]; then sed 's/^/    maps.txt: /' "${new}"; fi
	else
		log "maps.txt: ${count} map(s), unchanged"
	fi
	if ! cmp -s "${newcache}" "${WORK}/cache.old" 2>/dev/null; then
		stage_put "${newcache}" "${dst}" .maps-cache
	fi
	commit_changes "maps manifest"
}

# --- main ------------------------------------------------------------------
[ "$#" -ge 1 ] || die "usage: $0 mod <pk3-dir> <keep-tag>... | maps"
mode="$1"; shift
case "${mode}" in
	mod)
		[ "$#" -ge 1 ] || die "usage: $0 mod <pk3-dir> <keep-tag>..."
		for t in "${@:2}"; do
			[[ "${t}" =~ ${TAG_RE} ]] || die "invalid keep tag: ${t}"
		done
		check_secrets; setup_ssh; cmd_mod "$@" ;;
	maps)
		check_secrets; setup_ssh; cmd_maps ;;
	*) die "unknown mode: ${mode}" ;;
esac
