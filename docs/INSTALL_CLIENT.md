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
2. Inside you'll find a single `vanguard/` directory containing the
   `.pk3`:

   ```
   vanguard/
   └── vanguard_vX.Y.Z.pk3
   ```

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

## Old pk3s and the version in the main menu

ETLegacy keeps every pk3 it ever downloaded and, outside a pure
server (main menu, `sv_pure 0` servers), uses the one whose **name**
sorts last. Up to v0.15.0 the pk3s were named `vanguard_v0.8.0.pk3`,
`vanguard_v0.15.0.pk3`, … and `v0.8.0` (or any `v0.9.x`) sorts after
`v0.15.0` — so an old download made the main menu show the old menus
and an old version in the corner. Since v0.16.0 the name carries
zero-padded numbers (`vanguard_v000.016.000.pk3`), which always sorts
after every older name, so the newest release wins again. If your
main menu still shows an old version, delete every
`vanguard_v0.*.pk3` from the folder above (or all `vanguard_*.pk3`;
the server sends the right one on the next connect).

## Key bindings (v0.15.0)

VanguardMod's own commands can be bound like every stock key:
**ESC → OPTIONS → CONTROLS → VANGUARDMOD**. Click a line (or select
it with the arrow keys / TAB and press ENTER), then press the key.
BACKSPACE clears the line, ESC cancels. A key that already belongs to
another command moves to the new one, exactly as in the stock Controls
menu.

**Nothing is bound by default.** The mod never takes a key away from a
player, and the Controls menu's DEFAULT button leaves these lines
unbound. The suggestions below use only keys that are free in both stock
layouts (`default.cfg` and the left-handed `default_left.cfg`);
`tests/keybinds/test_keybinds.py` keeps this table honest.

| Menu line | Command | Suggested key | Works when |
|---|---|---|---|
| Drop Ammo (Magazine) | `vg_drop clip` | `MOUSE5` | server: `vg_fun_drop` bit 4 |
| Drop Weapon | `vg_drop weapon` | `KP_DEL` | server: `vg_fun_drop` bit 1 |
| Drop Grenade | `vg_drop nade` | `KP_PGUP` | server: `vg_fun_drop` bit 2 |
| Give Adrenaline | `vg_adrenother` | `KP_STAR` | server: `vg_fun_adrenshare` bit 2 |
| Throw Knife | `vg_throwknife` | `MOUSE4` | server: `vg_fun_throwknives` |
| Play Dead | `vg_playdead` | `KP_SLASH` | server: `vg_fun_playdead` |
| Trip Mine | `vg_tripmine` | - | server: `vg_fun_tripmines` (engineers only; the landmine key 7 also cycles to it) |
| Use (Activate) | `+activate` | stock: `F` (left-handed: `ENTER`) | always (stock key) |
| Active Fun Features | `vg_funinfo` | `F5` | always |
| Dog Tags | `vg_dogtags` | `F6` | server: `vg_fun_dogtags` |
| Killer Cam On/Off | `vg_killercam` | - | your own switch (`cg_vgKillerCam`) |
| Missile Cam On/Off | `vg_missilecam` | - | your own switch (`cg_vgMissileCam`) |
| Admin Menu | `vg_adminmenu` | `F8` | admins only |
| Admin Fun Panel | `vg_adminmenu fun` | - | admins only |
| Admin Results | `vg_adminpanel` | - | admins only |
| Admin Chat | `vg_adminpanel chat` | - | admins only |
| Admin Banners | `vg_adminmenu banners` | - | admins only (v0.16.0) |
| Admin Levels | `vg_adminmenu levels` | - | admins only (v0.16.0) |

- Fun-mode keys are bindable everywhere. On a server that has the
  feature off, the server answers with a translated "... is disabled on
  this server" line instead of doing nothing.
- Shove, grenade kicking, body dragging and uniform stealing have no
  command of their own: they use the stock Use (Activate) key, which the
  page repeats for convenience.
- `vg_killercam` and `vg_missilecam` (new in v0.15.0) are client
  commands: without an argument they switch between off and on (both
  missile cameras), `on`/`off` (also `1`/`0`, `an`/`aus`) set the state.
  They print the result, and say so when the server has that camera
  switched off. The choice is stored in `cg_vgKillerCam` /
  `cg_vgMissileCam`.
- Console users can still bind by hand, e.g. `/bind MOUSE5 "vg_drop
  clip"`; the menu shows such binds too.

---

**Copyright Notice**

Copyright (c) 2026 wahke (https://vanguardmod.com)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).
