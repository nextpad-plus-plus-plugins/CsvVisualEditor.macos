# CveProbe — in-app test package for CsvVisualEditor.macos

The porting work did NOT touch the app. Offline core suite already green:
`build/core_tests` → 192 tests / 897 checks, ALL PASS (parser, detector,
projection, view builder, search index, edit session, row model, batch
deletion, apply coordinator, encoding, clipboard, transforms, codec,
natural editing, decimals, navigation).

## Run (orchestrator only)

1. Install the plugin: `cmake --install build --prefix /` with
   `DESTDIR=<plugins dir>` — or copy `build/CsvVisualEditor.dylib` to
   `plugins/CsvVisualEditor/CsvVisualEditor.dylib` and `resources/l10n/*.json`
   to `plugins/CsvVisualEditor/resources/l10n/`.
2. Install the probe (prebuilt universal at `probe/CveProbe.dylib`):
   `plugins/CveProbe/CveProbe.dylib`.
3. `mkdir -p /tmp/claude-502/cve-probe`; remove stale `cve-probe-done`/`.log`.
4. Launch WITH A KEEPER TAB (the probe closes its own fixture tab; the host
   exits when the last tab closes):
   `open -a "Nextpad++" <keeper file>`
5. Wait for `/tmp/claude-502/cve-probe/cve-probe-done` (~14 s after READY;
   the first step waits 6 s for the full plugin menu), read
   `/tmp/claude-502/cve-probe/cve-probe.log`.

Self-driving (writes its own fixture, DOOPENs it, drives the plugin menu by
walking NSApp.mainMenu — submenu-title match). No AX driver needed.

## Expected PASS list (10)

- DOOPEN cve-test.csv
- menu item 'Open Visual Table' invoked
- panel data table is on screen
- 4 data rows displayed (header excluded)
- 3 data columns + row indicator
- quoted delimiter cell decoded ('Sze,ged')
- menu item 'Refresh Table' invoked
- refresh shows the 2 new data rows
- refreshed cell content is 'Zoltan'
- panel toggle (hide) invoked

RESULT: ALL PASS

## Cleanup

Remove `plugins/CveProbe/` and `/tmp/claude-502/cve-probe/`. The plugin
keeps no config files.

## Manual checks for the visual pass

Edit mode round trip (Edit → change a cell → Apply → single Cmd+Z undo),
Add/Delete Row, Revert All, search with match navigation and counter,
Filter & sort dialog (conditions + sort levels + preview), Column summary,
Cell details (Edit and Exact text tabs), Transform preview/accept,
Go to source selection, Show spaces dots, Diagnostics tab contents,
delimiter/header popups, dark mode.
