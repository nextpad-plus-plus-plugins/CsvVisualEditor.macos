// CsvHost — the thin host bridge the panel and dialogs call. Implemented in
// CsvVisualEditorPlugin.mm; everything else stays host-independent.
#pragma once

#import <Cocoa/Cocoa.h>

#include <optional>
#include <string>

#include "CsvApply.h"
#include "CsvEdit.h"

namespace csvhost {

// Reads the active editor buffer through Scintilla (unsaved changes included).
// Returns std::nullopt and fills `error` when the snapshot is unavailable
// (for example beyond the 64 MiB safety limit).
std::optional<csv::ActiveDocumentSnapshot> readActiveDocument(std::string &error);

// Executes a conflict-checked structural apply as one undo action.
csv::CsvEditorApplyResult applyModel(csv::CsvRowEditModel &model,
                                     const csv::ActiveDocumentSnapshot &currentSnapshot);

// Selects a byte range in the active Scintilla view (Go to source).
void setEditorSelection(long long anchor, long long caret);

bool isDarkModeEnabled();

// The maximum snapshot size, mirrored from the Windows build.
inline constexpr long long kMaximumSnapshotBytes = 64LL * 1024 * 1024;

}  // namespace csvhost
