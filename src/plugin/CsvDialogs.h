// CsvDialogs — the modal dialogs of the CSV Visual Editor panel: About,
// Cell details, Column summary, Transform and Filter & sort.
#pragma once

#import <Cocoa/Cocoa.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "CsvClipboard.h"
#include "CsvEdit.h"
#include "CsvTable.h"

namespace csvdlg {

void runAboutDialog(NSWindow *parent);

// Returns the accepted value, or std::nullopt on Cancel / read-only close.
std::optional<std::string> runCellDetailsDialog(const std::string &value,
                                                const std::string &location, bool editable,
                                                NSWindow *parent);

void runColumnSummaryDialog(const csv::CsvTableProjection &projection,
                            const csv::CsvTableViewResult &view, int columnIndex,
                            NSWindow *parent);

// `targetsFor` resolves the cell addresses for a scope (throws CsvError when
// the scope is unavailable). Returns the number of cells changed (0 = none).
int runTransformDialog(csv::CsvRowEditModel &model,
                       std::function<std::vector<csv::CsvCellAddress>(csv::CsvTransformScope)>
                           targetsFor,
                       bool showSpaces, NSWindow *parent);

// Returns the accepted definition, or std::nullopt on Cancel.
std::optional<csv::CsvDataViewDefinition> runDataViewDialog(
    const csv::CsvTableProjection &projection, const csv::CsvDataViewDefinition &draft,
    const std::string &searchText, std::optional<int> searchColumnIndex, NSWindow *parent);

}  // namespace csvdlg
