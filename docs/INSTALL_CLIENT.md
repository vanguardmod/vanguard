# Installing VanguardMod (Client)

You usually do **not** need to install VanguardMod manually.

When you connect to a VanguardMod server, ETLegacy auto-downloads
the matching `vanguard_vX.Y.Z.pk3` from the server (visible as a
brief "Awaiting downloads…" screen on first connect). The download
is cached in your local game folder and reused on subsequent
connects to any server running the same version.

The same pk3 works on every platform ETLegacy runs on: Linux
(x86_64, 32-bit x86, ARM64, 32-bit ARM), Windows (64- and 32-bit)
and macOS (Intel and Apple Silicon). The game picks the matching
module out of the pk3 automatically.

The client archive (`vanguard-vX.Y.Z-client.zip`) is provided for
players who want to **pre-stage** the mod — for example, on a
slow connection, on LAN where auto-download is disabled, or when
joining a server right after a release while seeders are still
warming up.

## Manual install

1. Unzip `vanguard-vX.Y.Z-client.zip` somewhere convenient.
2. Inside you'll find a `vanguard/` directory containing the `.pk3`,
   plus the manual in `manual/`:

   ```
   vanguard/
   ├── vanguard_vX.Y.Z.pk3
   └── description.txt
   manual/
   ├── vanguardmod-manual-vA.B.C.pdf
   └── vanguardmod-manual-vA.B.C.html
   ```

   Only `vanguard/` goes into the game folder. `manual/` is the full
   VanguardMod manual (PDF, and the same content as one self-contained
   HTML file for any browser, offline). It has its own version number
   (`vA.B.C`, <https://github.com/vanguardmod/docs/releases>); the
   archive carries the manual release that matches this mod version.
   Release-candidate archives may come without `manual/`.

3. Copy the `vanguard/` directory into your ETLegacy game folder:

   - **Linux:** `~/.etlegacy/vanguard/`
   - **Windows:** `%APPDATA%\etlegacy\vanguard\`
   - **macOS:** `~/Library/Application Support/etlegacy/vanguard/`

4. Connect to a VanguardMod server. The pk3 hash matches → no
   download needed → no "Awaiting downloads…" screen.

## Verifying the install

In the in-game console (default key: `~`), check:

```
\fs_game vanguard
\dir vanguard
```

You should see `vanguard_vX.Y.Z.pk3` listed.

## Where the auto-downloaded pk3 lives

After your first connection to a VanguardMod server, the .pk3
will be in the same directory listed in step 3 above. You can
delete it any time — the server will re-deliver on next connect.

---

**Copyright Notice**

Copyright (c) 2026 wahke <info@wahke.lu> (https://wahke.lu)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).
