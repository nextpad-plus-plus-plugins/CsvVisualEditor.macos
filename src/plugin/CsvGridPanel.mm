// CsvGridPanel — AppKit reimplementation of the WinForms CsvGridForm on top of
// the ported core. Divergences from the Windows build are deliberate AppKit
// choices and are listed in the README ("Divergences").
#import "CsvGridPanel.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "CsvApply.h"
#include "CsvClipboard.h"
#include "CsvCore.h"
#include "CsvEdit.h"
#include "CsvTable.h"
#include "CsvText.h"
#include "CsvUtf8.h"
#import "CsvDialogs.h"
#import "CsvHost.h"
#import "CsvL10n.h"

using namespace csv;

namespace {

NSString *str(const std::string &utf8) {
    return [NSString stringWithUTF8String:utf8.c_str()] ?: @"";
}

NSString *num(long long value) { return l10n::formatNumber(value); }

// Display-only single-line rendering: escape line breaks and tabs, bound the
// length, and optionally mark spaces with a middle dot (painted orange).
constexpr int kMaximumPaintCharacters = 1024;

NSAttributedString *displayValue(const std::string &value, bool showSpaces, bool dark,
                                 NSFont *font, NSColor *textColor) {
    std::string text;
    text.reserve(value.size());
    size_t i = 0;
    int units = 0;
    bool truncated = false;
    std::vector<size_t> spaceOffsets;  // offsets into `text` (one '·' is 2 bytes)
    while (i < value.size()) {
        if (units >= kMaximumPaintCharacters) {
            truncated = true;
            break;
        }
        const uint32_t cp = utf8Next(value, i);
        units += cp >= 0x10000 ? 2 : 1;
        switch (cp) {
            case '\r': text += "\\r"; break;
            case '\n': text += "\\n"; break;
            case '\t': text += "\\t"; break;
            case ' ':
                if (showSpaces) {
                    spaceOffsets.push_back(text.size());
                    text += "\xC2\xB7";
                } else {
                    text.push_back(' ');
                }
                break;
            default: utf8Append(text, cp); break;
        }
    }
    if (truncated) text += "\xE2\x80\xA6";  // …

    NSMutableAttributedString *attributed = [[NSMutableAttributedString alloc]
        initWithString:str(text)
            attributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : textColor}];
    if (!spaceOffsets.empty()) {
        NSColor *dot = dark ? [NSColor colorWithSRGBRed:1.0 green:0.745 blue:0.361 alpha:1]
                            : [NSColor colorWithSRGBRed:0.710 green:0.322 blue:0.0 alpha:1];
        // Map byte offsets to UTF-16 ranges (text before a '·' is already known
        // valid UTF-8). Walk once.
        NSString *nsText = str(text);
        size_t byteIndex = 0;
        NSUInteger utf16Index = 0;
        size_t nextOffset = 0;
        const std::string &bytes = text;
        while (byteIndex < bytes.size() && nextOffset < spaceOffsets.size()) {
            if (byteIndex == spaceOffsets[nextOffset]) {
                [attributed addAttribute:NSForegroundColorAttributeName
                                   value:dot
                                   range:NSMakeRange(utf16Index, 1)];
                nextOffset++;
            }
            size_t step = byteIndex;
            const uint32_t cp = utf8Next(bytes, step);
            utf16Index += cp >= 0x10000 ? 2 : 1;
            byteIndex = step;
        }
        (void)nsText;
    }
    return attributed;
}

NSButton *makeButton(NSString *title, id target, SEL action, NSString *tooltip) {
    NSButton *button = [NSButton buttonWithTitle:title target:target action:action];
    button.bezelStyle = NSBezelStyleRounded;
    button.controlSize = NSControlSizeSmall;
    button.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    button.toolTip = tooltip;
    [button setContentHuggingPriority:NSLayoutPriorityDefaultHigh
                       forOrientation:NSLayoutConstraintOrientationHorizontal];
    return button;
}

NSTextField *makeLabel(NSString *text) {
    NSTextField *label = [NSTextField labelWithString:text];
    label.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    label.lineBreakMode = NSLineBreakByTruncatingTail;
    return label;
}

constexpr int kMaximumDisplayedRows = 10000;
constexpr int kMaximumDisplayedColumns = 512;
constexpr int kMaximumDisplayedCells = 250000;

}  // namespace

// NSTableView subclass that routes Copy/Cut/Paste and keeps a "current cell".
@interface CsvDataTableView : NSTableView
@property(nonatomic, weak) CsvGridPanelController *panel;
@end

@interface CsvGridPanelController ()
- (void)copySelection:(id)sender;
- (void)cutSelection:(id)sender;
- (void)pasteClipboard:(id)sender;
- (BOOL)canCopy;
- (BOOL)canCutPaste;
- (void)handleReturnOnSearch:(BOOL)backwards;
@end

@implementation CsvDataTableView
- (void)copy:(id)sender { [self.panel copySelection:sender]; }
- (void)cut:(id)sender { [self.panel cutSelection:sender]; }
- (void)paste:(id)sender { [self.panel pasteClipboard:sender]; }
- (BOOL)validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)item {
    if (item.action == @selector(copy:)) return [self.panel canCopy];
    if (item.action == @selector(cut:) || item.action == @selector(paste:))
        return [self.panel canCutPaste];
    return [super validateUserInterfaceItem:(id)item];
}
@end

@implementation CsvGridPanelController {
    // ── UI ──
    NSView *_root;
    NSPopUpButton *_delimiterPopup;
    NSPopUpButton *_headerPopup;
    NSButton *_refreshButton, *_editButton, *_addRowButton, *_deleteRowButton;
    NSButton *_applyButton, *_revertAllButton;
    NSButton *_resetViewButton, *_diagnosticsButton, *_dataViewButton, *_summaryButton;
    NSButton *_spacesButton, *_cellDetailsButton, *_sourceButton;
    NSTextField *_dirtyLabel;
    NSSearchField *_searchField;
    NSPopUpButton *_searchColumnPopup;
    NSButton *_previousButton, *_nextButton;
    NSTextField *_searchResultLabel;
    NSTabView *_tabView;
    CsvDataTableView *_table;
    NSScrollView *_tableScroll;
    NSTableView *_diagnosticsTable;
    NSTextField *_statusLabel;
    NSTextField *_noMatchesLabel;
    NSTimer *_searchTimer;

    // ── Core state ──
    std::optional<ActiveDocumentSnapshot> _snapshot;
    std::optional<CsvParseResult> _parseResult;
    std::optional<CsvTableProjection> _projection;
    std::optional<CsvDialectDetectionResult> _detectionResult;
    bool _delimiterWasAutomatic;
    std::shared_ptr<CsvEditSession> _session;
    std::shared_ptr<CsvRowEditModel> _model;
    CsvDataViewDefinition _dataView;
    std::optional<int> _sortColumnIndex;
    CsvTableSortDirection _sortDirection;
    std::optional<CsvTableViewResult> _lastViewResult;
    std::optional<CsvCellSearchIndex> _searchResults;

    // Displayed rows (either read-only view rows or structural edit rows).
    std::vector<CsvTableRow> _viewRows;
    std::vector<CsvEditRowSnapshot> _editRows;
    std::vector<CsvDiagnostic> _diagnostics;
    bool _metadataMode;  // the grid shows Property/Value info rows
    std::vector<std::pair<std::string, std::string>> _metadataRows;

    BOOL _editMode;
    BOOL _updatingControls;
    int _currentColumn;  // physical CSV column of the "current" cell, -1 none
    int _loadGeneration;
}

- (instancetype)init {
    self = [super init];
    if (!self) return nil;
    _sortDirection = CsvTableSortDirection::None;
    _delimiterWasAutomatic = false;
    _metadataMode = true;
    _currentColumn = -1;
    [self buildUi];
    [self showBootstrapState];
    return self;
}

- (NSView *)rootView { return _root; }
- (BOOL)isEditMode { return _editMode; }

// ─────────────────────────────── UI setup ───────────────────────────────────

- (void)buildUi {
    _root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 740, 560)];

    // Strip 1: Refresh | Delimiter | Header
    _refreshButton = makeButton(l10n::get("Common.Refresh"), self, @selector(onRefresh:),
                                l10n::get("Table.ReadAndRenderTheCurrentActiveNotepadEditor"));
    _delimiterPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    _delimiterPopup.controlSize = NSControlSizeSmall;
    _delimiterPopup.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    [_delimiterPopup addItemsWithTitles:@[
        l10n::get("Table.AutoDetect"), l10n::get("Table.Comma"), l10n::get("Table.Semicolon"),
        l10n::get("Table.Tab")
    ]];
    _delimiterPopup.toolTip = l10n::get("Table.UseReliableAutomaticDetectionOrChooseADelimiter");
    _delimiterPopup.target = self;
    _delimiterPopup.action = @selector(onDisplayOptionChanged:);
    _headerPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    _headerPopup.controlSize = NSControlSizeSmall;
    _headerPopup.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    [_headerPopup addItemsWithTitles:@[
        l10n::get("Table.FirstRowIsHeader"), l10n::get("Table.NoHeaderRow")
    ]];
    _headerPopup.toolTip = l10n::get("Table.ChooseExplicitlyWhetherTheFirstLogicalRecordIs");
    _headerPopup.target = self;
    _headerPopup.action = @selector(onDisplayOptionChanged:);
    NSStackView *strip1 = [NSStackView stackViewWithViews:@[
        _refreshButton, makeLabel(l10n::get("Table.Delimiter")), _delimiterPopup,
        makeLabel(l10n::get("Table.Header")), _headerPopup
    ]];

    // Strip 2: Edit | Add Row | Delete Row | Apply | Revert All | dirty label
    _editButton = makeButton(l10n::get("Common.Edit"), self, @selector(onToggleEdit:),
                             l10n::get("Table.EnterExplicitCellAndRowEditingMode"));
    _addRowButton = makeButton(l10n::get("Table.AddRow"), self, @selector(onAddRow:),
                               l10n::get("Table.InsertANewRowAfterTheSelectedRow"));
    _deleteRowButton = makeButton(l10n::get("Table.DeleteRow"), self, @selector(onDeleteRows:),
                                  l10n::get("Table.DeleteTheSelectedStableDataRowOrRows"));
    _applyButton = makeButton(l10n::get("Common.Apply"), self, @selector(onApply:),
                              l10n::get("Table.ApplyAllCellAndRowEditsToThe"));
    _revertAllButton =
        makeButton(l10n::get("Table.RevertAll"), self, @selector(onRevertAll:),
                   l10n::get("Table.DiscardEveryPendingCellInsertionAndDeletionChange"));
    _dirtyLabel = makeLabel(l10n::get("Edit.NoChanges"));
    _dirtyLabel.toolTip = l10n::get("Table.PendingCellAndStructuralRowChanges");
    NSStackView *strip2 = [NSStackView stackViewWithViews:@[
        _editButton, _addRowButton, _deleteRowButton, _applyButton, _revertAllButton, _dirtyLabel
    ]];

    // Strip 3: Reset view | Diagnostics | Filter & sort | Summary | Spaces | Cell details | Source
    _resetViewButton = makeButton(l10n::get("View.Reset"), self, @selector(onResetView:),
                                  l10n::get("Menu.ResetViewClearSearchColumnConditionsAndAll"));
    _diagnosticsButton =
        makeButton(l10n::get("Diagnostics.InitialCount"), self, @selector(onShowDiagnostics:),
                   l10n::get("Table.ShowDetailedParserAndDelimiterDiagnostics"));
    _dataViewButton = makeButton(l10n::get("Filter.Title"), self, @selector(onShowDataView:),
                                 l10n::get("DataTools.FilterAndSortCombineColumnRulesAndUp"));
    _summaryButton =
        makeButton(l10n::get("Summary.Title"), self, @selector(onShowSummary:),
                   l10n::get("DataTools.ColumnSummaryCountsDistinctValuesNumericRangeAnd"));
    _spacesButton = makeButton(l10n::get("View.ShowSpaces"), self, @selector(onToggleSpaces:),
                               l10n::get("Menu.ShowSpacesSmallSolidOrangeDotsDisplayOnly"));
    [_spacesButton setButtonType:NSButtonTypePushOnPushOff];
    _spacesButton.state = NSControlStateValueOn;
    _cellDetailsButton = makeButton(l10n::get("Cell.Title"), self, @selector(onShowCellDetails:),
                                    l10n::get("Cell.OpenHint"));
    _sourceButton = makeButton(l10n::get("Commands.Source"), self, @selector(onGoToSource:),
                               l10n::get("Commands.SelectTheCurrentCSVCellOrRowIn"));
    NSStackView *strip3 = [NSStackView stackViewWithViews:@[
        _resetViewButton, _diagnosticsButton, _dataViewButton, _summaryButton, _spacesButton,
        _cellDetailsButton, _sourceButton
    ]];

    // Strip 4: search field | column popup | prev/next | counter
    _searchField = [[NSSearchField alloc] initWithFrame:NSZeroRect];
    _searchField.placeholderString = l10n::get("Search.SearchInTable");
    _searchField.controlSize = NSControlSizeSmall;
    _searchField.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    _searchField.delegate = self;
    _searchField.toolTip = l10n::get("Search.SearchInDisplayedCSVRowsCtrlFValues");
    [_searchField setContentHuggingPriority:NSLayoutPriorityDefaultLow
                             forOrientation:NSLayoutConstraintOrientationHorizontal];
    _searchColumnPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    _searchColumnPopup.controlSize = NSControlSizeSmall;
    _searchColumnPopup.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    [_searchColumnPopup addItemWithTitle:l10n::get("Search.AllColumns")];
    _searchColumnPopup.toolTip = l10n::get("Search.SearchAllDataColumnsOrChooseOneColumn");
    _searchColumnPopup.target = self;
    _searchColumnPopup.action = @selector(onSearchColumnChanged:);
    _previousButton = makeButton(@"‹", self, @selector(onPreviousMatch:),
                                 l10n::get("Search.PreviousMatchingCellShiftFShiftEnter"));
    _nextButton =
        makeButton(@"›", self, @selector(onNextMatch:), l10n::get("Search.NextMatchingCellFEnter"));
    _searchResultLabel = makeLabel(@"");
    NSStackView *strip4 = [NSStackView stackViewWithViews:@[
        _searchField, _searchColumnPopup, _previousButton, _nextButton, _searchResultLabel
    ]];

    for (NSStackView *strip in @[ strip1, strip2, strip3, strip4 ]) {
        strip.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        strip.spacing = 6;
        strip.alignment = NSLayoutAttributeCenterY;
        strip.translatesAutoresizingMaskIntoConstraints = NO;
    }

    // Data grid
    _table = [[CsvDataTableView alloc] initWithFrame:NSZeroRect];
    _table.panel = self;
    _table.dataSource = self;
    _table.delegate = self;
    _table.allowsMultipleSelection = YES;
    _table.allowsColumnReordering = NO;
    _table.usesAlternatingRowBackgroundColors = YES;
    _table.columnAutoresizingStyle = NSTableViewNoColumnAutoresizing;
    _table.rowHeight = 20;
    _table.target = self;
    _table.action = @selector(onTableClicked:);
    _table.menu = [self buildContextMenu];
    if (@available(macOS 11.0, *)) _table.style = NSTableViewStyleFullWidth;
    _tableScroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    _tableScroll.documentView = _table;
    _tableScroll.hasVerticalScroller = YES;
    _tableScroll.hasHorizontalScroller = YES;
    _tableScroll.autohidesScrollers = YES;
    _tableScroll.borderType = NSNoBorder;

    _noMatchesLabel = makeLabel(l10n::get("Search.NoMatchingRowsAdjustTheSearchOrUse"));
    _noMatchesLabel.alignment = NSTextAlignmentCenter;
    _noMatchesLabel.hidden = YES;
    _noMatchesLabel.translatesAutoresizingMaskIntoConstraints = NO;

    // Diagnostics table
    _diagnosticsTable = [[NSTableView alloc] initWithFrame:NSZeroRect];
    _diagnosticsTable.dataSource = self;
    _diagnosticsTable.delegate = self;
    _diagnosticsTable.allowsMultipleSelection = NO;
    _diagnosticsTable.identifier = @"CsvDiagnosticsTable";
    _diagnosticsTable.usesAlternatingRowBackgroundColors = YES;
    struct DiagColumn {
        const char *identifier;
        const char *titleKey;
        int width;
    };
    for (const auto &column : {DiagColumn{"severity", "Table.Severity", 90},
                               DiagColumn{"code", "Table.Code", 70},
                               DiagColumn{"record", "Table.Record", 60},
                               DiagColumn{"character", "Table.Character", 70},
                               DiagColumn{"message", "Table.Message", 320}}) {
        NSTableColumn *tableColumn =
            [[NSTableColumn alloc] initWithIdentifier:@(column.identifier)];
        tableColumn.title = l10n::get(column.titleKey);
        tableColumn.width = column.width;
        [_diagnosticsTable addTableColumn:tableColumn];
    }
    NSScrollView *diagScroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    diagScroll.documentView = _diagnosticsTable;
    diagScroll.hasVerticalScroller = YES;
    diagScroll.hasHorizontalScroller = YES;
    diagScroll.autohidesScrollers = YES;
    diagScroll.borderType = NSNoBorder;

    _tabView = [[NSTabView alloc] initWithFrame:NSZeroRect];
    _tabView.translatesAutoresizingMaskIntoConstraints = NO;
    NSTabViewItem *tableItem = [[NSTabViewItem alloc] initWithIdentifier:@"table"];
    tableItem.label = l10n::get("Common.Table");
    tableItem.view = _tableScroll;
    NSTabViewItem *diagnosticsItem = [[NSTabViewItem alloc] initWithIdentifier:@"diagnostics"];
    diagnosticsItem.label = l10n::get("Diagnostics.InitialCount");
    diagnosticsItem.view = diagScroll;
    [_tabView addTabViewItem:tableItem];
    [_tabView addTabViewItem:diagnosticsItem];

    _statusLabel = makeLabel(@"");
    _statusLabel.translatesAutoresizingMaskIntoConstraints = NO;
    _statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;

    NSStackView *column = [NSStackView stackViewWithViews:@[
        strip1, strip2, strip3, strip4, _tabView, _statusLabel
    ]];
    column.orientation = NSUserInterfaceLayoutOrientationVertical;
    column.alignment = NSLayoutAttributeLeading;
    column.spacing = 4;
    column.edgeInsets = NSEdgeInsetsMake(6, 8, 6, 8);
    column.translatesAutoresizingMaskIntoConstraints = NO;
    [column setHuggingPriority:NSLayoutPriorityDefaultLow
                forOrientation:NSLayoutConstraintOrientationHorizontal];
    [_root addSubview:column];
    [_root addSubview:_noMatchesLabel];
    [NSLayoutConstraint activateConstraints:@[
        [column.topAnchor constraintEqualToAnchor:_root.topAnchor],
        [column.leadingAnchor constraintEqualToAnchor:_root.leadingAnchor],
        [column.trailingAnchor constraintEqualToAnchor:_root.trailingAnchor],
        [column.bottomAnchor constraintEqualToAnchor:_root.bottomAnchor],
        [_tabView.widthAnchor constraintEqualToAnchor:column.widthAnchor constant:-16],
        [_statusLabel.widthAnchor constraintEqualToAnchor:column.widthAnchor constant:-16],
        [_noMatchesLabel.centerXAnchor constraintEqualToAnchor:_tabView.centerXAnchor],
        [_noMatchesLabel.centerYAnchor constraintEqualToAnchor:_tabView.centerYAnchor],
    ]];
    [_tabView setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                       forOrientation:NSLayoutConstraintOrientationVertical];
    [self updateControlAvailability];
}

- (NSMenu *)buildContextMenu {
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"CSV"];
    menu.autoenablesItems = NO;
    [menu addItemWithTitle:l10n::get("Cell.Title")
                    action:@selector(onShowCellDetails:)
             keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Commands.Source")
                    action:@selector(onGoToSource:)
             keyEquivalent:@""]
        .target = self;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:l10n::get("Common.Copy") action:@selector(onMenuCopy:) keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Common.Cut") action:@selector(onMenuCut:) keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Common.Paste")
                    action:@selector(onMenuPaste:)
             keyEquivalent:@""]
        .target = self;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:l10n::get("Commands.Transform")
                    action:@selector(onShowTransforms:)
             keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Table.AddRow") action:@selector(onAddRow:) keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Table.DeleteRow")
                    action:@selector(onDeleteRows:)
             keyEquivalent:@""]
        .target = self;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:l10n::get("Summary.Title")
                    action:@selector(onShowSummary:)
             keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Filter.Title")
                    action:@selector(onShowDataView:)
             keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("View.Reset")
                    action:@selector(onResetView:)
             keyEquivalent:@""]
        .target = self;
    [menu addItemWithTitle:l10n::get("Common.Refresh")
                    action:@selector(onRefresh:)
             keyEquivalent:@""]
        .target = self;
    return menu;
}

// ───────────────────────────── State transitions ────────────────────────────

- (void)showBootstrapState {
    [self resetVisualTableContext];
    _metadataRows = {{l10n::getStd("Table.Status"),
                      l10n::getStd("Table.WaitingForTheActiveNotepadDocument")}};
    [self rebuildMetadataColumns];
    _statusLabel.stringValue = l10n::get("Table.PluginReadyReadingTheActiveEditorBuffer");
}

- (void)resetVisualTableContext {
    [_searchTimer invalidate];
    _searchTimer = nil;
    _searchResults.reset();
    _noMatchesLabel.hidden = YES;
    _editMode = NO;
    _session = nullptr;
    _model = nullptr;
    _snapshot.reset();
    _parseResult.reset();
    _projection.reset();
    _detectionResult.reset();
    _lastViewResult.reset();
    _delimiterWasAutomatic = false;
    _sortColumnIndex.reset();
    _sortDirection = CsvTableSortDirection::None;
    _dataView = CsvDataViewDefinition();
    _viewRows.clear();
    _editRows.clear();
    _metadataMode = true;
    _metadataRows.clear();
    _currentColumn = -1;

    _updatingControls = YES;
    _searchField.stringValue = @"";
    [_searchColumnPopup removeAllItems];
    [_searchColumnPopup addItemWithTitle:l10n::get("Search.AllColumns")];
    _updatingControls = NO;

    _diagnostics.clear();
    [self populateDiagnostics];
    [self updateControlAvailability];
}

- (void)loadActiveDocument {
    const int generation = ++_loadGeneration;
    std::string error;
    auto snapshot = csvhost::readActiveDocument(error);
    if (!snapshot.has_value()) {
        [self resetVisualTableContext];
        _metadataRows = {{l10n::getStd("Table.SnapshotError"), error}};
        [self rebuildMetadataColumns];
        _statusLabel.stringValue =
            l10n::get("Table.ActiveDocumentSnapshotFailedNoEditorContentWas");
        return;
    }

    CsvTableBuildOptions options;
    options.delimiterOverride = [self selectedDelimiterOverride];
    options.headerMode = [self selectedHeaderMode];
    options.maximumRows = kMaximumDisplayedRows;
    options.maximumColumns = kMaximumDisplayedColumns;
    options.maximumCells = kMaximumDisplayedCells;

    // Show the loading state, then build in the background (generation-guarded).
    [self resetVisualTableContext];
    _metadataRows = {
        {l10n::getStd("Table.Document"), snapshot->displayName},
        {l10n::getStd("Table.Status"),
         l10n::getStd("Table.ParsingAndPreparingABoundedVisualTableIn")}};
    [self rebuildMetadataColumns];
    _statusLabel.stringValue = l10n::format(
        "Table.LoadingCSVDataInTheBackgroundNotepadRemains", @[ str(snapshot->displayName) ]);

    const ActiveDocumentSnapshot snapshotCopy = *snapshot;
    __weak CsvGridPanelController *weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        CsvTableBuildResult buildResult;
        std::string buildError;
        bool failed = false;
        try {
            buildResult = CsvTableBuilder::build(snapshotCopy.text, options);
        } catch (const CsvError &e) {
            failed = true;
            buildError = e.what();
        } catch (const std::exception &e) {
            failed = true;
            buildError = e.what();
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            CsvGridPanelController *strongSelf = weakSelf;
            if (strongSelf == nil) return;
            [strongSelf presentBuildGeneration:generation
                                      snapshot:snapshotCopy
                                        result:buildResult
                                        failed:failed
                                         error:buildError];
        });
    });
}

- (void)presentBuildGeneration:(int)generation
                      snapshot:(const ActiveDocumentSnapshot &)snapshot
                        result:(const CsvTableBuildResult &)buildResult
                        failed:(bool)failed
                         error:(const std::string &)error {
    if (generation != _loadGeneration) return;
    if (failed) {
        [self resetVisualTableContext];
        _metadataRows = {{l10n::getStd("Table.TableError"), error}};
        [self rebuildMetadataColumns];
        _statusLabel.stringValue = l10n::get("Table.TheVisualTableCouldNotBeProducedThe");
        return;
    }
    switch (buildResult.status) {
        case CsvTableBuildStatus::Empty:
            [self resetVisualTableContext];
            _metadataMode = false;
            [self rebuildTableColumnsEmpty];
            _statusLabel.stringValue = l10n::format("Table.EmptyEditorBufferNoCSVRecordsToDisplay",
                                                    @[ str(snapshot.displayName) ]);
            return;
        case CsvTableBuildStatus::DelimiterSelectionRequired: {
            [self resetVisualTableContext];
            _detectionResult = buildResult.detectionResult;
            std::string scores;
            for (const auto &candidate : _detectionResult->candidates) {
                if (!scores.empty()) scores += ", ";
                scores += CsvDialect{candidate.delimiter}.delimiterDisplayName() + "=" +
                          std::to_string(candidate.score);
            }
            _metadataRows = {
                {l10n::getStd("Table.Document"), snapshot.displayName},
                {l10n::getStd("Table.AutomaticDetection"),
                 l10n::getStd("Table.NoReliableDelimiterCouldBeSelectedSafely")},
                {l10n::getStd("Table.Confidence"),
                 [self confidenceText:_detectionResult->confidence]},
                {l10n::getStd("Table.CandidateScores"), scores},
                {l10n::getStd("Table.Action"),
                 l10n::getStd("Table.ChooseCommaSemicolonOrTabFromTheDelimiter")}};
            [self rebuildMetadataColumns];
            _diagnostics = _detectionResult->diagnostics;
            [self populateDiagnostics];
            _statusLabel.stringValue =
                l10n::format("Table.AutomaticDelimiterDetectionIsNotReliableManualSelection",
                             @[ str(snapshot.displayName) ]);
            return;
        }
        case CsvTableBuildStatus::Ready:
            break;
    }

    [self resetVisualTableContext];
    _metadataMode = false;
    _snapshot = snapshot;
    _parseResult = buildResult.parseResult;
    _projection = buildResult.projection;
    _detectionResult = buildResult.detectionResult;
    _delimiterWasAutomatic = buildResult.delimiterWasAutomatic;

    _diagnostics.clear();
    if (_detectionResult.has_value())
        _diagnostics.insert(_diagnostics.end(), _detectionResult->diagnostics.begin(),
                            _detectionResult->diagnostics.end());
    _diagnostics.insert(_diagnostics.end(), _parseResult->diagnostics.begin(),
                        _parseResult->diagnostics.end());
    [self populateDiagnostics];
    [self rebuildTableColumns];
    [self populateSearchColumns];
    [self applyCurrentView];
    [self updateControlAvailability];
}

// ───────────────────────────── Selected options ─────────────────────────────

- (std::optional<char>)selectedDelimiterOverride {
    switch (_delimiterPopup.indexOfSelectedItem) {
        case 1: return ',';
        case 2: return ';';
        case 3: return '\t';
        default: return std::nullopt;
    }
}

- (CsvHeaderMode)selectedHeaderMode {
    return _headerPopup.indexOfSelectedItem == 1 ? CsvHeaderMode::NoHeader
                                                 : CsvHeaderMode::FirstRecord;
}

- (std::string)confidenceText:(CsvDelimiterConfidence)confidence {
    switch (confidence) {
        case CsvDelimiterConfidence::High: return l10n::getStd("Messages.High");
        case CsvDelimiterConfidence::Medium: return l10n::getStd("Messages.Medium");
        case CsvDelimiterConfidence::Low: return l10n::getStd("Messages.Low");
        case CsvDelimiterConfidence::None: return l10n::getStd("Messages.None");
    }
    return l10n::getStd("Messages.Unknown");
}

// ───────────────────────────── Columns & rows ───────────────────────────────

- (void)removeAllTableColumns {
    while (_table.tableColumns.count > 0)
        [_table removeTableColumn:_table.tableColumns.lastObject];
}

- (void)rebuildMetadataColumns {
    _metadataMode = true;
    [self removeAllTableColumns];
    NSTableColumn *property = [[NSTableColumn alloc] initWithIdentifier:@"property"];
    property.title = l10n::get("Table.Property");
    property.width = 160;
    NSTableColumn *value = [[NSTableColumn alloc] initWithIdentifier:@"value"];
    value.title = l10n::get("Common.Value");
    value.width = 420;
    [_table addTableColumn:property];
    [_table addTableColumn:value];
    [_table reloadData];
}

- (void)rebuildTableColumnsEmpty {
    [self removeAllTableColumns];
    [_table reloadData];
}

- (void)rebuildTableColumns {
    [self removeAllTableColumns];
    if (!_projection.has_value()) return;
    NSTableColumn *indicator = [[NSTableColumn alloc] initWithIdentifier:@"#"];
    indicator.title = @"#";
    indicator.width = 46;
    indicator.minWidth = 30;
    [_table addTableColumn:indicator];
    const auto weights = CsvColumnFillWeightCalculator::calculate(*_projection);
    for (const auto &column : _projection->columns) {
        NSTableColumn *tableColumn = [[NSTableColumn alloc]
            initWithIdentifier:[NSString stringWithFormat:@"c%d", column.index]];
        const std::string name =
            column.isGeneratedName
                ? l10n::getStd("Common.Column") + " " + std::to_string(column.index + 1)
                : column.name;
        tableColumn.title = str(name);
        tableColumn.width =
            std::max(90.0, static_cast<double>(weights[static_cast<size_t>(column.index)]) * 7.0);
        tableColumn.minWidth = 60;
        [_table addTableColumn:tableColumn];
    }
}

- (void)populateSearchColumns {
    _updatingControls = YES;
    [_searchColumnPopup removeAllItems];
    [_searchColumnPopup addItemWithTitle:l10n::get("Search.AllColumns")];
    if (_projection.has_value()) {
        for (const auto &column : _projection->columns) {
            const std::string name =
                column.isGeneratedName
                    ? l10n::getStd("Common.Column") + " " + std::to_string(column.index + 1)
                    : column.name;
            [_searchColumnPopup addItemWithTitle:str(name)];
        }
    }
    [_searchColumnPopup selectItemAtIndex:0];
    _updatingControls = NO;
}

- (void)populateDiagnostics {
    NSString *label = l10n::format("Table.Diagnostics",
                                   @[ num(static_cast<long long>(_diagnostics.size())) ]);
    [_tabView tabViewItemAtIndex:1].label = label;
    _diagnosticsButton.title = label;
    [_diagnosticsTable reloadData];
}

// ───────────────────────────── View building ────────────────────────────────

- (void)applyCurrentView {
    [_searchTimer invalidate];
    _searchTimer = nil;
    _searchResults.reset();
    if (!_projection.has_value() || !_snapshot.has_value() || !_parseResult.has_value()) {
        [_table reloadData];
        return;
    }
    if (_editMode && _model != nullptr) {
        _editRows = _model->getVisibleRows();
        _viewRows.clear();
        [_table reloadData];
        [self updateSearchSummary];
        [self updateDirtyIndicators];
        return;
    }

    std::optional<int> searchColumnIndex;
    if (_searchColumnPopup.indexOfSelectedItem > 0)
        searchColumnIndex = static_cast<int>(_searchColumnPopup.indexOfSelectedItem) - 1;

    CsvTableViewOptions options;
    options.searchText = std::string(_searchField.stringValue.UTF8String ?: "");
    options.searchColumnIndex = searchColumnIndex;
    options.sortColumnIndex = _sortColumnIndex;
    options.sortDirection = _sortDirection;
    options.dataView = _dataView;
    CsvTableViewResult view;
    try {
        view = CsvTableViewBuilder::build(*_projection, options);
    } catch (const CsvError &) {
        // A stale data view after a schema change: reset the rules.
        _dataView = CsvDataViewDefinition();
        options.dataView = _dataView;
        view = CsvTableViewBuilder::build(*_projection, options);
    }
    _lastViewResult = view;
    _viewRows = view.rows;
    _editRows.clear();
    [_table reloadData];
    _searchResults = CsvCellSearchIndex::create(view);
    if (_searchResults->count() > 0) [self selectSearchResult:0];
    [self updateSearchSummary];
    [self updateSortIndicators];
    [self updateDirtyIndicators];
    [self updateStatus];
}

- (int)displayedRowCount {
    if (_metadataMode) return static_cast<int>(_metadataRows.size());
    return _editMode ? static_cast<int>(_editRows.size()) : static_cast<int>(_viewRows.size());
}

// ─────────────────────── NSTableView data source/delegate ───────────────────

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
    if (tableView == _diagnosticsTable) return static_cast<NSInteger>(_diagnostics.size());
    return [self displayedRowCount];
}

- (NSString *)diagnosticText:(const CsvDiagnostic &)diagnostic {
    const std::string &code = diagnostic.code;
    if (code == diag::UnexpectedQuoteInUnquotedField)
        return l10n::get("Messages.AQuoteAppearedInsideAnUnquotedField");
    if (code == diag::UnexpectedCharacterAfterClosingQuote)
        return l10n::get("Messages.UnexpectedCharactersFollowedAClosingQuote");
    if (code == diag::UnterminatedQuotedField)
        return l10n::get("Messages.TheFinalQuotedFieldWasNotTerminatedBefore");
    if (code == diag::InconsistentFieldCount) {
        if (diagnostic.actualFieldCount.has_value() && diagnostic.expectedFieldCount.has_value())
            return l10n::format("Messages.RecordHasFieldsExpectedBasedOnTheSampled", @[
                num(*diagnostic.actualFieldCount), num(*diagnostic.expectedFieldCount)
            ]);
        return l10n::get("Messages.TheNumberOfFieldsDiffersFromTheOther");
    }
    if (code == diag::LeadingBomRemoved)
        return l10n::get("Messages.ALeadingByteOrderMarkWasExcludedFrom");
    if (code == diag::LowDelimiterConfidence)
        return l10n::get("Messages.TheSuggestedDelimiterHasLowConfidenceCheckThe");
    if (code == diag::NoReliableDelimiter)
        return l10n::get("Messages.NoSupportedDelimiterProducedASufficientlyReliableMulti");
    if (code == diag::AmbiguousDelimiter)
        return l10n::get("Messages.TwoDelimiterCandidatesHaveSimilarScoresCheckThe");
    return l10n::format("Messages.DiagnosticCode", @[ str(code) ]);
}

- (NSView *)tableView:(NSTableView *)tableView
    viewForTableColumn:(NSTableColumn *)tableColumn
                   row:(NSInteger)row {
    NSTextField *field = [tableView makeViewWithIdentifier:@"CsvCell" owner:self];
    if (field == nil) {
        field = [[NSTextField alloc] initWithFrame:NSZeroRect];
        field.identifier = @"CsvCell";
        field.bordered = NO;
        field.drawsBackground = NO;
        field.bezeled = NO;
        field.editable = NO;
        field.lineBreakMode = NSLineBreakByTruncatingTail;
        field.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
        field.delegate = self;
    }
    field.editable = NO;
    field.drawsBackground = NO;
    field.textColor = [NSColor labelColor];
    field.tag = -1;

    if (tableView == _diagnosticsTable) {
        if (row < 0 || row >= static_cast<NSInteger>(_diagnostics.size())) return field;
        const CsvDiagnostic &diagnostic = _diagnostics[static_cast<size_t>(row)];
        NSString *identifier = tableColumn.identifier;
        if ([identifier isEqualToString:@"severity"]) {
            const char *key = diagnostic.severity == CsvDiagnosticSeverity::Error
                                  ? "Messages.Error"
                                  : diagnostic.severity == CsvDiagnosticSeverity::Warning
                                        ? "Messages.Warning"
                                        : "Messages.Information";
            field.stringValue = l10n::get(key);
        } else if ([identifier isEqualToString:@"code"]) {
            field.stringValue = str(diagnostic.code);
        } else if ([identifier isEqualToString:@"record"]) {
            field.stringValue =
                diagnostic.recordIndex.has_value() ? num(*diagnostic.recordIndex + 1) : @"";
        } else if ([identifier isEqualToString:@"character"]) {
            field.stringValue = num(diagnostic.characterOffset);
        } else {
            field.stringValue = [self diagnosticText:diagnostic];
            field.toolTip = field.stringValue;
        }
        return field;
    }

    if (_metadataMode) {
        if (row < 0 || row >= static_cast<NSInteger>(_metadataRows.size())) return field;
        const auto &metadata = _metadataRows[static_cast<size_t>(row)];
        field.stringValue =
            str([tableColumn.identifier isEqualToString:@"property"] ? metadata.first
                                                                     : metadata.second);
        field.toolTip = field.stringValue;
        return field;
    }

    NSString *identifier = tableColumn.identifier;
    const bool isIndicator = [identifier isEqualToString:@"#"];
    const int rowCount = [self displayedRowCount];
    if (row < 0 || row >= rowCount) return field;

    if (isIndicator) {
        field.textColor = [NSColor secondaryLabelColor];
        if (_editMode) {
            const CsvEditRowSnapshot &snapshot = _editRows[static_cast<size_t>(row)];
            if (snapshot.isInserted()) {
                field.stringValue =
                    l10n::format("Rows.NewPendingIdentifier", @[ num(-snapshot.id.value) ]);
                field.toolTip = l10n::format("Table.PendingInsertedRowNotYetApplied",
                                             @[ num(-snapshot.id.value) ]);
            } else {
                const int record = *snapshot.sourceRecordIndex();
                bool dirty = false;
                if (_session != nullptr)
                    for (int c = 0; c < _session->columnCount() && !dirty; c++)
                        dirty = _session->isCellDirty(record, c);
                field.stringValue =
                    [NSString stringWithFormat:@"%d%@", record + 1, dirty ? @" *" : @""];
                field.toolTip =
                    dirty ? l10n::format("Table.SourceLogicalRecordModifiedInThePendingEdit",
                                         @[ num(record + 1) ])
                          : l10n::format("Table.SourceLogicalRecord", @[ num(record + 1) ]);
            }
        } else {
            const CsvTableRow &viewRow = _viewRows[static_cast<size_t>(row)];
            field.stringValue = num(viewRow.sourceRecordIndex + 1);
            field.toolTip =
                l10n::format("Table.SourceLogicalRecord", @[ num(viewRow.sourceRecordIndex + 1) ]);
        }
        return field;
    }

    const int columnIndex = [[identifier substringFromIndex:1] intValue];
    const std::vector<std::string> &values = _editMode
                                                 ? _editRows[static_cast<size_t>(row)].values
                                                 : _viewRows[static_cast<size_t>(row)].values;
    if (columnIndex < 0 || columnIndex >= static_cast<int>(values.size())) return field;
    const std::string &value = values[static_cast<size_t>(columnIndex)];

    const bool dark = csvhost::isDarkModeEnabled();
    field.attributedStringValue = displayValue(
        value, _spacesButton.state == NSControlStateValueOn, dark, field.font,
        [NSColor labelColor]);
    field.toolTip = nil;

    // Search-match tint (read-only views only).
    if (!_editMode && _searchResults.has_value() &&
        _searchResults->findIndex(static_cast<int>(row), columnIndex) >= 0) {
        field.drawsBackground = YES;
        field.backgroundColor = dark ? [NSColor colorWithSRGBRed:0.55 green:0.45 blue:0.1 alpha:0.35]
                                     : [NSColor colorWithSRGBRed:1.0 green:0.93 blue:0.6 alpha:0.6];
    }

    if (_editMode) {
        field.editable = YES;
        field.stringValue = str(value);  // plain text while editable
        field.tag = row * 10000 + columnIndex;
    }
    return field;
}

- (void)tableViewSelectionDidChange:(NSNotification *)notification {
    if (notification.object == _table) [self updateControlAvailability];
}

- (void)onTableClicked:(id)sender {
    const NSInteger column = _table.clickedColumn;
    if (column > 0) _currentColumn = column > 0 ? static_cast<int>(column) - 1 : -1;
    [self updateSearchSummary];
    [self updateControlAvailability];
}

- (void)tableView:(NSTableView *)tableView
    didClickTableColumn:(NSTableColumn *)tableColumn {
    if (tableView != _table || _metadataMode || _editMode || !_projection.has_value()) return;
    if ([tableColumn.identifier isEqualToString:@"#"]) return;
    const int columnIndex = [[tableColumn.identifier substringFromIndex:1] intValue];
    if (!_dataView.sortKeys().empty())
        _dataView = CsvDataViewDefinition(_dataView.filters(), _dataView.combination());
    if (!_sortColumnIndex.has_value() || *_sortColumnIndex != columnIndex) {
        _sortColumnIndex = columnIndex;
        _sortDirection = CsvTableSortDirection::Ascending;
    } else {
        switch (_sortDirection) {
            case CsvTableSortDirection::Ascending:
                _sortDirection = CsvTableSortDirection::Descending;
                break;
            case CsvTableSortDirection::Descending:
                _sortDirection = CsvTableSortDirection::None;
                _sortColumnIndex.reset();
                break;
            default:
                _sortDirection = CsvTableSortDirection::Ascending;
                break;
        }
    }
    [self applyCurrentView];
}

- (void)updateSortIndicators {
    for (NSTableColumn *column in _table.tableColumns)
        [_table setIndicatorImage:nil inTableColumn:column];
    if (_editMode || !_lastViewResult.has_value() || !_lastViewResult->isSorted()) return;
    const int sortColumn = *_lastViewResult->sortColumnIndex;
    NSString *identifier = [NSString stringWithFormat:@"c%d", sortColumn];
    const NSInteger index = [_table columnWithIdentifier:identifier];
    if (index < 0) return;
    NSImage *image =
        [NSImage imageNamed:_lastViewResult->sortDirection == CsvTableSortDirection::Ascending
                                ? @"NSAscendingSortIndicator"
                                : @"NSDescendingSortIndicator"];
    [_table setIndicatorImage:image inTableColumn:_table.tableColumns[(NSUInteger)index]];
}

// In-cell editing commits through the structural model.
- (void)controlTextDidEndEditing:(NSNotification *)notification {
    NSTextField *field = notification.object;
    if (![field isKindOfClass:[NSTextField class]] || field.tag < 0 || !_editMode ||
        _model == nullptr)
        return;
    const long tag = field.tag;
    const long row = tag / 10000;
    const int columnIndex = static_cast<int>(tag % 10000);
    if (row < 0 || row >= static_cast<long>(_editRows.size())) return;
    const CsvEditRowId rowId = _editRows[static_cast<size_t>(row)].id;
    const std::string value(field.stringValue.UTF8String ?: "");
    try {
        _model->setCellValue(rowId, columnIndex, value);
        _editRows[static_cast<size_t>(row)].values[static_cast<size_t>(columnIndex)] = value;
    } catch (const CsvError &) {
        // Deleted/stale row: re-render.
        [self applyCurrentView];
        return;
    }
    [self updateDirtyIndicators];
}

// ───────────────────────────── Search behavior ──────────────────────────────

- (void)controlTextDidChange:(NSNotification *)notification {
    if (notification.object != _searchField || _updatingControls || _editMode ||
        !_projection.has_value())
        return;
    [_searchTimer invalidate];
    __weak CsvGridPanelController *weakSelf = self;
    _searchTimer = [NSTimer scheduledTimerWithTimeInterval:0.25
                                                   repeats:NO
                                                     block:^(NSTimer *) {
                                                         [weakSelf applyCurrentView];
                                                     }];
    [[NSRunLoop mainRunLoop] addTimer:_searchTimer forMode:NSRunLoopCommonModes];
}

- (BOOL)control:(NSControl *)control
               textView:(NSTextView *)textView
    doCommandBySelector:(SEL)commandSelector {
    if (control != _searchField) return NO;
    if (commandSelector == @selector(insertNewline:)) {
        [self handleReturnOnSearch:([NSEvent modifierFlags] & NSEventModifierFlagShift) != 0];
        return YES;
    }
    if (commandSelector == @selector(cancelOperation:)) {
        if (_searchField.stringValue.length > 0) {
            _searchField.stringValue = @"";
            [self applyCurrentView];
        } else {
            [_root.window makeFirstResponder:_table];
        }
        return YES;
    }
    return NO;
}

- (void)handleReturnOnSearch:(BOOL)backwards {
    if (_editMode || !_projection.has_value()) return;
    if (_searchTimer != nil) {
        [_searchTimer invalidate];
        _searchTimer = nil;
        [self applyCurrentView];
        if (_searchResults.has_value() && _searchResults->count() > 0)
            [self selectSearchResult:backwards ? _searchResults->count() - 1 : 0];
        return;
    }
    if (!_searchResults.has_value()) return;
    const int row = static_cast<int>(_table.selectedRow);
    [self selectSearchResult:_searchResults->moveFrom(row, _currentColumn, backwards)];
}

- (void)selectSearchResult:(int)index {
    if (!_searchResults.has_value() || index < 0 || index >= _searchResults->count()) return;
    const CsvSearchCell match = _searchResults->cells()[static_cast<size_t>(index)];
    if (match.rowIndex >= [self displayedRowCount]) return;
    _currentColumn = match.columnIndex;
    [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(match.rowIndex)]
        byExtendingSelection:NO];
    [_table scrollRowToVisible:match.rowIndex];
    [self updateSearchSummary];
}

- (void)updateSearchSummary {
    const bool hasQuery =
        !_editMode && _lastViewResult.has_value() && !_lastViewResult->effectiveSearchText.empty();
    NSString *text = @"";
    if (hasQuery) {
        const int total = _searchResults.has_value() ? _searchResults->count() : 0;
        if (total == 0) {
            text = l10n::get("Search.NoMatches");
        } else {
            const int row = static_cast<int>(_table.selectedRow);
            const int current =
                _searchResults.has_value() ? _searchResults->findIndex(row, _currentColumn) : -1;
            text = current >= 0 ? l10n::format("Search.Cells", @[ num(current + 1), num(total) ])
                                : l10n::format("Search.Cells2", @[ num(total) ]);
        }
    }
    _searchResultLabel.stringValue = text;
    _previousButton.enabled = _nextButton.enabled =
        hasQuery && _searchResults.has_value() && _searchResults->count() > 0;
    _noMatchesLabel.hidden = !(hasQuery && _lastViewResult.has_value() &&
                               _lastViewResult->isFiltered() &&
                               _lastViewResult->visibleRowCount() == 0);
}

- (void)onSearchColumnChanged:(id)sender {
    if (_updatingControls || _editMode || !_projection.has_value()) return;
    [self applyCurrentView];
}

- (void)onPreviousMatch:(id)sender { [self handleReturnOnSearch:YES]; }
- (void)onNextMatch:(id)sender { [self handleReturnOnSearch:NO]; }

// ─────────────────────────────── Commands ───────────────────────────────────

- (void)onRefresh:(id)sender {
    if (_editMode) {
        _statusLabel.stringValue = l10n::get("Host.RefreshIsDisabledWhileEditModeIsActive");
        return;
    }
    [self loadActiveDocument];
}

- (void)onDisplayOptionChanged:(id)sender {
    if (_editMode) return;
    _sortColumnIndex.reset();
    _sortDirection = CsvTableSortDirection::None;
    _dataView = CsvDataViewDefinition();
    [self loadActiveDocument];
}

- (void)onResetView:(id)sender {
    if (_editMode) return;
    [_searchTimer invalidate];
    _searchTimer = nil;
    _updatingControls = YES;
    _searchField.stringValue = @"";
    if (_searchColumnPopup.numberOfItems > 0) [_searchColumnPopup selectItemAtIndex:0];
    _updatingControls = NO;
    _sortColumnIndex.reset();
    _sortDirection = CsvTableSortDirection::None;
    _dataView = CsvDataViewDefinition();
    [self applyCurrentView];
}

- (void)onShowDiagnostics:(id)sender { [_tabView selectTabViewItemAtIndex:1]; }

- (void)onToggleSpaces:(id)sender { [_table reloadData]; }

- (BOOL)canStartEditMode {
    return _snapshot.has_value() && _parseResult.has_value() && _projection.has_value() &&
           _projection->columnCount() > 0 && !_parseResult->hasErrors() &&
           !_projection->isRowLimited &&
           _projection->displayedRowCount() == _projection->totalDataRecordCount;
}

- (BOOL)ensureEditSession {
    if (_session != nullptr && _model != nullptr) return YES;
    if (![self canStartEditMode]) return NO;
    _statusLabel.stringValue = l10n::get("Table.PreparingTheCompleteEditSession");
    try {
        _session = CsvEditSession::create(*_snapshot, *_parseResult, *_projection);
        _model = CsvRowEditModel::create(*_snapshot, *_parseResult, _session, *_projection);
        return YES;
    } catch (const CsvError &e) {
        _session = nullptr;
        _model = nullptr;
        _statusLabel.stringValue = str(e.what());
        return NO;
    }
}

- (void)onToggleEdit:(id)sender {
    if (_editMode) {
        if (_model != nullptr && _model->isDirty()) {
            _statusLabel.stringValue =
                l10n::get("Table.EditModeContainsPendingChangesUseApplyOr");
            return;
        }
        _editMode = NO;
        [self updateControlAvailability];
        [self applyCurrentView];
        return;
    }
    if (!_projection.has_value() || ![self ensureEditSession]) {
        _statusLabel.stringValue = l10n::get("Table.EditModeIsUnavailableForTheCurrentTable");
        return;
    }
    // Entering Edit restores the full table in source order; view filters off.
    [self onResetView:nil];
    _editMode = YES;
    [self updateControlAvailability];
    [self applyCurrentView];
}

- (BOOL)commitPendingEdit {
    NSWindow *window = _root.window;
    if (window.firstResponder != nil &&
        [window.firstResponder isKindOfClass:[NSTextView class]] &&
        [window fieldEditor:NO forObject:nil] == window.firstResponder)
        return [window makeFirstResponder:_table];
    return YES;
}

- (std::optional<CsvEditRowId>)currentRowId {
    const NSInteger row = _table.selectedRow >= 0 ? _table.selectedRow : _table.clickedRow;
    if (!_editMode || row < 0 || row >= static_cast<NSInteger>(_editRows.size()))
        return std::nullopt;
    return _editRows[static_cast<size_t>(row)].id;
}

- (void)onAddRow:(id)sender {
    if (!_editMode || _model == nullptr) return;
    if (![self commitPendingEdit]) {
        _statusLabel.stringValue = l10n::get("Table.TheActiveCellEditCouldNotBeCommitted");
        return;
    }
    CsvEditRowId insertedId;
    auto anchor = [self currentRowId];
    try {
        insertedId = anchor.has_value() ? _model->insertRowAfter(*anchor) : _model->appendRow();
    } catch (const CsvError &e) {
        _statusLabel.stringValue = str(e.what());
        return;
    }
    [self applyCurrentView];
    for (size_t i = 0; i < _editRows.size(); i++) {
        if (_editRows[i].id == insertedId) {
            [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:i] byExtendingSelection:NO];
            [_table scrollRowToVisible:static_cast<NSInteger>(i)];
            break;
        }
    }
    _statusLabel.stringValue = l10n::get("Table.ANewRowWasAddedToThePending");
}

- (void)onDeleteRows:(id)sender {
    if (!_editMode || _model == nullptr) return;
    if (![self commitPendingEdit]) {
        _statusLabel.stringValue = l10n::get("Table.TheActiveCellEditCouldNotBeCommitted2");
        return;
    }
    NSIndexSet *selected = _table.selectedRowIndexes;
    if (selected.count == 0) return;
    __block std::vector<CsvEditRowId> targets;
    [selected enumerateIndexesUsingBlock:^(NSUInteger index, BOOL *) {
        if (index < _editRows.size()) targets.push_back(_editRows[index].id);
    }];
    const NSInteger preferredIndex = static_cast<NSInteger>(selected.firstIndex);
    CsvBatchDeleteResult result;
    try {
        result = deleteRows(*_model, targets);
    } catch (const CsvError &) {
        _statusLabel.stringValue = l10n::get("Table.TheSelectedRowSetIsNoLongerValid");
        return;
    }
    if (!result.hasChanges()) {
        [self updateDirtyIndicators];
        _statusLabel.stringValue =
            l10n::get("Table.TheSelectedRowsWereAlreadyDeletedNoAdditional");
        return;
    }
    [self applyCurrentView];
    if ([self displayedRowCount] > 0) {
        const NSInteger select =
            std::min<NSInteger>(preferredIndex, [self displayedRowCount] - 1);
        [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(select)]
            byExtendingSelection:NO];
    }
    if (result.deletedSourceRowCount > 0 && result.cancelledInsertedRowCount > 0)
        _statusLabel.stringValue =
            l10n::format("Table.SourceRowsAreMarkedForDeletionAndInserted",
                         @[ num(result.deletedSourceRowCount),
                            num(result.cancelledInsertedRowCount) ]);
    else if (result.deletedSourceRowCount > 1)
        _statusLabel.stringValue = l10n::format("Table.SourceRowsAreMarkedForDeletionApplyWrites",
                                                @[ num(result.deletedSourceRowCount) ]);
    else if (result.deletedSourceRowCount == 1)
        _statusLabel.stringValue = l10n::get("Table.TheSourceRowIsMarkedForDeletionApply");
    else if (result.cancelledInsertedRowCount == 1)
        _statusLabel.stringValue = l10n::get("Table.TheNewlyInsertedRowWasRemovedFromThe");
    else
        _statusLabel.stringValue = l10n::format("Table.NewlyInsertedRowsWereRemovedFromThePending",
                                                @[ num(result.cancelledInsertedRowCount) ]);
}

- (void)onRevertAll:(id)sender {
    if (!_editMode || _model == nullptr) return;
    (void)[self commitPendingEdit];
    _model->revertAll();
    [self applyCurrentView];
    _statusLabel.stringValue = l10n::get("Table.AllPendingCellAndRowEditsWereReverted");
}

- (void)onApply:(id)sender {
    if (!_editMode || _model == nullptr) return;
    if (![self commitPendingEdit]) {
        _statusLabel.stringValue = l10n::get("Table.TheActiveCellEditCouldNotBeCommitted3");
        return;
    }
    if (!_model->isDirty()) {
        _statusLabel.stringValue = l10n::get("Table.NothingToApplyTheEditSessionContainsNo");
        [self updateDirtyIndicators];
        return;
    }
    std::string error;
    auto current = csvhost::readActiveDocument(error);
    if (!current.has_value()) {
        _statusLabel.stringValue =
            l10n::get("Table.ApplyFailedTheEditSessionRemainsOpenVerify");
        return;
    }
    CsvEditorApplyResult result;
    try {
        result = csvhost::applyModel(*_model, *current);
    } catch (const std::exception &) {
        _statusLabel.stringValue =
            l10n::get("Table.ApplyFailedTheEditSessionRemainsOpenVerify");
        return;
    }
    if (result.wasApplied()) {
        const bool selectionRestored = result.selectionRestored;
        _editMode = NO;
        [self loadActiveDocument];
        if (!selectionRestored)
            _statusLabel.stringValue = l10n::get("Host.TheCSVChangesWereAppliedSuccessfullyButThe");
        return;
    }
    switch (result.status) {
        case CsvEditorApplyStatus::DocumentIdentityChanged:
            _statusLabel.stringValue =
                l10n::get("Table.ApplyBlockedAnotherNotepadDocumentIsActiveReturn");
            break;
        case CsvEditorApplyStatus::CodePageChanged:
            _statusLabel.stringValue = l10n::get("Table.ApplyBlockedTheEditorCodePageChangedAfter");
            break;
        case CsvEditorApplyStatus::ContentChanged:
            _statusLabel.stringValue = l10n::get("Table.ApplyBlockedTheEditorBufferChangedAfterEdit");
            break;
        case CsvEditorApplyStatus::NoChanges:
            _statusLabel.stringValue = l10n::get("Table.NothingToApplyTheEditSessionContainsNo");
            break;
        case CsvEditorApplyStatus::EncodingWriteNotEnabled: {
            NSString *codePage =
                l10n::format("Host.ScintillaCodePage",
                             @[ num(result.encodingPreflight.has_value()
                                        ? result.encodingPreflight->codePage
                                        : 0) ]);
            _statusLabel.stringValue =
                l10n::format("Host.ApplyIsNotYetEnabledForNoEditor", @[ codePage ]);
            break;
        }
        case CsvEditorApplyStatus::UnsupportedCodePage:
            _statusLabel.stringValue = l10n::format(
                "Host.ApplyIsBlockedBecauseHasNoExplicitSupported",
                @[ l10n::get("Host.TheCurrentEditorCodePage") ]);
            break;
        case CsvEditorApplyStatus::TextNotRepresentable:
            _statusLabel.stringValue = l10n::format(
                "Host.ApplyIsBlockedBecauseThePendingReplacementCannot",
                @[ l10n::get("Host.TheCurrentEditorCodePage") ]);
            break;
        case CsvEditorApplyStatus::EncodingRoundTripMismatch:
            _statusLabel.stringValue = l10n::format(
                "Host.ApplyIsBlockedBecauseStrictEncodingValidationFor",
                @[ l10n::get("Host.TheCurrentEditorCodePage") ]);
            break;
        default:
            _statusLabel.stringValue =
                l10n::get("Table.ApplyWasNotCompletedNoAutomaticOverwriteWas");
            break;
    }
}

// ───────────────────────── Clipboard (grid rectangle) ───────────────────────

- (BOOL)canCopy {
    return !_metadataMode && [self displayedRowCount] > 0 && _table.selectedRowIndexes.count > 0;
}

- (BOOL)canCutPaste { return _editMode && _model != nullptr && [self canCopy]; }

- (std::vector<std::vector<std::string>>)selectedRectangle {
    __block std::vector<std::vector<std::string>> rows;
    NSIndexSet *selected = _table.selectedRowIndexes;
    [selected enumerateIndexesUsingBlock:^(NSUInteger index, BOOL *) {
        const std::vector<std::string> &values =
            _editMode ? _editRows[index].values : _viewRows[index].values;
        rows.push_back(values);
    }];
    return rows;
}

- (void)copySelection:(id)sender {
    if (![self canCopy]) return;
    const auto rows = [self selectedRectangle];
    std::string tsv;
    for (size_t r = 0; r < rows.size(); r++) {
        if (r > 0) tsv += "\r\n";
        for (size_t c = 0; c < rows[r].size(); c++) {
            if (c > 0) tsv.push_back('\t');
            tsv += rows[r][c];
        }
    }
    NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
    [pasteboard clearContents];
    [pasteboard setString:str(tsv) forType:NSPasteboardTypeString];
}

- (void)cutSelection:(id)sender {
    if (![self canCutPaste]) return;
    [self copySelection:sender];
    NSIndexSet *selected = _table.selectedRowIndexes;
    [selected enumerateIndexesUsingBlock:^(NSUInteger index, BOOL *) {
        if (index >= _editRows.size()) return;
        const CsvEditRowId rowId = _editRows[index].id;
        for (int c = 0; c < _model->columnCount(); c++) {
            try {
                _model->setCellValue(rowId, c, "");
            } catch (const CsvError &) {
            }
        }
    }];
    [self applyCurrentView];
}

- (void)pasteClipboard:(id)sender {
    if (![self canCutPaste]) return;
    NSString *clipboard =
        [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
    if (clipboard == nil) return;
    CsvClipboardMatrix matrix;
    try {
        matrix = CsvClipboardMatrix::parse(std::string(clipboard.UTF8String ?: ""));
    } catch (const CsvError &e) {
        _statusLabel.stringValue = str(e.what());
        return;
    }
    // Anchor at the first selected row and the current (last clicked) column;
    // a single-cell clipboard broadcasts over the selected rows × current column.
    NSIndexSet *selected = _table.selectedRowIndexes;
    if (selected.count == 0) return;
    const int startRow = static_cast<int>(selected.firstIndex);
    const int startColumn = std::max(0, _currentColumn);
    std::vector<CsvEditRowId> orderedIds;
    for (const auto &row : _editRows) orderedIds.push_back(row.id);
    int targetRows = matrix.rowCount();
    int targetColumns = matrix.columnCount();
    if (matrix.isSingleCell()) {
        targetRows = static_cast<int>(selected.count);
        targetColumns = 1;
    }
    auto plan = CsvClipboardPastePlan::create(*_model, orderedIds, startRow, startColumn,
                                              targetRows, targetColumns, matrix);
    if (!plan.isReady()) {
        _statusLabel.stringValue = l10n::get("Messages.TheOperationCouldNotBeCompletedCheckThe");
        return;
    }
    try {
        plan.apply(*_model);
    } catch (const CsvError &e) {
        _statusLabel.stringValue = str(e.what());
        return;
    }
    [self applyCurrentView];
}

- (void)onMenuCopy:(id)sender { [self copySelection:sender]; }
- (void)onMenuCut:(id)sender { [self cutSelection:sender]; }
- (void)onMenuPaste:(id)sender { [self pasteClipboard:sender]; }

// ───────────────────────────── Data tool dialogs ────────────────────────────

- (void)showDataViewDialog { [self onShowDataView:nil]; }
- (void)showColumnSummary { [self onShowSummary:nil]; }
- (void)showCellDetails { [self onShowCellDetails:nil]; }

- (void)onShowDataView:(id)sender {
    if (_editMode || !_projection.has_value()) {
        _statusLabel.stringValue = l10n::get("DataTools.FilterAndSortRequiresAReadyReadOnly");
        return;
    }
    if (_searchTimer != nil) [self applyCurrentView];
    std::vector<CsvSortKey> keys = _dataView.sortKeys();
    if (keys.empty() && _sortColumnIndex.has_value() &&
        _sortDirection != CsvTableSortDirection::None)
        keys.push_back(CsvSortKey(*_sortColumnIndex, _sortDirection));
    CsvDataViewDefinition draft(_dataView.filters(), _dataView.combination(), keys);
    std::optional<int> searchColumn;
    if (_searchColumnPopup.indexOfSelectedItem > 0)
        searchColumn = static_cast<int>(_searchColumnPopup.indexOfSelectedItem) - 1;
    auto result = csvdlg::runDataViewDialog(
        *_projection, draft, std::string(_searchField.stringValue.UTF8String ?: ""), searchColumn,
        _root.window);
    if (!result.has_value()) return;
    _dataView = *result;
    _sortColumnIndex.reset();
    _sortDirection = CsvTableSortDirection::None;
    [self applyCurrentView];
}

- (void)onShowSummary:(id)sender {
    if (_editMode || !_projection.has_value() || _projection->columnCount() == 0) {
        _statusLabel.stringValue = l10n::get("DataTools.ColumnSummaryRequiresAReadyReadOnlyTable");
        return;
    }
    if (_searchTimer != nil) [self applyCurrentView];
    if (!_lastViewResult.has_value()) return;
    int column = _currentColumn;
    if (column < 0 || column >= _projection->columnCount()) column = 0;
    csvdlg::runColumnSummaryDialog(*_projection, *_lastViewResult, column, _root.window);
}

- (void)onShowCellDetails:(id)sender {
    if (_searchTimer != nil) [self applyCurrentView];
    const NSInteger row = _table.selectedRow >= 0 ? _table.selectedRow : _table.clickedRow;
    const int column = _currentColumn;
    if (_metadataMode || row < 0 || row >= [self displayedRowCount] || column < 0 ||
        !_projection.has_value() || column >= _projection->columnCount()) {
        _statusLabel.stringValue = l10n::get("Cell.SelectCell");
        return;
    }
    if (![self commitPendingEdit]) return;
    const bool editable = _editMode && _model != nullptr;
    std::string before;
    std::string rowName;
    CsvEditRowId rowId{};
    if (editable) {
        const CsvEditRowSnapshot &snapshot = _editRows[static_cast<size_t>(row)];
        rowId = snapshot.id;
        before = _model->getRow(rowId).values[static_cast<size_t>(column)];
        rowName = snapshot.isInserted()
                      ? l10n::format("Rows.NewIdentifier", @[ num(-rowId.value) ]).UTF8String
                      : std::to_string(*snapshot.sourceRecordIndex() + 1);
    } else {
        const CsvTableRow &viewRow = _viewRows[static_cast<size_t>(row)];
        before = viewRow.values[static_cast<size_t>(column)];
        rowName = std::to_string(viewRow.sourceRecordIndex + 1);
    }
    if (static_cast<long>(utf16Length(before)) > CsvCellTextCodec::kMaximumValueLength) {
        _statusLabel.stringValue =
            l10n::format("Cell.TooLarge", @[ num(CsvCellTextCodec::kMaximumValueLength) ]);
        return;
    }
    const std::string location =
        std::string(l10n::format("Cell.Location",
                                 @[ str(rowName), num(column + 1) ]).UTF8String);
    auto result = csvdlg::runCellDetailsDialog(before, location, editable, _root.window);
    if (!result.has_value() || !editable) return;
    try {
        auto change = CsvCellValueChange::create(*_model, rowId, column, *result);
        if (!change.apply(*_model)) return;
        [self applyCurrentView];
        _statusLabel.stringValue = l10n::get("Cell.ChangeStaged");
    } catch (const CsvError &) {
        _statusLabel.stringValue = l10n::get("Cell.ContextChanged");
    }
}

- (void)onShowTransforms:(id)sender {
    if (!_editMode || _model == nullptr || ![self commitPendingEdit]) return;
    // Scope sources: selected rows (as "selected cells") and the current column.
    __block std::vector<CsvEditRowId> collectedIds;
    NSIndexSet *selected = _table.selectedRowIndexes;
    [selected enumerateIndexesUsingBlock:^(NSUInteger index, BOOL *) {
        if (index < _editRows.size()) collectedIds.push_back(_editRows[index].id);
    }];
    const std::vector<CsvEditRowId> selectedIds = collectedIds;
    const int currentColumn = _currentColumn;
    auto model = _model;
    auto targetsFor = [model, selectedIds, currentColumn](csv::CsvTransformScope scope) {
        std::vector<CsvCellAddress> addresses;
        if (scope == csv::CsvTransformScope::CurrentColumn &&
            (currentColumn < 0 || currentColumn >= model->columnCount()))
            throw CsvError(l10n::getStd("Transform.SelectACSVDataColumn"));
        for (const auto &row : model->getVisibleRows()) {
            for (int column = 0; column < model->columnCount(); column++) {
                const bool selectedRow =
                    std::find(selectedIds.begin(), selectedIds.end(), row.id) !=
                    selectedIds.end();
                if (scope == csv::CsvTransformScope::AllDataCells ||
                    (scope == csv::CsvTransformScope::CurrentColumn && column == currentColumn) ||
                    (scope == csv::CsvTransformScope::SelectedCells && selectedRow))
                    addresses.push_back({row.id, column});
            }
        }
        return addresses;
    };
    const bool showSpaces = _spacesButton.state == NSControlStateValueOn;
    const int applied = csvdlg::runTransformDialog(*_model, targetsFor, showSpaces, _root.window);
    if (applied > 0) {
        [self applyCurrentView];
        _statusLabel.stringValue =
            l10n::format("Transform.TransformedCellsInThePendingEditSessionUse",
                         @[ num(applied) ]);
    }
}

- (void)onGoToSource:(id)sender {
    if (_metadataMode || !_snapshot.has_value() || !_parseResult.has_value()) {
        _statusLabel.stringValue = l10n::get("Source.GoToSourceIsUnavailableUntilTheCurrent");
        return;
    }
    const NSInteger row = _table.selectedRow >= 0 ? _table.selectedRow : _table.clickedRow;
    if (row < 0 || row >= [self displayedRowCount]) {
        _statusLabel.stringValue = l10n::get("Source.GoToSourceRequiresACurrentCSVRow");
        return;
    }
    std::optional<int> sourceRecordIndex;
    if (_editMode) {
        const CsvEditRowSnapshot &snapshot = _editRows[static_cast<size_t>(row)];
        sourceRecordIndex = snapshot.sourceRecordIndex();
        if (!sourceRecordIndex.has_value()) {
            _statusLabel.stringValue = l10n::get("Source.ThisPendingInsertedRowHasNoSourceLocation");
            return;
        }
    } else {
        sourceRecordIndex = _viewRows[static_cast<size_t>(row)].sourceRecordIndex;
    }
    std::optional<int> column;
    if (_currentColumn >= 0) column = _currentColumn;

    std::string error;
    auto current = csvhost::readActiveDocument(error);
    if (!current.has_value()) {
        _statusLabel.stringValue = l10n::get("Source.GoToSourceFailedTheActiveNotepadBuffer");
        return;
    }
    CsvSourceNavigationPlan plan;
    try {
        plan = CsvSourceNavigationPlanner::create(*_snapshot, *current, *_parseResult,
                                                  {*sourceRecordIndex, column});
        if (plan.status == CsvSourceNavigationStatus::SourceColumnUnavailable &&
            column.has_value())
            plan = CsvSourceNavigationPlanner::create(*_snapshot, *current, *_parseResult,
                                                      {*sourceRecordIndex, std::nullopt});
    } catch (const CsvError &) {
        _statusLabel.stringValue = l10n::get("Source.GoToSourceBlockedBecauseTheRetainedParse");
        return;
    }
    if (!plan.isReady()) {
        const char *key = "Source.GoToSourceWasNotCompletedNoDocument";
        switch (plan.status) {
            case CsvSourceNavigationStatus::DocumentIdentityChanged:
                key = "Source.GoToSourceBlockedAnotherNotepadDocumentIs";
                break;
            case CsvSourceNavigationStatus::CodePageChanged:
                key = "Source.GoToSourceBlockedTheEditorCodePage";
                break;
            case CsvSourceNavigationStatus::ContentChanged:
                key = "Source.GoToSourceBlockedTheActiveEditorContent";
                break;
            case CsvSourceNavigationStatus::UnsupportedCodePage:
                key = "Source.GoToSourceBlockedTheCurrentScintillaCode";
                break;
            case CsvSourceNavigationStatus::EditorByteLengthMismatch:
                key = "Source.GoToSourceBlockedStrictEncodedLengthDoes";
                break;
            case CsvSourceNavigationStatus::PositionEncodingFailed:
                key = "Source.GoToSourceBlockedTheSourceCharacterSpan";
                break;
            case CsvSourceNavigationStatus::SourceRecordUnavailable:
                key = "Source.GoToSourceBlockedTheSourceLogicalRecord";
                break;
            case CsvSourceNavigationStatus::SourceColumnUnavailable:
                key = "Source.GoToSourceBlockedTheSelectedProjectedCell";
                break;
            default: break;
        }
        _statusLabel.stringValue = l10n::get(key);
        return;
    }
    csvhost::setEditorSelection(plan.anchorBytePosition, plan.caretBytePosition);
    _statusLabel.stringValue =
        plan.address.columnIndex.has_value()
            ? l10n::format("Source.SelectedSourceRecordColumnInNotepad",
                           @[ num(plan.address.sourceRecordIndex + 1),
                              num(*plan.address.columnIndex + 1) ])
            : l10n::format("Source.SelectedSourceRecordInNotepad",
                           @[ num(plan.address.sourceRecordIndex + 1) ]);
}

// ───────────────────────────── Indicators / status ──────────────────────────

- (void)updateDirtyIndicators {
    const int changedCells = _model != nullptr ? _model->changedCellCount() : 0;
    const int changedRows = _model != nullptr ? _model->changedRowCount() : 0;
    const int insertedRows = _model != nullptr ? _model->insertedRowCount() : 0;
    const int deletedRows = _model != nullptr ? _model->deletedRowCount() : 0;
    const bool dirty = _model != nullptr && _model->isDirty();
    _dirtyLabel.stringValue =
        dirty ? l10n::format("Table.CellsRows", @[
                    num(changedCells), num(changedRows), num(insertedRows), num(deletedRows)
                ])
              : l10n::get("Edit.NoChanges");
    [self updateControlAvailability];
    [self updateStatus];
}

- (void)updateControlAvailability {
    const bool hasTable = _projection.has_value();
    const bool canEdit = [self canStartEditMode];
    const bool dirty = _model != nullptr && _model->isDirty();
    const bool hasSelection = _table.selectedRowIndexes.count > 0;
    _refreshButton.enabled = !_editMode;
    _delimiterPopup.enabled = !_editMode;
    _headerPopup.enabled = !_editMode;
    _searchField.enabled = hasTable && !_editMode;
    _searchColumnPopup.enabled = hasTable && !_editMode;
    _resetViewButton.enabled =
        hasTable && !_editMode &&
        (_searchField.stringValue.length > 0 || _sortColumnIndex.has_value() ||
         _dataView.isActive() || _searchColumnPopup.indexOfSelectedItem > 0);
    _editButton.enabled = canEdit;
    _editButton.title =
        _editMode ? l10n::get("Common.ExitEdit") : l10n::get("Common.Edit");
    _addRowButton.enabled = _editMode && canEdit;
    _deleteRowButton.enabled = _editMode && hasSelection;
    const NSUInteger selectedCount = _table.selectedRowIndexes.count;
    _deleteRowButton.title =
        selectedCount > 1
            ? l10n::format("Table.DeleteRows", @[ num(static_cast<long long>(selectedCount)) ])
            : l10n::get("Table.DeleteRow");
    _applyButton.enabled = _editMode && dirty;
    _revertAllButton.enabled = _editMode && dirty;
    _dataViewButton.enabled = !_editMode && hasTable && _projection->columnCount() > 0;
    _summaryButton.enabled = _dataViewButton.enabled;
    _cellDetailsButton.enabled = hasTable && !_metadataMode;
    _sourceButton.enabled = hasTable && !_metadataMode;
}

- (void)updateStatus {
    if (!_projection.has_value() || !_snapshot.has_value() || !_parseResult.has_value()) return;
    int errorCount = 0, warningCount = 0;
    for (const auto &diagnostic : _diagnostics) {
        if (diagnostic.severity == CsvDiagnosticSeverity::Error) errorCount++;
        if (diagnostic.severity == CsvDiagnosticSeverity::Warning) warningCount++;
    }
    NSString *rowDescription;
    if (_editMode && _model != nullptr)
        rowDescription = l10n::format("Table.PendingRows", @[ num(_model->visibleRowCount()) ]);
    else if (_lastViewResult.has_value() && _lastViewResult->isFiltered())
        rowDescription = l10n::format("Table.MatchingOfDisplayedRows", @[
            num(_lastViewResult->visibleRowCount()), num(_projection->displayedRowCount())
        ]);
    else if (_projection->isRowLimited)
        rowDescription = l10n::format("Table.ShowingOfRows", @[
            num(_projection->displayedRowCount()), num(_projection->totalDataRecordCount)
        ]);
    else
        rowDescription = l10n::format("Table.Rows", @[ num(_projection->displayedRowCount()) ]);

    NSString *diagnosticsDescription =
        (errorCount == 0 && warningCount == 0)
            ? l10n::get("Table.NoParserDiagnostics")
            : l10n::format("Table.ErrorsWarnings", @[ num(errorCount), num(warningCount) ]);
    NSString *dataViewDescription =
        (!_editMode && _dataView.isActive())
            ? l10n::format("Table.ColumnConditionsSortLevels", @[
                  num(static_cast<long long>(_dataView.filters().size())),
                  _dataView.combination() == CsvFilterCombination::All
                      ? l10n::get("Messages.ALL")
                      : l10n::get("Messages.ANY"),
                  num(static_cast<long long>(_dataView.sortKeys().size()))
              ])
            : @"";
    NSString *status = l10n::format("Table.XColumns", @[
        str(_snapshot->displayName), rowDescription, num(_projection->columnCount())
    ]);
    status = [status stringByAppendingString:
                         _editMode ? l10n::get("Table.EditMode")
                                   : [NSString stringWithFormat:@" - %@%@", diagnosticsDescription,
                                                                dataViewDescription]];
    _statusLabel.stringValue = status;
    _statusLabel.toolTip = status;
}

- (void)darkModeChanged { [_table reloadData]; }

- (void)panelShown {
    if (!_editMode) [self loadActiveDocument];
}

@end
