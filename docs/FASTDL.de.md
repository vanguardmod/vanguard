# FastDL-Upload (Maintainer)

[English](FASTDL.md)

Wie das Projekt seinen FastDL-Webspace (`https://dl.vanguardmod.com`)
aktuell hält. Für Server-Admins erklärt das Handbuch FastDL selbst
(Kapitel "Installation", Abschnitt "FastDL"), ebenso das
[README des Pterodactyl-Eggs](https://github.com/vanguardmod/pterodactyl/blob/main/README.de.md#fastdl-schnelle-downloads).

## Was wo läuft

| Workflow | Auslöser | Macht |
|---|---|---|
| `.github/workflows/fastdl.yml` (`fastdl`) | Release **veröffentlicht**; von `release.yml` nach dem macOS-Backfill aufgerufen; **Run workflow** mit `tag` (+ `dry_run`) | lädt `vanguard_<tag>.pk3` (und `zzz_vanguard_modules_<tag>.pk3`) aus dem Client-ZIP des Releases nach `<FASTDL_PATH>/vanguard/`; löscht Mod-pk3s von Releases, die älter sind als die neuesten `FASTDL_KEEP` |
| `.github/workflows/fastdl-maps.yml` (`fastdl-maps`) | stündlich (Minute 23); **Run workflow** (+ `dry_run`, `rehash`) | schreibt `<FASTDL_PATH>/etmain/maps.txt` aus den Map-pk3s in `etmain/` neu |

Beide rufen [`scripts/ci/fastdl.sh`](../scripts/ci/fastdl.sh) auf, das
nur das OpenSSH-`sftp` des Runners nutzt (kein rsync, keine Fremd-Action,
keine Shell auf dem Webspace nötig).

Aufbau des Webspace (ETLegacy fragt `<sv_wwwBaseURL>/<Ordner>/<Datei>` an):

```
<FASTDL_PATH>/vanguard/vanguard_v0.15.0.pk3          Mod (Workflow)
<FASTDL_PATH>/vanguard/zzz_vanguard_modules_v0.15.0.pk3
<FASTDL_PATH>/etmain/<map>.pk3                       eigene Maps (lädt der Owner hoch)
<FASTDL_PATH>/etmain/maps.txt                        Manifest (Workflow)
<FASTDL_PATH>/etmain/.maps-cache                     Prüfsummen-Cache (Workflow)
```

## Warum so

- **`release: published`, nicht `created`**: `release.yml` legt einen
  *Entwurf* an; der Owner veröffentlicht ihn. Entwürfe dürfen keine
  Spieler erreichen, und ein mit `GITHUB_TOKEN` angelegtes Release würde
  ohnehin keine anderen Workflows auslösen. Der macOS-Backfill (Job
  `complete`) fügt später ein pk3 hinzu, deshalb ruft `release.yml`
  danach `fastdl.yml` noch einmal auf (ein Entwurf wird mit Hinweis
  übersprungen).
- **N Versionen behalten** (Repository-Variable `FASTDL_KEEP`, Standard
  `3`, nach Veröffentlichungsdatum, Pre-Releases zählen mit): Gameserver
  aktualisieren beim nächsten Neustart (Egg `AUTO_UPDATE`) oder bei einer
  Neuinstallation, nicht alle gleichzeitig. Ein Server auf der vorherigen
  Version schickt seine Spieler zum vorherigen pk3, das noch da sein muss.
- **Nur eigene Namen löschen**: `vanguard_v*.pk3`,
  `zzz_vanguard_modules_v*.pk3` und unsere Temp-Dateien in `vanguard/`.
  Ein falscher `FASTDL_PATH` kann fehlschlagen, aber nie eine Website
  leeren.
- **Atomares Ersetzen**: Upload nach `.<name>.tmp`, dann `rename` (OpenSSH
  nutzt die posix-rename-Erweiterung, die atomar ersetzt; ohne sie fällt
  das Skript auf Löschen + Umbenennen zurück und warnt).
- **Host-Key-Pinning**: `StrictHostKeyChecking=yes` mit ausschließlich
  `FASTDL_KNOWN_HOSTS` als bekannten Hosts; kein Vertrauen beim ersten
  Kontakt.
- **Fehlende Secrets = Hinweis, Exit 0**, damit Forks und Klone grün
  bleiben.

## Secrets und Variable (Owner)

Repository **Settings → Secrets and variables → Actions**:

| Secret | Wert |
|---|---|
| `FASTDL_HOST` | SSH-Hostname des Webspace |
| `FASTDL_PORT` | SSH-Port (optional, Standard `22`) |
| `FASTDL_USER` | SFTP-Benutzer, beschränkt auf den Webspace |
| `FASTDL_SSH_KEY` | privater Schlüssel eines nur dafür erzeugten Deploy-Schlüsselpaars (OpenSSH-Format, ohne Passphrase) |
| `FASTDL_PATH` | Wurzel des Webspace, absolut oder relativ zum SFTP-Login-Ordner (z. B. `dl.vanguardmod.com`) |
| `FASTDL_KNOWN_HOSTS` | Host-Key-Zeile(n) des Servers, aus `ssh-keyscan -p <port> <host>`; den Fingerprint (`ssh-keygen -lf`) mit dem vergleichen, den Hosting-Panel oder Provider anzeigen |

Variable (optional): `FASTDL_KEEP` = Anzahl der behaltenen Releases (1-99).

Keinen dieser Werte je ins Repository, in ein Issue oder ein Log schreiben.

## Testplan

1. **Lokaler / CI-Unit-Test** (CI-Job `fastdl` in `ci.yml`):
   `tests/fastdl/run_tests.sh` startet ein echtes OpenSSH-`sshd` als
   aktueller Benutzer auf 127.0.0.1 und prüft: fehlende Secrets (Hinweis,
   Exit 0), ungültiger `FASTDL_PATH`, falscher Host-Key (abgelehnt),
   Dry-Run (keine Änderung), Upload + Aufräumen (fremde Dateien bleiben,
   Temp-Reste verschwinden), erneuter Lauf (keine Änderung), defekte
   Kopie auf dem Server ersetzt, Map-Manifest erster Lauf / Lauf aus dem
   Cache / geänderte + entfernte + neue Map, `sha256sum -c` auf das
   Ergebnis.
2. **Lint**: `shellcheck -S warning scripts/ci/fastdl.sh tests/fastdl/run_tests.sh`;
   `actionlint .github/workflows/fastdl*.yml .github/workflows/release.yml`,
   wenn actionlint installiert ist.
3. **Dry-Run gegen den echten Webspace** (sobald die Secrets existieren):
   Actions → `fastdl` → Run workflow, `tag` = neuestes Release, `dry_run`
   an. Das Log zeigt die Ordnerliste und die geplanten `put`-/`rm`-Zeilen;
   nichts ändert sich. Dann Actions → `fastdl-maps` → Run workflow mit
   `dry_run` an: das Log zeigt die neue `maps.txt`.
4. **Echter Lauf**: dieselben beiden ohne `dry_run`. Im Browser prüfen:
   `https://dl.vanguardmod.com/vanguard/vanguard_<tag>.pk3` lädt herunter,
   `https://dl.vanguardmod.com/etmain/maps.txt` listet die Maps.
5. **Ende zu Ende**: ein Gameserver mit gesetztem `FASTDL_URL`; ein Client
   ohne das pk3 verbindet sich, und die Serverkonsole zeigt
   `Redirecting client '…' to https://dl.vanguardmod.com/vanguard/…`.

## Fehlersuche

| Log | Ursache |
|---|---|
| `skipped, secrets not set: …` | die genannten Secrets fehlen |
| `Host key verification failed` | `FASTDL_KNOWN_HOSTS` passt nicht zum Server (oder falsches Port-Format: Ports außer 22 brauchen `[host]:port`, was `ssh-keyscan -p` so schreibt) |
| `Permission denied (publickey)` | öffentlicher Schlüssel nicht in `authorized_keys` des Benutzers, oder der Schlüssel hat eine Passphrase |
| `… still a draft - nothing uploaded` | erwartet beim Backfill-Aufruf, bevor das Release veröffentlicht ist |
| `etmain/<name>: name not allowed` | Map umbenennen: Buchstaben, Ziffern, `_ . + -`, kleingeschriebenes `.pk3` |
