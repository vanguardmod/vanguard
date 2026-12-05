# Changelog

**The VanguardMod changelog is [`docs/RELEASE_NOTES.md`](docs/RELEASE_NOTES.md).**
This file is only a signpost, so people looking for `CHANGELOG.md` find
it; do not add entries here.

| File | What it is | Edit it? |
|---|---|---|
| [`docs/RELEASE_NOTES.md`](docs/RELEASE_NOTES.md) | The changelog: `## Unreleased` on top, then one `## vX.Y.Z — title (date)` section per release, newest first. The release workflow uses the section of the tag as the GitHub Release text. | **Yes:** every user-visible change adds a bullet under `## Unreleased`, in the same pull request. |
| [`etmain/changelogs/VanguardMod_v*.changelog`](etmain/changelogs/) | The in-game CHANGELOG menu, one file per release. | **No:** generated from `docs/RELEASE_NOTES.md` by `tools/gen_changelogs.py` (see `docs/RELEASE_PROCESS.md`, "In-game changelog"). |
| [`CHANGELOG.yml`](CHANGELOG.yml) | Upstream ETLegacy's structured changelog, imported with the ETLegacy tree. | **No:** vendored upstream file, not VanguardMod's history. |

Why not a Keep a Changelog file here: the release workflow, the in-game
changelog generator and its tests already read `docs/RELEASE_NOTES.md`;
a second list would drift. The format is close to Keep a Changelog
(`Unreleased` on top, newest release first) with bold lead-ins per
change instead of Added / Changed / Fixed groups.

How to write an entry: [`CONTRIBUTING.md`](CONTRIBUTING.md#changelog)
(Deutsch: [`CONTRIBUTING.de.md`](CONTRIBUTING.de.md#changelog)).
