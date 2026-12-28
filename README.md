# CSV Visual Editor (macOS)

macOS port of the **CSV Visual Editor** plugin for Notepad++ by Zolnai Zsolt
(GPL-3, https://github.com/zzsolt/notepadplusplus-csv-visual-editor) for
Nextpad++: view, edit, filter and inspect CSV data in a docked table with a
conflict-checked Apply that lands in the editor as **one undo action**. The
file itself is saved by the host, never by the plugin.

The upstream plugin is C# (.NET 10 NativeAOT + WinForms) and cannot load in
the native host, so this is a full rewrite: the cleanly layered
`CsvVisualEditor.Core` is transliterated to C++ (with its test suite), and the
WinForms grid/dialogs are reimplemented in AppKit.

## What's in the port

- **Core, ported faithfully** (`src/core/`): RFC-style CSV parser with logical
  records (quoted delimiters, doubled quotes, embedded line breaks, mixed
  CRLF/LF/CR), explainable delimiter detection with confidence scoring,
  bounded table projection (10,000 rows / 512 columns / 250,000 cells),
  search/filter/sort view building (8 literal column conditions, ALL/ANY,
  3 sort levels with exact-decimal numeric order; invalid numbers sort last;
  ties keep source order), cell search index, exact column profiles, the
  cell-only edit session and the structural row model with stable row IDs
  (insert/delete/revert, minimal-difference serialization preserving every
  untouched byte incl. mixed separators and BOM), batch deletion, clipboard
  rectangle parsing + prevalidated paste plans, bounded cell transformations,
  the lossless exact-text cell codec, natural multiline cell editing, strict
  encoding representability (UTF-8/ASCII/Windows-1250/Windows-1252) and the
  conflict-checked apply coordinator (document identity + code page + content
  SHA-256 preflight; the editor is never called on a conflict).
- **Text model**: std::string UTF-8 with byte offsets (the Windows build uses
  UTF-16 character offsets). All structural CSV characters are ASCII, so
  parsing is exact; Scintilla positions need no conversion.
- **Offline tests** (`tests/`): 192 tests / 897 checks ported from the
  upstream xUnit suites — `cmake --build build && ctest --test-dir build`.
- **Panel** (`src/plugin/`): command strips (Refresh, delimiter/header
  interpretation, Edit/Add Row/Delete Row/Apply/Revert All, pending-change
  counter), Reset view, Diagnostics tab with parser/detector diagnostics,
  Filter & sort and Column summary dialogs, Show spaces (orange display-only
  dots), Cell details (natural Edit tab + Exact text tab with `\uXXXX`
  notation), Transform dialog with mandatory preview, Go to source (selects
  the raw record/field in the editor, strictly conflict-checked), live search
  with match counter and prev/next navigation, dark mode via system colors.
- **Localization**: the upstream translation catalogs (en, fr, es, hu, ar, hi,
  zh-CN) ship verbatim under `resources/l10n/`; the language follows the
  host's UI language preference, applied at load (upstream applies language
  changes at the next startup too).
- Host surface: fleet-standard docking (`NPPM_DMM_REGISTERPANEL` +
  `NPPM_DMM_SETPANELINFO`, no side hint) and plain Scintilla. **No 1.1.5-only
  messages** — full function on Nextpad++ 1.1.3/1.1.4.

## Divergences (deliberate AppKit choices)

- Grid selection is row-based (NSTableView), not WinForms cell-rectangle
  selection. The "current cell" is the last clicked cell; Copy copies the
  selected rows across all data columns as TSV, Cut clears the selected rows,
  and Paste anchors the clipboard rectangle at the current cell (a single-cell
  clipboard broadcasts down the selected rows in the current column).
  Transform's "Selected cells / rows" scope means the selected rows.
- The in-dock WinForms menu bar (CSV/Search/Table/View) is replaced by the
  command strips plus the table's context menu; sorting is done by clicking
  column headers (ascending → descending → original order) or in Filter &
  sort.
- The dock-width Win32 hack (`NotepadDockWidthAdjuster`) is dropped — the
  macOS host remembers panel sizes itself.
- `NPPM_GETNATIVELANGFILENAME`/`NPPN_NATIVELANGCHANGED` are not dispatched on
  macOS; the language comes from the host's preference store once at load.
- Grid virtualization is NSTableView's own (always virtual), so the Windows
  virtual-row threshold machinery isn't needed.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
./build/core_tests          # offline suite
```

Installs as `plugins/CsvVisualEditor/CsvVisualEditor.dylib` with
`resources/l10n/*.json` beside it. Universal (arm64 + x86_64), minOS 11.0,
`current version 1.0.0` baked.

## License

GNU General Public License v3 (see `LICENSE`). Original plugin
© Zolnai Zsolt. macOS port: Andrew Letov.
