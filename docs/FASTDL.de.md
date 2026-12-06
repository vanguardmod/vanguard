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
nur den OpenSSH-Client des Runners nutzt: `sftp`, oder einfache
`ssh`-Befehle, wenn das SFTP-Subsystem des Servers kaputt ist (siehe
[Transporte](#transports); kein rsync, keine Fremd-Action).

Aufbau des Webspace (ETLegacy fragt `<sv_wwwBaseURL>/<Ordner>/<Datei>` an):

```
<FASTDL_PATH>/vanguard/vanguard_v000.016.000.pk3     Mod (Workflow; ab v0.16.0 mit Nullen aufgefüllt,
                                                     ältere Releases: vanguard_v0.15.0.pk3)
<FASTDL_PATH>/vanguard/zzz_vanguard_modules_v000.016.000.pk3   (nur nach einem macOS-Backfill)
<FASTDL_PATH>/etmain/<map>.pk3                       eigene Maps (lädt der Owner hoch)
<FASTDL_PATH>/etmain/maps.txt                        Manifest (Workflow)
<FASTDL_PATH>/etmain/.maps-cache                     Prüfsummen-Cache (Workflow)
```

<a id="transports"></a>
## Transporte

Repository-Variable `FASTDL_TRANSPORT` (optional, kein Secret):

| Wert | Was passiert |
|---|---|
| `auto` (Standard) | öffnet eine SFTP-Sitzung und schickt `pwd`. Klappt das: `sftp`. Scheitert es, aber ein einfacher `ssh`-Befehl klappt: `shell`, mit einem `::notice::` im Log. Scheitert beides, ist es ein Verbindungsproblem (Host-Key, Benutzer, Schlüssel) und der Lauf bricht ab. |
| `sftp` | OpenSSH-`sftp` im Batch-Modus. Braucht keine Shell auf dem Server, passt also auch zu reinen SFTP-Konten. |
| `shell` | einfaches `ssh <host> '<befehl>'`: Upload = die Datei wird in `cat > <ordner>/.<name>.tmp` gestreamt, die Größe mit `ls -ln` geprüft, dann per `mv -f` an ihren Platz verschoben; Auflisten = `ls -ln`; dazu `mkdir -p` und `rm -f`. Auf dem Server nutzt es nur Bash-Builtins und `cat ls mkdir mv rm`; Auswerten und Hashen laufen auf dem Runner. |

**Plesk:** ein Abonnement-Benutzer mit "/bin/bash (chrooted)" bekommt
eine minimale Chroot. Deren Kopie von `sftp-server` kann veraltet sein
(gegen ein älteres OpenSSL gebaut als das des Hosts: "OpenSSL version
mismatch"); dann beendet sich das SFTP-Subsystem direkt nach dem Login,
und `scp` (das das SFTP-Protokoll spricht) scheitert ebenso. `shell`
funktioniert mit dieser minimalen Chroot (ihr fehlen `find`, `stat`,
`sha256sum`, `sed`, `awk`, `cut`, `wc`, die es nicht braucht). `auto`
erkennt das selbst; `FASTDL_TRANSPORT=shell` spart die Probe. Der
Webspace des Projekts nutzt `shell`.

Sicherheit bei `shell`: jeder Pfad auf dem Server darf nur aus
Buchstaben, Ziffern und `. _ / ~ + -` bestehen und steht in einfachen
Anführungszeichen in der Befehlszeile; Namen vom Server werden erst
benutzt, wenn sie die Map- oder Mod-Namensregeln bestanden haben (eine
Datei `x;rm -rf ~.pk3` wird gemeldet, nie ausgeführt). `mv` innerhalb
eines Ordners ist `rename(2)`, das Ersetzen ist also atomar. Ein
relativer `FASTDL_PATH` (oder einer, der mit `~/` beginnt) meint bei
beiden Transporten denselben Ordner: den Login-Ordner, unter Plesk die
Wurzel der Chroot.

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
- **Atomares Ersetzen**: Upload nach `.<name>.tmp`, dann Umbenennen
  (`sftp`: die posix-rename-Erweiterung, die atomar ersetzt; ohne sie
  fällt das Skript auf Löschen + Umbenennen zurück und warnt. `shell`:
  `mv -f` im selben Ordner, immer atomar).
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
| `FASTDL_USER` | SSH-/SFTP-Benutzer, beschränkt auf den Webspace |
| `FASTDL_SSH_KEY` | privater Schlüssel eines nur dafür erzeugten Deploy-Schlüsselpaars (OpenSSH-Format, ohne Passphrase) |
| `FASTDL_PATH` | Wurzel des Webspace, absolut oder relativ zum Login-Ordner (z. B. `dl.vanguardmod.com`) |
| `FASTDL_KNOWN_HOSTS` | Host-Key-Zeile(n) des Servers, aus `ssh-keyscan -p <port> <host>`; den Fingerprint (`ssh-keygen -lf`) mit dem vergleichen, den Hosting-Panel oder Provider anzeigen |

Variablen (optional): `FASTDL_KEEP` = Anzahl der behaltenen Releases
(1-99); `FASTDL_TRANSPORT` = `auto` (Standard), `sftp` oder `shell`
(siehe [Transporte](#transports)).

Keinen dieser Werte je ins Repository, in ein Issue oder ein Log schreiben.

## Testplan

1. **Lokaler / CI-Unit-Test** (CI-Job `fastdl` in `ci.yml`):
   `tests/fastdl/run_tests.sh` startet zwei echte OpenSSH-`sshd`s als
   aktueller Benutzer auf 127.0.0.1: einen normalen und einen mit
   `Subsystem sftp /bin/false` (so sieht eine Plesk-Chroot mit veraltetem
   `sftp-server` aus). Geprüft werden: fehlende Secrets (Hinweis, Exit 0),
   ungültiger `FASTDL_PATH` / `FASTDL_TRANSPORT`, `auto` wählt `sftp` am
   normalen Server, erzwungenes `sftp` scheitert am kaputten; dann
   dreimal (`sftp` am normalen Server, `shell` am normalen Server, `auto`
   am kaputten Server, das mit Hinweis auf `shell` ausweichen muss):
   falscher Host-Key (abgelehnt), Dry-Run (keine Änderung), Upload +
   Aufräumen (fremde Dateien bleiben, Temp-Reste verschwinden, Namen mit
   Shell-Sonderzeichen werden nie ausgeführt), erneuter Lauf (keine
   Änderung), defekte Kopie auf dem Server ersetzt, Map-Manifest erster
   Lauf / Lauf aus dem Cache / geänderte + entfernte + neue Map,
   `sha256sum -c` auf das Ergebnis. Zum Schluss: relativer und
   `~/`-`FASTDL_PATH` landen bei beiden Transporten im selben Ordner, und
   ein Map-Cache des einen Transports gilt auch für den anderen.
2. **Lint**: `shellcheck -S warning scripts/ci/fastdl.sh tests/fastdl/run_tests.sh`;
   `actionlint .github/workflows/fastdl*.yml .github/workflows/release.yml`,
   wenn actionlint installiert ist.
3. **Dry-Run gegen den echten Webspace** (sobald die Secrets existieren):
   Actions → `fastdl` → Run workflow, `tag` = neuestes Release, `dry_run`
   an. Das Log zeigt den gewählten Transport, die Ordnerliste und die
   geplanten `upload`-/`rename`-/`delete`-Zeilen; nichts ändert sich. Dann Actions → `fastdl-maps` → Run workflow mit
   `dry_run` an: das Log zeigt die neue `maps.txt`.
4. **Echter Lauf**: dieselben beiden ohne `dry_run`. Im Browser prüfen:
   `https://dl.vanguardmod.com/vanguard/<pk3>` lädt herunter (`<pk3>` =
   `scripts/ci/pk3-name.sh main <tag>`, z. B. `vanguard_v000.016.000.pk3`),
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
| `SFTP subsystem not usable on the server (…); using the shell transport` | `auto` ist auf `shell` ausgewichen, typisch für eine Plesk-Chroot mit veraltetem `sftp-server`; in Ordnung. `FASTDL_TRANSPORT=shell` spart die Probe |
| `SFTP connection failed (… try auto or shell)` | `FASTDL_TRANSPORT=sftp`, aber Verbindung oder SFTP-Subsystem scheitern; bei funktionierendem `ssh`-Login `auto` oder `shell` nehmen |
| `remote command over SSH failed or printed unexpected output` | `FASTDL_TRANSPORT=shell`, aber das Konto hat keine Shell (nur SFTP: `sftp`/`auto` nehmen) oder ein Login-Skript gibt Text aus (der würde Downloads verfälschen) |
| `… bytes on the server, … expected (upload truncated? disk quota?)` | `shell`: die hochgeladene Temp-Datei ist unvollständig; nichts wurde umbenannt, die Live-Dateien sind unverändert |
| `etmain/<name>: name not allowed` | Map umbenennen: Buchstaben, Ziffern, `_ . + -`, kleingeschriebenes `.pk3` |
