# Local Orbit adapter

The enabled ASI replaces the game's imports of `LoadLibraryA` and
`GetProcAddress`, after checking the supported executable and startup instructions.
Requests for `ubiorbitapi_r2.dll` resolve to the ASI's local functions. Other
libraries and symbols go through the previous import pointers. No launcher API,
IPC connection, or process creation is used by the adapter.

## Local connection monitoring

The original game also polls a NamedPipeConnection independently of the API
callbacks. Its Orbit-only tick sends heartbeat/telemetry messages and raises the
lost-connection event when replies do not arrive. Login callback success alone
therefore does not establish a playable offline session.

While the mod is enabled, `Connection.cpp` substitutes the Orbit tick at `0x79AE98`
with a local tick that pumps `OrbitInterface` callbacks and marks the local store
connected. It does not run the remote heartbeat queue. Fourteen verified IsClosed
call sites in OrbitInterface's store lookup, polling and save guards return false
for this local backend. The global NamedPipeConnection vtable, LAN logic, other
network checks and dialog handlers are unchanged.

Every instruction anchor is checked before mutation. Partial installation is
rolled back; disabling the mod at the next launch leaves the original instructions
and client path intact. No changes are written to the game executable on disk.

The complete game startup remains intact. In particular, storage construction,
login listeners, and their update loops still run. Returning a failure/success
constant at the launcher call alone cannot supply those listeners with a profile.

## Callbacks

The Windows executable calls the API using cdecl. Listener slot zero is thiscall:
the listener is in ECX and its method pops its arguments. Login completion takes
request ID, a narrow login name, a UTF-16 string, and a narrow token. The game shows
the narrow login name in the LAN UI and looks up its profile as
`<name>@profile.sav`, so the adapter sends the sanitized display name there. The
wide string is online sign-in material that no local path uses; it carries the same
name, and the token is empty.
Save-list completion takes request ID, an array of save-info pointers, and count.
Reader/writer creation takes request ID, status, and an opaque object. Read/write
completion takes request ID and byte count.

Callbacks are queued and delivered from `Update` for the same session. This lets
the game register a pending operation after the request function returns. The
save-list metadata stays alive for the process lifetime. Display names are bounded
ASCII and never select an account or save directory.

The profile name comes from the manager's sanitized `SCC_PLAYER_NAME`. The save
directory comes from its discovered/configured `SCC_NOCONNECT_SAVE_DIR`. A standalone
launch discovers the existing Ubisoft account save directory from the registry.

## Save-name prefix

Save names begin with the owning login, such as `<owner>@profile.sav`. The adapter
keeps a stable owner prefix on disk, independent of the display name:

- the account-directory UUID (`local` outside an account directory) when a save
  with that prefix exists;
- otherwise the only existing `<prefix>@profile.sav` in the directory (the
  previous Ubisoft login); with several, it does not guess and keeps the UUID.

Selecting the prefix only reads metadata. Listing shows `<prefix>@` as
`<display name>@`; `SaveGameWriterSetName` maps `<display name>@` back before the
name is stored, so renaming never orphans saves or rewrites files. Other prefixes
are passed through unchanged. When the display name equals another prefix in the
directory, that prefix's saves are listed under reserved names that cannot match a
login. Their ids remain visible, so the game can allocate a free id without
reusing them; writes and deletes are refused. Names that cannot fit under the
current display name receive the same protection. A new name longer than the
255-character container field is refused; a committing close leaves the file
unchanged.

The game separately keys video-option INI sections as `UserVideoOptions.<login>`.
The save-prefix translation does not rename those sections; a new login name can
select a different per-login video section.

## Saves

The installed Conviction save container has 552 bytes of metadata: a DWORD of 548,
36 reserved bytes, a 256-character UTF-16 name, and then the game's payload. API
sizes and read offsets refer to the payload. Existing metadata outside the name is
preserved. Unknown containers are excluded from listing and refused on overwrite.

Writes are buffered until a committed close, written to a unique temporary file,
flushed, and atomically renamed. Before the first replacement, the original file is
kept as `<id>.save.noconnect-original`. Canceled/failed writes do not replace it.
An in-game deletion renames the save to a unique `.deleted-...` file.

This is local operation: Ubisoft online services and cloud sync are not implemented.
Disabling the mod restores the unmodified client's startup and save API.

## Verification and references

Windows callback ABI and entry-point names were checked against the installed
executable (`0x416917` login listener, imports `0xF29304` / `0xF29308`). The API
contracts were cross-checked against the public
[UbiProxyDlls declarations](https://github.com/UplayDB/UbiProxyDlls/blob/master/orbit/orbit.h)
and [dcompile's Orbit adapter](https://github.com/rithulkamesh/dcompile/blob/main/src/online/orbit.h).
This adapter is implemented locally; neither project is a runtime dependency.

`tests/run.bat` checks the native callback ABI and actual container bytes on disk,
including original backups, cancellation, session isolation, unknown formats,
read bounds, the narrow login name, save-prefix aliasing across renames, the
first-use prefix choice, reserved matching prefixes, free-id allocation and over-long names. A direct
game launch with copied saves delivered the login callback and reached the main menu. A later rendered-window regression exposed the separate
heartbeat failure; the corrected local tick was then verified against the rendered
menu and subsequent in-level gameplay, with no lost-connection dialog. Native tests
execute the closure-check instructions against a closed-pipe mock before patching,
after patching, and after restoring them; they also verify all-or-nothing validation
and preservation of unrelated status flags.
