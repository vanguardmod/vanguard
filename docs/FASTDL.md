# FastDL upload (maintainers)

[Deutsch](FASTDL.de.md)

How the project keeps its FastDL web space (`https://dl.vanguardmod.com`)
in sync. For server admins, FastDL itself is explained in the manual
(chapter "Installation", section "FastDL") and in the
[Pterodactyl egg README](https://github.com/vanguardmod/pterodactyl#fastdl-fast-downloads).

## What runs where

| Workflow | Trigger | Does |
|---|---|---|
| `.github/workflows/fastdl.yml` (`fastdl`) | release **published**; called by `release.yml` after the macOS backfill; **Run workflow** with `tag` (+ `dry_run`) | uploads `vanguard_<tag>.pk3` (and `zzz_vanguard_modules_<tag>.pk3`) from the release's client ZIP to `<FASTDL_PATH>/vanguard/`; deletes mod pk3s of releases older than the newest `FASTDL_KEEP` |
| `.github/workflows/fastdl-maps.yml` (`fastdl-maps`) | hourly (minute 23); **Run workflow** (+ `dry_run`, `rehash`) | rewrites `<FASTDL_PATH>/etmain/maps.txt` from the map pk3s in `etmain/` |

Both call [`scripts/ci/fastdl.sh`](../scripts/ci/fastdl.sh), which only
uses the runner's OpenSSH `sftp` (no rsync, no third-party action, no
shell needed on the web space).

Web space layout (ETLegacy requests `<sv_wwwBaseURL>/<folder>/<file>`):

```
<FASTDL_PATH>/vanguard/vanguard_v0.14.0.pk3          mod (workflow)
<FASTDL_PATH>/vanguard/zzz_vanguard_modules_v0.14.0.pk3
<FASTDL_PATH>/etmain/<map>.pk3                       custom maps (owner uploads)
<FASTDL_PATH>/etmain/maps.txt                        manifest (workflow)
<FASTDL_PATH>/etmain/.maps-cache                     checksum cache (workflow)
```

## Why these choices

- **`release: published`, not `created`**: `release.yml` creates a
  *draft*; the owner publishes it. Drafts must not reach players, and a
  release created with `GITHUB_TOKEN` would not trigger other workflows
  anyway. The macOS backfill (`complete` job) adds a pk3 later, so
  `release.yml` calls `fastdl.yml` once more after it (a draft is skipped
  with a notice).
- **Keep N versions** (repository variable `FASTDL_KEEP`, default `3`,
  counted by publish date, pre-releases included): game servers update at
  their next restart (egg `AUTO_UPDATE`) or reinstall, not all at once. A
  server still on the previous version sends its players to the previous
  pk3, which must still be there.
- **Delete only our own names**: `vanguard_v*.pk3`,
  `zzz_vanguard_modules_v*.pk3` and our temp files in `vanguard/`. A wrong
  `FASTDL_PATH` can fail, never wipe a site.
- **Atomic replace**: upload to `.<name>.tmp`, then `rename` (OpenSSH uses
  the posix-rename extension, which replaces atomically; without it the
  script falls back to delete + rename and warns).
- **Host key pinning**: `StrictHostKeyChecking=yes` with only
  `FASTDL_KNOWN_HOSTS` as known hosts; there is no trust on first use.
- **Missing secrets = notice, exit 0**, so forks and clones stay green.

## Secrets and variable (owner)

Repository **Settings → Secrets and variables → Actions**:

| Secret | Value |
|---|---|
| `FASTDL_HOST` | SSH host name of the web space |
| `FASTDL_PORT` | SSH port (optional, default `22`) |
| `FASTDL_USER` | SFTP user restricted to the web space |
| `FASTDL_SSH_KEY` | private key of a deploy keypair made only for this (OpenSSH format, no passphrase) |
| `FASTDL_PATH` | web space root, absolute or relative to the SFTP login folder (e.g. `dl.vanguardmod.com`) |
| `FASTDL_KNOWN_HOSTS` | the server's host key line(s), from `ssh-keyscan -p <port> <host>`; compare the fingerprint (`ssh-keygen -lf`) with the one the hosting panel or provider shows |

Variable (optional): `FASTDL_KEEP` = number of releases to keep (1-99).

Never put any of these values into the repository, an issue or a log.

## Test plan

1. **Local / CI unit test** (CI job `fastdl` in `ci.yml`):
   `tests/fastdl/run_tests.sh` starts a real OpenSSH `sshd` as the current
   user on 127.0.0.1 and covers: missing secrets (notice, exit 0), invalid
   `FASTDL_PATH`, wrong host key (refused), dry run (no change), upload +
   prune (foreign files kept, temp leftovers removed), re-run (no change),
   broken remote copy replaced, maps manifest first run / cached re-run /
   changed + removed + added map, `sha256sum -c` on the result.
2. **Lint**: `shellcheck -S warning scripts/ci/fastdl.sh tests/fastdl/run_tests.sh`;
   `actionlint .github/workflows/fastdl*.yml .github/workflows/release.yml`
   when actionlint is installed.
3. **Dry run against the real web space** (after the secrets exist):
   Actions → `fastdl` → Run workflow, `tag` = the latest release,
   `dry_run` on. The log shows the folder listing and the planned `put` /
   `rm` lines; nothing changes. Then Actions → `fastdl-maps` → Run
   workflow with `dry_run` on: the log prints the new `maps.txt`.
4. **Real run**: the same two without `dry_run`. Check in a browser:
   `https://dl.vanguardmod.com/vanguard/vanguard_<tag>.pk3` downloads and
   `https://dl.vanguardmod.com/etmain/maps.txt` lists the maps.
5. **End to end**: a game server with `FASTDL_URL` set; a client without
   the pk3 connects and the server console shows
   `Redirecting client '…' to https://dl.vanguardmod.com/vanguard/…`.

## Troubleshooting

| Log | Cause |
|---|---|
| `skipped, secrets not set: …` | the named secrets are missing |
| `Host key verification failed` | `FASTDL_KNOWN_HOSTS` does not match the server (or uses the wrong port format: non-22 ports need `[host]:port`, which `ssh-keyscan -p` writes) |
| `Permission denied (publickey)` | public key not in the user's `authorized_keys`, or the key has a passphrase |
| `… still a draft - nothing uploaded` | expected for the backfill call before the release is published |
| `etmain/<name>: name not allowed` | rename the map: letters, digits, `_ . + -`, lowercase `.pk3` |
