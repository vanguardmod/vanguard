# Bei VanguardMod mitmachen

**English:** [CONTRIBUTING.md](CONTRIBUTING.md)

Die allgemeinen Regeln (Ablauf, Conventional Commits, Kommentar-Regel,
Changelog, Englisch + Deutsch, Bug-Reports) stehen im
[Leitfaden der Organisation](https://github.com/vanguardmod/.github/blob/main/CONTRIBUTING.de.md).
Diese Datei ergänzt, was bei der Mod besonders ist. Die verlinkten
Dokumente in `docs/` sind englisch.

## Bugs melden

Eröffne ein Issue mit der VanguardMod-Version (Start-Banner oder `vg_status`
auf dem Server, oder der Name des Release-Zips), deiner Plattform, der Map und den Schritten. Absturz
auf dem Server? Häng die Serverkonsole rund um den Absturz an (ohne
IP-Adressen, GUIDs und Passwörter).

**WolfGuard-/Anti-Cheat-Umgehungen, Wege um einen Bann herum und alles,
womit ein Client einen Server abstürzen lassen oder übernehmen kann,
sind Sicherheitsprobleme: melde sie privat** über *Security → Report a
vulnerability* in diesem Repository, nie in einem öffentlichen Issue.
Siehe [SECURITY.md](https://github.com/vanguardmod/.github/blob/main/SECURITY.md).

## Bauen

Linux (Debian/Ubuntu), der schnelle Build nur der Mod:

    sudo apt-get install -y build-essential cmake pkg-config git
    cmake -B build \
        -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=ON \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=OFF -DFEATURE_LUA=OFF \
        -DFEATURE_DBMS=OFF -DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF \
        -DINSTALL_EXTRA=OFF
    cmake --build build -j

Klone mit voller Historie: die Version kommt aus `git describe`. Andere
Plattformen, das Client-pk3 und was die CI baut:
[docs/BUILDING.md](docs/BUILDING.md), [docs/CI.md](docs/CI.md).

## Testen

Die Unit-Tests brauchen keinen Spiel-Build; die CI führt alle bei
jedem Pull Request aus:

    tests/wolfguard/run_tests.sh               # WolfGuard-Bridge, Krypto, Durchsetzung
    tests/vg_link/run_tests.sh                 # vg_link
    tests/admin/run_tests.sh                   # Admin-System
    tests/wg_banlist/run_tests.sh              # signierte Bannliste
    python3 tests/changelog/test_gen_changelogs.py   # Generator des Ingame-Changelogs

Für Tests im Spiel richte einen lokalen Server, Bots und Client ein, wie
in [docs/TESTING.md](docs/TESTING.md) beschrieben (du brauchst die
originalen ET-Paks `pak0-2.pk3`; committe sie nie). Beschreib im Pull
Request, was du im Spiel geprüft hast. Eine Gameplay-Änderung muss auf
einem **Cup**-Server (`vg_fun 0`) getestet sein und, wenn sie den
Fun-Mode betrifft, auch auf einem **Fun**-Server.

## Regeln für Mod-Code

- **Stil:** [docs/CODING_STYLE.md](docs/CODING_STYLE.md). C89 in
  `cgame`, `ui` und `qagame` (`/* */`-Kommentare, Deklarationen am
  Blockanfang), Präfix `vg_` für alles, was VanguardMod hinzufügt,
  `VANGUARD`-Markierungen, wo Upstream-Dateien geändert werden, damit
  der Diff gegen ETLegacy prüfbar bleibt.
- **Upstream-ETLegacy-Code nicht umformatieren.** Der Baum unter
  `src/`, `etmain/`, `cmake/`, `vendor/` gehört Upstream; ändere ihn
  nur gezielt, so klein wie möglich, markiert und kommentiert.
- **Kommentiere alles, was du hinzufügst oder änderst:** warum es das
  gibt, womit es zusammenspielt, was bricht, wenn es sich ändert.
  Öffentliche `vg_*`-Funktionen werden einmal dokumentiert, in ihrem
  Header. Veraltete Kommentare im selben Commit anpassen. Kommentare
  sind englisch.
- **Cup-Server bleiben kompetitiv.** Fun-Features hängen an `vg_fun`
  und dürfen auf einem Cup-Server (`vg_fun 0`) nichts ändern.
- **WolfGuard:** Die Mod sammelt nur neutrale Signale und setzt Urteile
  durch; sie läuft nur auf dem Server (WolfGuard-Header nie aus `cgame`
  oder `ui` einbinden). Keine Erkennungslogik, Schwellwerte oder
  Regellisten in diesem Repository. Hook-Schnittstelle und Regeln:
  [docs/WOLFGUARD.md](docs/WOLFGUARD.md), [docs/WG_BRIDGE.md](docs/WG_BRIDGE.md).
- **Clean Room:** Kopiere oder paraphrasiere nie Code anderer Mods
  (NoQuarter, NitMod, ETPub, Jaymod, silEnT, ...), auch nicht, wenn sie
  Open Source sind. Beschreib Ideen in eigenen Worten und schreib
  neuen Code.
- **Neue oder geänderte Cvars und Befehle** brauchen auch das Handbuch
  in [docs](https://github.com/vanguardmod/docs) (englische und deutsche
  Seite) und, bei Server-Cvars, den
  [Config Builder](https://github.com/vanguardmod/server-tools)
  (`cvars.yaml`, Text EN + DE). Nenn die Folge-Pull-Requests in deinem.
- **Keine Geheimnisse** (Schlüssel, Bridge-Secrets, rcon-Passwörter) in
  Code, Tests oder Configs; Testschlüssel entstehen zur Testzeit.

## Changelog

Das Changelog der Mod ist [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md)
(die [CHANGELOG.md](CHANGELOG.md) im Wurzelverzeichnis erklärt,
warum). **Jede für Nutzer sichtbare Änderung bekommt einen Punkt unter
`## Unreleased`**, im selben Pull Request:

- beginne mit einem kurzen fetten Stichwort, nenn, wen es betrifft
  (Spieler, Server-Admins, Cup-Server), und die Cvars oder Befehle;
- sag, was mit bestehenden Configs passiert (unverändert? neuer
  Standardwert?);
- verlinke das ausführliche Dokument in `docs/`, falls es eins gibt.

Die Release Notes sind englisch. Reine Refactorings, Tests und
CI-Änderungen brauchen keinen Eintrag. `etmain/changelogs/` nicht von
Hand ändern: `tools/gen_changelogs.py` erzeugt das Ingame-Changelog beim
Release aus den Release Notes.

## Englisch und Deutsch

Text für Nutzer gibt es auf Englisch und Deutsch: das Handbuch
(Repository docs), der Config Builder und die Website. Ingame-Texte der
Mod sind vorerst englisch; Deutsch kommt über die Übersetzungsdateien
von ETLegacy. Fügt deine Änderung sichtbaren Text hinzu, sag es im Pull
Request, damit die Übersetzung nicht vergessen wird.

## Pull Requests

Branch von `main`, Pull Requests fokussiert halten, die CI (alle
Plattformen) muss grün sein. Releases machen Maintainer
([docs/RELEASE_PROCESS.md](docs/RELEASE_PROCESS.md)); während eines
Release-Freeze warten Pull Requests, bis der Tag draußen ist.
