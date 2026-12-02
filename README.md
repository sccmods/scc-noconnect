# Skip Ubisoft Connect

Starts Conviction without the launcher, using its existing local saves and the
username selected in the manager's mod profile. Supports the Ubisoft Connect
2015 executable (`0x55DC9376`, image size `0x1122000`).

## Use

Run `../modmanager/out/SCCModManager.exe`. **SKIP UBISOFT CONNECT** is installed
and enabled. Its checkbox controls the ASI and the `Enabled` setting together.

- On: Play starts the game directly. Local login/save callbacks replace the
  launcher connection, so startup can finish normally.
- Off: the manager and game use their normal Ubisoft Connect startup.

Changes apply on the next launch. The mod does not stop an existing Connect
process. Cloud sync and Ubisoft online services are not used while enabled;
disable it when you want the normal client path.

Existing save locations and container format are retained. Before replacing a
save, its original is kept as `<id>.save.noconnect-original`. Writes are flushed
and atomically replaced; unknown containers are never overwritten. The username is
the profile name shown in LAN lobbies. Changing it keeps the same saves: they stay
stored under the account's existing prefix (or the only previous Ubisoft login
profile in that folder) and are shown under the current name. The username never
selects a save folder.

For a manual install, put `ConvictionNoConnect.asi`, `.ini` and `.lang` in
`src/system/scripts`, then launch the executable directly. `Launch-Direct.cmd`
can be placed beside the game executable. Outside the manager, the mod finds the
existing account's save directory and uses the INI's fallback `Username`.

## Validation

A direct launch with copied saves delivered the profile callback and reached
the main menu. The rendered menu and subsequent in-level gameplay were checked
without the false lost-connection dialog; the game also read and wrote saves in
the copied test directory. The save-adapter tests cover native callback ABI, asynchronous
completion, session isolation, save listing, read/write, backup, cancellation,
unknown-format protection, and keeping saves across username changes. The
manager suite passes 97 tests (2 ignored).
Connection tests execute the closed-pipe checks in native code with the patch on
and off, and verify instruction validation, rollback paths and status flags.
Save writes are tested in a temporary directory, not against the user's live saves.

## Build

From `../modmanager`, run `build.bat NoConnect`. The package is
`out/release/ConvictionNoConnect.zip`. Run `../noconnect/tests/run.bat` for the native
storage/ABI checks. The offline harness additionally checks loading and imports.
Implementation details and interface references are in [docs/ABI.md](docs/ABI.md).

Local validation on 2026-12-02 used the Ubisoft Connect game on a desktop and in
Windows Sandbox. Friendly names appeared in the LAN lobby, and the existing copied
saves stayed byte-identical through login and joining. Renaming to another saved
profile's name still loaded the selected profile; real mission saving allocated a
free slot without replacing the reserved save. Two players with the same display
name also joined, loaded a mission and stayed connected during VM movement. Retail
runtime behavior and different hardware remain untested.
