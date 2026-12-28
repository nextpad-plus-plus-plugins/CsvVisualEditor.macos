// CsvDialogs — AppKit reimplementations of the WinForms dialogs on top of the
// ported core. All dialogs run as application-modal panels.
#import "CsvDialogs.h"

#include <algorithm>

#include "CsvText.h"
#include "CsvUtf8.h"
#import "CsvL10n.h"

using namespace csv;

namespace csvdlg {

namespace {

NSString *str(const std::string &utf8) {
    return [NSString stringWithUTF8String:utf8.c_str()] ?: @"";
}

NSString *num(long long value) { return l10n::formatNumber(value); }

NSWindow *makeModalWindow(NSString *title, NSSize size) {
    NSWindow *window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, size.width, size.height)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    window.title = title;
    window.releasedWhenClosed = NO;
    [window center];
    return window;
}

NSTextField *label(NSString *text) {
    NSTextField *field = [NSTextField labelWithString:text];
    field.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    field.lineBreakMode = NSLineBreakByWordWrapping;
    field.selectable = YES;
    [field setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                    forOrientation:NSLayoutConstraintOrientationHorizontal];
    return field;
}

NSButton *button(NSString *title, id target, SEL action) {
    NSButton *control = [NSButton buttonWithTitle:title target:target action:action];
    control.bezelStyle = NSBezelStyleRounded;
    control.controlSize = NSControlSizeRegular;
    return control;
}

// Shared modal runner storing an integer response.
}  // namespace

// ─────────────────────────────── About ──────────────────────────────────────

void runAboutDialog(NSWindow *parent) {
    (void)parent;
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = @"CSV Visual Editor";
    NSString *version = l10n::format("About.Version", @[ @"1.0.0 (macOS port)" ]);
    NSString *language = l10n::format("About.InterfaceLanguage", @[ l10n::languageName() ]);
    NSString *developer = l10n::format("About.Developer", @[ @"Zolnai Zsolt" ]);
    NSString *contact = l10n::format("About.Contact", @[ @"zzsolt@gmail.com" ]);
    alert.informativeText = [NSString
        stringWithFormat:@"%@\n\n%@\n%@\n%@\n%@\n\n%@\n\nhttps://github.com/zzsolt/"
                         @"notepadplusplus-csv-visual-editor\n\nmacOS port: Andrew Letov",
                         l10n::get("About.AVisualCSVEditorForNotepad"), version, language,
                         developer, contact,
                         l10n::get("About.EnjoyingCSVVisualEditorPleaseSupportTheProject")];
    [alert addButtonWithTitle:l10n::get("Common.Close")];
    [alert runModal];
}

// ───────────────────────────── Cell details ─────────────────────────────────

}  // namespace csvdlg

// Objective-C glue for the cell-details tab synchronization.
@interface CsvCellDetailsController : NSObject <NSTabViewDelegate>
@property(nonatomic) NSTextView *naturalView;
@property(nonatomic) NSTextView *exactView;
@property(nonatomic) NSTextField *metricsLabel;
@property(nonatomic) NSTextField *messageLabel;
@property(nonatomic) NSTabView *tabs;
@property(nonatomic) NSWindow *window;
@property(nonatomic) BOOL editable;
@property(nonatomic) NSInteger response;  // 0 cancel, 1 accept
- (BOOL)currentValue:(std::string &)outValue error:(std::string &)outError;
@end

@implementation CsvCellDetailsController {
    std::string _value;         // the authoritative current value
    NSInteger _activeTab;       // 0 natural, 1 exact
}

- (void)setInitialValue:(const std::string &)value {
    _value = value;
    _activeTab = 0;
    [self renderBothViews];
    [self updateMetrics];
}

- (void)renderBothViews {
    self.naturalView.string = [NSString stringWithUTF8String:
                                            csv::CsvNaturalTextEdit::toDisplay(_value).c_str()]
                                  ?: @"";
    self.exactView.string =
        [NSString stringWithUTF8String:csv::CsvCellTextCodec::encode(_value).c_str()] ?: @"";
}

- (void)updateMetrics {
    const auto metrics = csv::CsvCellTextCodec::measure(_value);
    self.metricsLabel.stringValue = l10n::format("Cell.Metrics", @[
        l10n::formatNumber(metrics.utf16Length), l10n::formatNumber(metrics.spaces),
        l10n::formatNumber(metrics.tabs), l10n::formatNumber(metrics.crlf),
        l10n::formatNumber(metrics.lf), l10n::formatNumber(metrics.cr)
    ]);
}

// Commits the visible editor into _value. Returns NO (with a message) on
// invalid exact notation or an oversized value.
- (BOOL)commitVisibleTab {
    if (!self.editable) return YES;
    if (_activeTab == 0) {
        const std::string display(self.naturalView.string.UTF8String ?: "");
        std::string next;
        if (!csv::CsvNaturalTextEdit::tryApply(
                _value, display, csv::CsvNaturalTextEdit::preferredLineEnding(_value), next)) {
            self.messageLabel.stringValue = l10n::format(
                "Cell.TooLarge", @[ l10n::formatNumber(csv::CsvCellTextCodec::kMaximumValueLength) ]);
            return NO;
        }
        _value = next;
    } else {
        const std::string encoded(self.exactView.string.UTF8String ?: "");
        std::string next;
        long errorOffset = 0;
        if (!csv::CsvCellTextCodec::tryDecode(encoded, next, errorOffset)) {
            self.messageLabel.stringValue =
                errorOffset >= 0
                    ? l10n::format("Cell.InvalidEscape", @[ l10n::formatNumber(errorOffset) ])
                    : l10n::format("Cell.TooLarge",
                                   @[ l10n::formatNumber(csv::CsvCellTextCodec::kMaximumValueLength) ]);
            return NO;
        }
        _value = next;
    }
    self.messageLabel.stringValue = @"";
    [self updateMetrics];
    return YES;
}

- (void)tabView:(NSTabView *)tabView willSelectTabViewItem:(NSTabViewItem *)tabViewItem {
    // Commit the outgoing tab, then re-render the incoming one (no double encode).
    if ([self commitVisibleTab]) [self renderBothViews];
    _activeTab = [tabView indexOfTabViewItem:tabViewItem];
}

- (BOOL)currentValue:(std::string &)outValue error:(std::string &)outError {
    if (![self commitVisibleTab]) {
        outError = std::string(self.messageLabel.stringValue.UTF8String ?: "");
        return NO;
    }
    outValue = _value;
    return YES;
}

- (void)accept:(id)sender {
    if (![self commitVisibleTab]) return;
    self.response = 1;
    [NSApp stopModal];
    [self.window close];
}

- (void)cancel:(id)sender {
    self.response = 0;
    [NSApp stopModal];
    [self.window close];
}
@end

namespace csvdlg {

namespace {
NSScrollView *wrapTextView(NSTextView *__strong *outView, BOOL editable) {
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 480, 180)];
    NSTextView *view = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 480, 180)];
    view.editable = editable;
    view.richText = NO;
    view.font = [NSFont userFixedPitchFontOfSize:[NSFont smallSystemFontSize]];
    view.automaticQuoteSubstitutionEnabled = NO;
    view.automaticDashSubstitutionEnabled = NO;
    view.automaticTextReplacementEnabled = NO;
    view.automaticSpellingCorrectionEnabled = NO;
    view.allowsUndo = YES;
    view.verticallyResizable = YES;
    view.horizontallyResizable = NO;
    view.autoresizingMask = NSViewWidthSizable;
    view.textContainer.widthTracksTextView = YES;
    scroll.documentView = view;
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;
    *outView = view;
    return scroll;
}
}  // namespace

std::optional<std::string> runCellDetailsDialog(const std::string &value,
                                                const std::string &location, bool editable,
                                                NSWindow *parent) {
    (void)parent;
    NSWindow *window = makeModalWindow(l10n::get("Cell.Title"), NSMakeSize(560, 460));
    CsvCellDetailsController *controller = [[CsvCellDetailsController alloc] init];
    controller.window = window;
    controller.editable = editable;

    NSTextField *locationLabel = label(str(location));
    NSTextField *metricsLabel = label(@"");
    NSTextField *messageLabel = label(@"");
    messageLabel.textColor = [NSColor systemOrangeColor];
    NSTextField *hintLabel =
        label(editable ? l10n::get("Cell.EditHint") : l10n::get("Cell.ReadOnlyHint"));
    hintLabel.textColor = [NSColor secondaryLabelColor];

    NSTextView *naturalView = nil;
    NSTextView *exactView = nil;
    NSScrollView *naturalScroll = wrapTextView(&naturalView, editable);
    NSScrollView *exactScroll = wrapTextView(&exactView, editable);
    NSTextField *notationLabel = label(l10n::get("Cell.NotationHint"));
    notationLabel.textColor = [NSColor secondaryLabelColor];
    NSStackView *exactStack = [NSStackView stackViewWithViews:@[ exactScroll, notationLabel ]];
    exactStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    exactStack.alignment = NSLayoutAttributeLeading;
    exactStack.spacing = 4;

    NSTabView *tabs = [[NSTabView alloc] initWithFrame:NSZeroRect];
    NSTabViewItem *naturalItem = [[NSTabViewItem alloc] initWithIdentifier:@"natural"];
    naturalItem.label = l10n::get("Common.Edit");
    naturalItem.view = naturalScroll;
    NSTabViewItem *exactItem = [[NSTabViewItem alloc] initWithIdentifier:@"exact"];
    exactItem.label = l10n::get("Cell.ExactText");
    exactItem.view = exactStack;
    [tabs addTabViewItem:naturalItem];
    [tabs addTabViewItem:exactItem];
    tabs.delegate = controller;

    controller.naturalView = naturalView;
    controller.exactView = exactView;
    controller.metricsLabel = metricsLabel;
    controller.messageLabel = messageLabel;
    controller.tabs = tabs;
    [controller setInitialValue:value];

    NSButton *acceptButton = nil;
    NSButton *cancelButton = button(l10n::get("Common.Close"), controller, @selector(cancel:));
    NSMutableArray<NSView *> *buttons = [NSMutableArray array];
    if (editable) {
        acceptButton =
            button(l10n::get("Transform.AcceptChanges"), controller, @selector(accept:));
        acceptButton.keyEquivalent = @"\r";
        acceptButton.keyEquivalentModifierMask = NSEventModifierFlagCommand;
        cancelButton.title = l10n::get("Common.Cancel");
        [buttons addObject:acceptButton];
    }
    cancelButton.keyEquivalent = @"\033";
    [buttons addObject:cancelButton];
    NSStackView *buttonRow = [NSStackView stackViewWithViews:buttons];
    buttonRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;

    NSStackView *column = [NSStackView stackViewWithViews:@[
        locationLabel, tabs, metricsLabel, messageLabel, hintLabel, buttonRow
    ]];
    column.orientation = NSUserInterfaceLayoutOrientationVertical;
    column.alignment = NSLayoutAttributeLeading;
    column.spacing = 8;
    column.edgeInsets = NSEdgeInsetsMake(14, 14, 14, 14);
    column.translatesAutoresizingMaskIntoConstraints = NO;
    [window.contentView addSubview:column];
    [NSLayoutConstraint activateConstraints:@[
        [column.topAnchor constraintEqualToAnchor:window.contentView.topAnchor],
        [column.leadingAnchor constraintEqualToAnchor:window.contentView.leadingAnchor],
        [column.trailingAnchor constraintEqualToAnchor:window.contentView.trailingAnchor],
        [column.bottomAnchor constraintEqualToAnchor:window.contentView.bottomAnchor],
        [tabs.widthAnchor constraintEqualToAnchor:column.widthAnchor constant:-28],
        [tabs.heightAnchor constraintGreaterThanOrEqualToConstant:220],
    ]];

    controller.response = 0;
    [NSApp runModalForWindow:window];
    if (controller.response != 1 || !editable) return std::nullopt;
    std::string result, error;
    if (![controller currentValue:result error:error]) return std::nullopt;
    return result;
}

// ───────────────────────────── Column summary ───────────────────────────────

}  // namespace csvdlg

@interface CsvSummaryController : NSObject <NSTableViewDataSource, NSTableViewDelegate>
@property(nonatomic) NSWindow *window;
@property(nonatomic) NSPopUpButton *columnPopup;
@property(nonatomic) NSTextField *countsLabel;
@property(nonatomic) NSTextField *rangeLabel;
@property(nonatomic) NSTableView *frequentTable;
- (void)refreshProfile;
@end

@implementation CsvSummaryController {
  @public
    const csv::CsvTableProjection *_projection;
    const csv::CsvTableViewResult *_view;
    std::optional<csv::CsvColumnProfile> _profile;
}

- (void)refreshProfile {
    const NSInteger column = self.columnPopup.indexOfSelectedItem;
    if (column < 0 || _projection == nullptr || _view == nullptr) return;
    _profile = csv::CsvColumnProfile::build(*_view, static_cast<int>(column),
                                            _projection->columnCount());
    self.countsLabel.stringValue = l10n::format("Summary.RowsEmptyWhitespaceOnlyDistinctRepeatedRowsNumeric", @[
        l10n::formatNumber(_profile->rowCount), l10n::formatNumber(_profile->emptyCount),
        l10n::formatNumber(_profile->whitespaceOnlyCount),
        l10n::formatNumber(_profile->distinctCount),
        l10n::formatNumber(_profile->duplicateOccurrenceCount()),
        l10n::formatNumber(_profile->numericCount)
    ]);
    NSString *minimum = _profile->minimum.has_value()
                            ? [NSString stringWithUTF8String:_profile->minimum->toString().c_str()]
                            : l10n::get("Summary.NotAvailable");
    NSString *maximum = _profile->maximum.has_value()
                            ? [NSString stringWithUTF8String:_profile->maximum->toString().c_str()]
                            : l10n::get("Summary.NotAvailable");
    self.rangeLabel.stringValue = l10n::format("Summary.NumericMinimumMaximumLongestValueUTFUnitsValues", @[
        minimum, maximum, l10n::formatNumber(_profile->maximumLength),
        l10n::formatNumber(_profile->repeatedValueCount)
    ]);
    [self.frequentTable reloadData];
}

- (void)onColumnChanged:(id)sender { [self refreshProfile]; }

- (void)closeDialog:(id)sender {
    [NSApp stopModal];
    [self.window close];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
    return _profile.has_value() ? static_cast<NSInteger>(_profile->mostFrequent.size()) : 0;
}

- (NSView *)tableView:(NSTableView *)tableView
    viewForTableColumn:(NSTableColumn *)tableColumn
                   row:(NSInteger)row {
    NSTextField *field = [tableView makeViewWithIdentifier:@"SummaryCell" owner:self];
    if (field == nil) {
        field = [[NSTextField alloc] initWithFrame:NSZeroRect];
        field.identifier = @"SummaryCell";
        field.bordered = NO;
        field.drawsBackground = NO;
        field.editable = NO;
        field.lineBreakMode = NSLineBreakByTruncatingTail;
        field.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    }
    if (!_profile.has_value() || row < 0 ||
        row >= static_cast<NSInteger>(_profile->mostFrequent.size()))
        return field;
    const auto &entry = _profile->mostFrequent[static_cast<size_t>(row)];
    NSString *identifier = tableColumn.identifier;
    if ([identifier isEqualToString:@"value"]) {
        field.stringValue = [NSString stringWithUTF8String:entry.value.c_str()] ?: @"";
    } else if ([identifier isEqualToString:@"count"]) {
        field.stringValue = l10n::formatNumber(entry.count);
    } else {
        field.stringValue = entry.value.empty()
                                ? l10n::get("Summary.Empty")
                                : csv::isWhitespaceOnly(entry.value)
                                      ? l10n::get("Summary.Whitespace")
                                      : l10n::get("Common.Value");
    }
    return field;
}
@end

namespace csvdlg {

void runColumnSummaryDialog(const CsvTableProjection &projection, const CsvTableViewResult &view,
                            int columnIndex, NSWindow *parent) {
    (void)parent;
    NSWindow *window = makeModalWindow(l10n::get("Summary.Title"), NSMakeSize(640, 520));
    CsvSummaryController *controller = [[CsvSummaryController alloc] init];
    controller.window = window;
    controller->_projection = &projection;
    controller->_view = &view;

    NSPopUpButton *columnPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    for (const auto &column : projection.columns) {
        const std::string name =
            column.isGeneratedName
                ? l10n::getStd("Common.Column") + " " + std::to_string(column.index + 1)
                : column.name;
        [columnPopup addItemWithTitle:[NSString stringWithFormat:@"%d: %@", column.index + 1,
                                                                 str(name)]];
    }
    columnPopup.target = controller;
    columnPopup.action = @selector(onColumnChanged:);
    controller.columnPopup = columnPopup;

    NSTextField *scopeLabel = label(l10n::format("Summary.CurrentViewOfDisplayedRows", @[
        num(view.visibleRowCount()), num(projection.displayedRowCount())
    ]));
    if (projection.isRowLimited)
        scopeLabel.stringValue = [scopeLabel.stringValue
            stringByAppendingString:l10n::get("Summary.ProjectionLimitedThisIsNOTTheWholeFile")];
    NSTextField *countsLabel = label(@"");
    NSTextField *rangeLabel = label(@"");
    controller.countsLabel = countsLabel;
    controller.rangeLabel = rangeLabel;

    NSTableView *frequentTable = [[NSTableView alloc] initWithFrame:NSZeroRect];
    frequentTable.dataSource = controller;
    frequentTable.delegate = controller;
    frequentTable.usesAlternatingRowBackgroundColors = YES;
    struct SummaryColumn {
        const char *identifier;
        NSString *title;
        int width;
    };
    for (const auto &column :
         {SummaryColumn{"value", l10n::get("Summary.MostFrequentValuesUpTo"), 320},
          SummaryColumn{"count", l10n::get("Common.Rows"), 70},
          SummaryColumn{"kind", l10n::get("Summary.Kind"), 90}}) {
        NSTableColumn *tableColumn =
            [[NSTableColumn alloc] initWithIdentifier:@(column.identifier)];
        tableColumn.title = column.title;
        tableColumn.width = column.width;
        [frequentTable addTableColumn:tableColumn];
    }
    controller.frequentTable = frequentTable;
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    scroll.documentView = frequentTable;
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;

    NSTextField *footnote = label(l10n::get("Summary.DistinctValuesUseExactCaseSensitiveTextIncluding"));
    footnote.textColor = [NSColor secondaryLabelColor];
    NSButton *closeButton = button(l10n::get("Common.Close"), controller, @selector(closeDialog:));
    closeButton.keyEquivalent = @"\r";

    NSStackView *column = [NSStackView stackViewWithViews:@[
        columnPopup, scopeLabel, countsLabel, rangeLabel, scroll, footnote, closeButton
    ]];
    column.orientation = NSUserInterfaceLayoutOrientationVertical;
    column.alignment = NSLayoutAttributeLeading;
    column.spacing = 8;
    column.edgeInsets = NSEdgeInsetsMake(14, 14, 14, 14);
    column.translatesAutoresizingMaskIntoConstraints = NO;
    [window.contentView addSubview:column];
    [NSLayoutConstraint activateConstraints:@[
        [column.topAnchor constraintEqualToAnchor:window.contentView.topAnchor],
        [column.leadingAnchor constraintEqualToAnchor:window.contentView.leadingAnchor],
        [column.trailingAnchor constraintEqualToAnchor:window.contentView.trailingAnchor],
        [column.bottomAnchor constraintEqualToAnchor:window.contentView.bottomAnchor],
        [scroll.widthAnchor constraintEqualToAnchor:column.widthAnchor constant:-28],
        [scroll.heightAnchor constraintGreaterThanOrEqualToConstant:220],
    ]];

    if (projection.columnCount() > 0)
        [columnPopup selectItemAtIndex:std::clamp(columnIndex, 0, projection.columnCount() - 1)];
    [controller refreshProfile];
    [NSApp runModalForWindow:window];
}

}  // namespace csvdlg

// ───────────────────────────── Transform dialog ─────────────────────────────

@interface CsvTransformController : NSObject <NSTableViewDataSource, NSTableViewDelegate>
@property(nonatomic) NSWindow *window;
@property(nonatomic) NSPopUpButton *operationPopup;
@property(nonatomic) NSPopUpButton *scopePopup;
@property(nonatomic) NSTextField *findField;
@property(nonatomic) NSTextField *replaceField;
@property(nonatomic) NSButton *matchCaseCheckbox;
@property(nonatomic) NSTextField *resultLabel;
@property(nonatomic) NSTableView *changesTable;
@property(nonatomic) NSButton *acceptButton;
@property(nonatomic) BOOL showSpaces;
@property(nonatomic) NSInteger applied;
@end

@implementation CsvTransformController {
  @public
    csv::CsvRowEditModel *_model;
    std::function<std::vector<csv::CsvCellAddress>(csv::CsvTransformScope)> _targetsFor;
    std::optional<csv::CsvCellTransformPlan> _plan;
}

- (csv::CsvCellTransform)currentTransform {
    csv::CsvCellTransform transform;
    switch (self.operationPopup.indexOfSelectedItem) {
        case 0: transform.kind = csv::CsvCellTransformKind::ReplaceText; break;
        case 1: transform.kind = csv::CsvCellTransformKind::Trim; break;
        case 2: transform.kind = csv::CsvCellTransformKind::Uppercase; break;
        default: transform.kind = csv::CsvCellTransformKind::Lowercase; break;
    }
    transform.find = std::string(self.findField.stringValue.UTF8String ?: "");
    transform.replacement = std::string(self.replaceField.stringValue.UTF8String ?: "");
    transform.matchCase = self.matchCaseCheckbox.state == NSControlStateValueOn;
    return transform;
}

- (csv::CsvTransformScope)currentScope {
    switch (self.scopePopup.indexOfSelectedItem) {
        case 0: return csv::CsvTransformScope::SelectedCells;
        case 1: return csv::CsvTransformScope::CurrentColumn;
        default: return csv::CsvTransformScope::AllDataCells;
    }
}

- (void)onPreview:(id)sender {
    _plan.reset();
    self.acceptButton.enabled = NO;
    try {
        const auto addresses = _targetsFor([self currentScope]);
        _plan = csv::CsvCellTransformPlan::create(*_model, addresses, [self currentTransform]);
    } catch (const csv::CsvError &e) {
        self.resultLabel.stringValue = [NSString stringWithUTF8String:e.what()] ?: @"";
        [self.changesTable reloadData];
        return;
    }
    self.resultLabel.stringValue = l10n::format("Transform.TargetCellsChangesInRowsShowingTheFirst", @[
        l10n::formatNumber(_plan->targetCellCount()),
        l10n::formatNumber(static_cast<long long>(_plan->changes().size())),
        l10n::formatNumber(_plan->changedRowCount())
    ]);
    self.acceptButton.enabled = !_plan->changes().empty();
    [self.changesTable reloadData];
}

- (void)onAccept:(id)sender {
    if (!_plan.has_value()) return;
    try {
        self.applied = _plan->apply(*_model);
    } catch (const csv::CsvError &e) {
        self.resultLabel.stringValue = [NSString stringWithUTF8String:e.what()] ?: @"";
        return;
    }
    [NSApp stopModal];
    [self.window close];
}

- (void)onCancel:(id)sender {
    self.applied = 0;
    [NSApp stopModal];
    [self.window close];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
    return _plan.has_value()
               ? static_cast<NSInteger>(std::min<size_t>(_plan->changes().size(), 50))
               : 0;
}

- (NSView *)tableView:(NSTableView *)tableView
    viewForTableColumn:(NSTableColumn *)tableColumn
                   row:(NSInteger)row {
    NSTextField *field = [tableView makeViewWithIdentifier:@"TransformCell" owner:self];
    if (field == nil) {
        field = [[NSTextField alloc] initWithFrame:NSZeroRect];
        field.identifier = @"TransformCell";
        field.bordered = NO;
        field.drawsBackground = NO;
        field.editable = NO;
        field.lineBreakMode = NSLineBreakByTruncatingTail;
        field.font = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    }
    if (!_plan.has_value() || row < 0 ||
        row >= static_cast<NSInteger>(_plan->changes().size()))
        return field;
    const auto &change = _plan->changes()[static_cast<size_t>(row)];
    NSString *identifier = tableColumn.identifier;
    auto shorten = [](const std::string &value) {
        std::string escaped;
        size_t i = 0;
        int units = 0;
        while (i < value.size() && units < 160) {
            const uint32_t cp = csv::utf8Next(value, i);
            units++;
            switch (cp) {
                case '\r': escaped += "\\r"; break;
                case '\n': escaped += "\\n"; break;
                case '\t': escaped += "\\t"; break;
                default: csv::utf8Append(escaped, cp); break;
            }
        }
        if (i < value.size()) escaped += "\xE2\x80\xA6";
        return escaped;
    };
    if ([identifier isEqualToString:@"record"]) {
        field.stringValue = change.address.rowId.isInserted()
                                ? l10n::format("Rows.NewIdentifier",
                                               @[ l10n::formatNumber(-change.address.rowId.value) ])
                                : l10n::formatNumber(*change.address.rowId.sourceRecordIndex() + 1);
    } else if ([identifier isEqualToString:@"column"]) {
        field.stringValue = l10n::formatNumber(change.address.columnIndex + 1);
    } else if ([identifier isEqualToString:@"before"]) {
        field.stringValue = [NSString stringWithUTF8String:shorten(change.before).c_str()] ?: @"";
    } else {
        field.stringValue = [NSString stringWithUTF8String:shorten(change.after).c_str()] ?: @"";
    }
    return field;
}

- (void)controlTextDidChange:(NSNotification *)notification {
    self.acceptButton.enabled = NO;  // a new preview is required after edits
}
@end

namespace csvdlg {

int runTransformDialog(CsvRowEditModel &model,
                       std::function<std::vector<CsvCellAddress>(CsvTransformScope)> targetsFor,
                       bool showSpaces, NSWindow *parent) {
    (void)parent;
    NSWindow *window =
        makeModalWindow(l10n::get("Transform.TransformCSVCells"), NSMakeSize(680, 540));
    CsvTransformController *controller = [[CsvTransformController alloc] init];
    controller.window = window;
    controller.showSpaces = showSpaces;
    controller->_model = &model;
    controller->_targetsFor = std::move(targetsFor);

    NSPopUpButton *operationPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [operationPopup addItemsWithTitles:@[
        l10n::get("Transform.ReplaceTextLiteral"), l10n::get("Transform.TrimOuterWhitespace"),
        l10n::get("Transform.UPPERCASE"), l10n::get("Transform.Lowercase")
    ]];
    NSPopUpButton *scopePopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [scopePopup addItemsWithTitles:@[
        l10n::get("Transform.SelectedCellsRows"), l10n::get("Transform.CurrentColumn"),
        l10n::get("Transform.AllDataCells")
    ]];
    [scopePopup selectItemAtIndex:2];
    NSTextField *findField = [[NSTextField alloc] initWithFrame:NSZeroRect];
    NSTextField *replaceField = [[NSTextField alloc] initWithFrame:NSZeroRect];
    findField.delegate = (id)controller;
    replaceField.delegate = (id)controller;
    NSButton *matchCase = [NSButton checkboxWithTitle:l10n::get("Common.MatchCase")
                                               target:controller
                                               action:@selector(controlTextDidChange:)];
    matchCase.state = NSControlStateValueOn;
    controller.operationPopup = operationPopup;
    controller.scopePopup = scopePopup;
    controller.findField = findField;
    controller.replaceField = replaceField;
    controller.matchCaseCheckbox = matchCase;

    NSTextField *resultLabel = label(l10n::get("Transform.ChooseAnOperationAndScopeThenClickPreview"));
    controller.resultLabel = resultLabel;

    NSTableView *changesTable = [[NSTableView alloc] initWithFrame:NSZeroRect];
    changesTable.dataSource = controller;
    changesTable.delegate = controller;
    changesTable.usesAlternatingRowBackgroundColors = YES;
    struct TransformColumn {
        const char *identifier;
        NSString *title;
        int width;
    };
    for (const auto &column :
         {TransformColumn{"record", l10n::get("Transform.RecordID"), 80},
          TransformColumn{"column", l10n::get("Transform.CSVColumn"), 70},
          TransformColumn{"before", l10n::get("Transform.Before"), 220},
          TransformColumn{"after", l10n::get("Transform.After"), 220}}) {
        NSTableColumn *tableColumn =
            [[NSTableColumn alloc] initWithIdentifier:@(column.identifier)];
        tableColumn.title = column.title;
        tableColumn.width = column.width;
        [changesTable addTableColumn:tableColumn];
    }
    controller.changesTable = changesTable;
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    scroll.documentView = changesTable;
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;

    NSButton *previewButton =
        button(l10n::get("Common.Preview"), controller, @selector(onPreview:));
    NSButton *acceptButton =
        button(l10n::get("Transform.AcceptChanges"), controller, @selector(onAccept:));
    acceptButton.enabled = NO;
    controller.acceptButton = acceptButton;
    NSButton *cancelButton = button(l10n::get("Common.Cancel"), controller, @selector(onCancel:));
    cancelButton.keyEquivalent = @"\033";
    NSStackView *buttonRow =
        [NSStackView stackViewWithViews:@[ previewButton, acceptButton, cancelButton ]];

    NSTextField *hint = label(l10n::get("Transform.PreviewFirstAcceptChangesUpdatesPendingEditsThe"));
    hint.textColor = [NSColor secondaryLabelColor];

    NSStackView *operationRow = [NSStackView stackViewWithViews:@[
        label(l10n::get("Transform.Operation")), operationPopup,
        label(l10n::get("Transform.Scope")), scopePopup
    ]];
    NSStackView *findRow = [NSStackView stackViewWithViews:@[
        label(l10n::get("Transform.Find")), findField,
        label(l10n::get("Transform.ReplaceWith")), replaceField, matchCase
    ]];
    for (NSStackView *row in @[ operationRow, findRow, buttonRow ]) {
        row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        row.spacing = 6;
    }
    [findField.widthAnchor constraintGreaterThanOrEqualToConstant:140].active = YES;
    [replaceField.widthAnchor constraintGreaterThanOrEqualToConstant:140].active = YES;

    NSStackView *column = [NSStackView stackViewWithViews:@[
        operationRow, findRow, resultLabel, scroll, hint, buttonRow
    ]];
    column.orientation = NSUserInterfaceLayoutOrientationVertical;
    column.alignment = NSLayoutAttributeLeading;
    column.spacing = 8;
    column.edgeInsets = NSEdgeInsetsMake(14, 14, 14, 14);
    column.translatesAutoresizingMaskIntoConstraints = NO;
    [window.contentView addSubview:column];
    [NSLayoutConstraint activateConstraints:@[
        [column.topAnchor constraintEqualToAnchor:window.contentView.topAnchor],
        [column.leadingAnchor constraintEqualToAnchor:window.contentView.leadingAnchor],
        [column.trailingAnchor constraintEqualToAnchor:window.contentView.trailingAnchor],
        [column.bottomAnchor constraintEqualToAnchor:window.contentView.bottomAnchor],
        [scroll.widthAnchor constraintEqualToAnchor:column.widthAnchor constant:-28],
        [scroll.heightAnchor constraintGreaterThanOrEqualToConstant:200],
    ]];

    controller.applied = 0;
    [NSApp runModalForWindow:window];
    return static_cast<int>(controller.applied);
}

}  // namespace csvdlg

// ───────────────────────────── Filter & sort ────────────────────────────────

namespace {
struct FilterRowState {
    int columnIndex = 0;
    int operatorIndex = 0;
    std::string value;
    bool matchCase = false;
};
struct SortRowState {
    int columnIndex = 0;
    int directionIndex = 0;  // 0 asc, 1 desc
    int kindIndex = 0;       // 0 text, 1 number
};
}  // namespace

@interface CsvDataViewController : NSObject
@property(nonatomic) NSWindow *window;
@property(nonatomic) NSStackView *filtersStack;
@property(nonatomic) NSStackView *sortStack;
@property(nonatomic) NSButton *allRadio;
@property(nonatomic) NSButton *anyRadio;
@property(nonatomic) NSTextField *previewLabel;
@property(nonatomic) NSTextField *countLabel;
@property(nonatomic) NSInteger response;  // 1 apply
- (void)rebuildRows;
@end

@implementation CsvDataViewController {
  @public
    const csv::CsvTableProjection *_projection;
    std::string _searchText;
    std::optional<int> _searchColumnIndex;
    std::vector<FilterRowState> _filters;
    std::vector<SortRowState> _sorts;
}

- (NSArray<NSString *> *)columnTitles {
    NSMutableArray<NSString *> *titles = [NSMutableArray array];
    for (const auto &column : _projection->columns) {
        const std::string name =
            column.isGeneratedName
                ? l10n::getStd("Common.Column") + " " + std::to_string(column.index + 1)
                : column.name;
        [titles addObject:[NSString stringWithFormat:@"%d: %s", column.index + 1, name.c_str()]];
    }
    return titles;
}

- (NSArray<NSString *> *)operatorTitles {
    return @[
        l10n::get("Filter.Contains"), l10n::get("Filter.DoesNotContain"),
        l10n::get("Filter.Equals"), l10n::get("Filter.DoesNotEqual"),
        l10n::get("Filter.StartsWith"), l10n::get("Filter.EndsWith"), l10n::get("Filter.IsEmpty"),
        l10n::get("Filter.IsNotEmpty"), l10n::get("Filter.IsWhitespaceOnly"),
        l10n::get("Filter.IsNotWhitespaceOnly"), l10n::get("Filter.Number"),
        l10n::get("Filter.Number2"), l10n::get("Filter.Number3"), l10n::get("Filter.Number4"),
        l10n::get("Filter.Number5")
    ];
}

- (void)rebuildRows {
    for (NSView *view in [self.filtersStack.arrangedSubviews copy]) {
        [self.filtersStack removeArrangedSubview:view];
        [view removeFromSuperview];
    }
    for (NSView *view in [self.sortStack.arrangedSubviews copy]) {
        [self.sortStack removeArrangedSubview:view];
        [view removeFromSuperview];
    }
    NSArray<NSString *> *columns = [self columnTitles];
    NSArray<NSString *> *operators = [self operatorTitles];
    for (size_t index = 0; index < _filters.size(); index++) {
        const FilterRowState &state = _filters[index];
        NSPopUpButton *columnPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
        [columnPopup addItemsWithTitles:columns];
        [columnPopup selectItemAtIndex:std::min<NSInteger>(state.columnIndex,
                                                           columnPopup.numberOfItems - 1)];
        columnPopup.tag = static_cast<NSInteger>(index);
        columnPopup.target = self;
        columnPopup.action = @selector(onFilterColumnChanged:);
        NSPopUpButton *operatorPopup =
            [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
        [operatorPopup addItemsWithTitles:operators];
        [operatorPopup selectItemAtIndex:state.operatorIndex];
        operatorPopup.tag = static_cast<NSInteger>(index);
        operatorPopup.target = self;
        operatorPopup.action = @selector(onFilterOperatorChanged:);
        NSTextField *valueField = [[NSTextField alloc] initWithFrame:NSZeroRect];
        valueField.stringValue = [NSString stringWithUTF8String:state.value.c_str()] ?: @"";
        valueField.placeholderString = l10n::get("Filter.FilterValue");
        valueField.tag = static_cast<NSInteger>(index);
        valueField.identifier = @"filterValue";
        valueField.delegate = (id<NSTextFieldDelegate>)self;
        [valueField.widthAnchor constraintGreaterThanOrEqualToConstant:120].active = YES;
        NSButton *caseCheckbox = [NSButton checkboxWithTitle:l10n::get("Filter.Case")
                                                      target:self
                                                      action:@selector(onFilterCaseChanged:)];
        caseCheckbox.state = state.matchCase ? NSControlStateValueOn : NSControlStateValueOff;
        caseCheckbox.tag = static_cast<NSInteger>(index);
        NSButton *removeButton = [NSButton buttonWithTitle:@"−"
                                                    target:self
                                                    action:@selector(onRemoveFilter:)];
        removeButton.tag = static_cast<NSInteger>(index);
        removeButton.toolTip = l10n::get("Filter.RemoveCondition");
        NSStackView *row = [NSStackView stackViewWithViews:@[
            columnPopup, operatorPopup, valueField, caseCheckbox, removeButton
        ]];
        row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        row.spacing = 6;
        [self.filtersStack addArrangedSubview:row];
    }
    NSArray<NSString *> *directions =
        @[ l10n::get("Common.Ascending"), l10n::get("Common.Descending") ];
    NSArray<NSString *> *kinds = @[ l10n::get("Common.Text"), l10n::get("Common.Number") ];
    for (size_t index = 0; index < _sorts.size(); index++) {
        const SortRowState &state = _sorts[index];
        NSPopUpButton *columnPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
        [columnPopup addItemsWithTitles:columns];
        [columnPopup selectItemAtIndex:std::min<NSInteger>(state.columnIndex,
                                                           columnPopup.numberOfItems - 1)];
        columnPopup.tag = static_cast<NSInteger>(index);
        columnPopup.target = self;
        columnPopup.action = @selector(onSortColumnChanged:);
        NSPopUpButton *directionPopup =
            [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
        [directionPopup addItemsWithTitles:directions];
        [directionPopup selectItemAtIndex:state.directionIndex];
        directionPopup.tag = static_cast<NSInteger>(index);
        directionPopup.target = self;
        directionPopup.action = @selector(onSortDirectionChanged:);
        NSPopUpButton *kindPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
        [kindPopup addItemsWithTitles:kinds];
        [kindPopup selectItemAtIndex:state.kindIndex];
        kindPopup.tag = static_cast<NSInteger>(index);
        kindPopup.target = self;
        kindPopup.action = @selector(onSortKindChanged:);
        NSButton *removeButton = [NSButton buttonWithTitle:@"−"
                                                    target:self
                                                    action:@selector(onRemoveSort:)];
        removeButton.tag = static_cast<NSInteger>(index);
        removeButton.toolTip = l10n::get("Filter.RemoveSortLevel");
        NSStackView *row = [NSStackView stackViewWithViews:@[
            columnPopup, directionPopup, kindPopup, removeButton
        ]];
        row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        row.spacing = 6;
        [self.sortStack addArrangedSubview:row];
    }
    self.countLabel.stringValue = l10n::format("Filter.ConditionsSortLevelsPreviewToCheckMatchingRows", @[
        l10n::formatNumber(static_cast<long long>(_filters.size())),
        l10n::formatNumber(static_cast<long long>(_sorts.size()))
    ]);
}

- (void)onFilterColumnChanged:(NSPopUpButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_filters.size()))
        _filters[static_cast<size_t>(sender.tag)].columnIndex =
            static_cast<int>(sender.indexOfSelectedItem);
}
- (void)onFilterOperatorChanged:(NSPopUpButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_filters.size()))
        _filters[static_cast<size_t>(sender.tag)].operatorIndex =
            static_cast<int>(sender.indexOfSelectedItem);
}
- (void)onFilterCaseChanged:(NSButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_filters.size()))
        _filters[static_cast<size_t>(sender.tag)].matchCase =
            sender.state == NSControlStateValueOn;
}
- (void)controlTextDidChange:(NSNotification *)notification {
    NSTextField *field = notification.object;
    if (![field.identifier isEqualToString:@"filterValue"]) return;
    if (field.tag >= 0 && field.tag < static_cast<NSInteger>(_filters.size()))
        _filters[static_cast<size_t>(field.tag)].value =
            std::string(field.stringValue.UTF8String ?: "");
}
- (void)onRemoveFilter:(NSButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_filters.size())) {
        _filters.erase(_filters.begin() + sender.tag);
        [self rebuildRows];
    }
}
- (void)onSortColumnChanged:(NSPopUpButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_sorts.size()))
        _sorts[static_cast<size_t>(sender.tag)].columnIndex =
            static_cast<int>(sender.indexOfSelectedItem);
}
- (void)onSortDirectionChanged:(NSPopUpButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_sorts.size()))
        _sorts[static_cast<size_t>(sender.tag)].directionIndex =
            static_cast<int>(sender.indexOfSelectedItem);
}
- (void)onSortKindChanged:(NSPopUpButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_sorts.size()))
        _sorts[static_cast<size_t>(sender.tag)].kindIndex =
            static_cast<int>(sender.indexOfSelectedItem);
}
- (void)onRemoveSort:(NSButton *)sender {
    if (sender.tag >= 0 && sender.tag < static_cast<NSInteger>(_sorts.size())) {
        _sorts.erase(_sorts.begin() + sender.tag);
        [self rebuildRows];
    }
}
- (void)onAddFilter:(id)sender {
    if (_filters.size() >= csv::CsvDataViewDefinition::kMaximumFilters) return;
    _filters.push_back({});
    [self rebuildRows];
}
- (void)onAddSort:(id)sender {
    if (_sorts.size() >= csv::CsvDataViewDefinition::kMaximumSortKeys) return;
    _sorts.push_back({});
    [self rebuildRows];
}
- (void)onCombinationChanged:(NSButton *)sender {
    self.allRadio.state =
        sender == self.allRadio ? NSControlStateValueOn : NSControlStateValueOff;
    self.anyRadio.state =
        sender == self.anyRadio ? NSControlStateValueOn : NSControlStateValueOff;
}

- (std::optional<csv::CsvDataViewDefinition>)buildDefinition:(std::string &)error {
    static const csv::CsvFilterOperator operators[] = {
        csv::CsvFilterOperator::Contains, csv::CsvFilterOperator::DoesNotContain,
        csv::CsvFilterOperator::Equals, csv::CsvFilterOperator::DoesNotEqual,
        csv::CsvFilterOperator::StartsWith, csv::CsvFilterOperator::EndsWith,
        csv::CsvFilterOperator::IsEmpty, csv::CsvFilterOperator::IsNotEmpty,
        csv::CsvFilterOperator::IsWhitespace, csv::CsvFilterOperator::IsNotWhitespace,
        csv::CsvFilterOperator::NumberEquals, csv::CsvFilterOperator::GreaterThan,
        csv::CsvFilterOperator::GreaterThanOrEqual, csv::CsvFilterOperator::LessThan,
        csv::CsvFilterOperator::LessThanOrEqual};
    try {
        std::vector<csv::CsvColumnFilter> filters;
        for (const auto &state : _filters)
            filters.emplace_back(state.columnIndex, operators[state.operatorIndex], state.value,
                                 state.matchCase);
        std::vector<csv::CsvSortKey> keys;
        for (const auto &state : _sorts)
            keys.emplace_back(state.columnIndex,
                              state.directionIndex == 0 ? csv::CsvTableSortDirection::Ascending
                                                        : csv::CsvTableSortDirection::Descending,
                              state.kindIndex == 0 ? csv::CsvSortKind::Text
                                                   : csv::CsvSortKind::Number);
        csv::CsvDataViewDefinition definition(
            filters,
            self.allRadio.state == NSControlStateValueOn ? csv::CsvFilterCombination::All
                                                         : csv::CsvFilterCombination::Any,
            keys);
        definition.validateColumns(_projection->columnCount());
        return definition;
    } catch (const csv::CsvError &e) {
        error = e.what();
        return std::nullopt;
    }
}

- (void)onPreview:(id)sender {
    std::string error;
    auto definition = [self buildDefinition:error];
    if (!definition.has_value()) {
        self.previewLabel.stringValue =
            l10n::format("Filter.CheckTheRules",
                         @[ [NSString stringWithUTF8String:error.c_str()] ?: @"" ]);
        return;
    }
    csv::CsvTableViewOptions options;
    options.searchText = _searchText;
    options.searchColumnIndex = _searchColumnIndex;
    options.dataView = *definition;
    try {
        const auto view = csv::CsvTableViewBuilder::build(*_projection, options);
        self.previewLabel.stringValue = l10n::format("Filter.PreviewOfDisplayedRowsCSVUnchanged", @[
            l10n::formatNumber(view.visibleRowCount()),
            l10n::formatNumber(view.totalRowCount)
        ]);
    } catch (const csv::CsvError &e) {
        self.previewLabel.stringValue =
            l10n::format("Filter.CheckTheRules",
                         @[ [NSString stringWithUTF8String:e.what()] ?: @"" ]);
    }
}

- (void)onApplyView:(id)sender {
    std::string error;
    auto definition = [self buildDefinition:error];
    if (!definition.has_value()) {
        self.previewLabel.stringValue =
            l10n::format("Filter.CheckTheRules",
                         @[ [NSString stringWithUTF8String:error.c_str()] ?: @"" ]);
        return;
    }
    self.response = 1;
    [NSApp stopModal];
    [self.window close];
}

- (void)onResetRules:(id)sender {
    _filters.clear();
    _sorts.clear();
    [self rebuildRows];
}

- (void)onCancel:(id)sender {
    self.response = 0;
    [NSApp stopModal];
    [self.window close];
}
@end

namespace csvdlg {

std::optional<CsvDataViewDefinition> runDataViewDialog(const CsvTableProjection &projection,
                                                       const CsvDataViewDefinition &draft,
                                                       const std::string &searchText,
                                                       std::optional<int> searchColumnIndex,
                                                       NSWindow *parent) {
    (void)parent;
    NSWindow *window = makeModalWindow(l10n::get("Filter.Title"), NSMakeSize(720, 560));
    CsvDataViewController *controller = [[CsvDataViewController alloc] init];
    controller.window = window;
    controller->_projection = &projection;
    controller->_searchText = searchText;
    controller->_searchColumnIndex = searchColumnIndex;

    // Seed the draft state.
    static const std::vector<CsvFilterOperator> operatorOrder = {
        CsvFilterOperator::Contains, CsvFilterOperator::DoesNotContain, CsvFilterOperator::Equals,
        CsvFilterOperator::DoesNotEqual, CsvFilterOperator::StartsWith, CsvFilterOperator::EndsWith,
        CsvFilterOperator::IsEmpty, CsvFilterOperator::IsNotEmpty, CsvFilterOperator::IsWhitespace,
        CsvFilterOperator::IsNotWhitespace, CsvFilterOperator::NumberEquals,
        CsvFilterOperator::GreaterThan, CsvFilterOperator::GreaterThanOrEqual,
        CsvFilterOperator::LessThan, CsvFilterOperator::LessThanOrEqual};
    for (const auto &filter : draft.filters()) {
        FilterRowState state;
        state.columnIndex = filter.columnIndex();
        state.operatorIndex = static_cast<int>(
            std::find(operatorOrder.begin(), operatorOrder.end(), filter.operation()) -
            operatorOrder.begin());
        state.value = filter.value();
        state.matchCase = filter.matchCase();
        controller->_filters.push_back(state);
    }
    for (const auto &key : draft.sortKeys()) {
        SortRowState state;
        state.columnIndex = key.columnIndex;
        state.directionIndex = key.direction == CsvTableSortDirection::Descending ? 1 : 0;
        state.kindIndex = key.kind == CsvSortKind::Number ? 1 : 0;
        controller->_sorts.push_back(state);
    }

    NSTextField *filtersHeading = label(l10n::get("Filter.Filters"));
    filtersHeading.font = [NSFont boldSystemFontOfSize:[NSFont smallSystemFontSize]];
    NSStackView *filtersStack = [NSStackView stackViewWithViews:@[]];
    filtersStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    filtersStack.alignment = NSLayoutAttributeLeading;
    filtersStack.spacing = 4;
    controller.filtersStack = filtersStack;
    NSButton *addFilterButton =
        button(l10n::get("Filter.AddCondition"), controller, @selector(onAddFilter:));

    NSButton *allRadio = [NSButton radioButtonWithTitle:l10n::get("Filter.MatchALLConditions")
                                                 target:controller
                                                 action:@selector(onCombinationChanged:)];
    NSButton *anyRadio = [NSButton radioButtonWithTitle:l10n::get("Filter.MatchANYCondition")
                                                 target:controller
                                                 action:@selector(onCombinationChanged:)];
    (draft.combination() == CsvFilterCombination::All ? allRadio : anyRadio).state =
        NSControlStateValueOn;
    controller.allRadio = allRadio;
    controller.anyRadio = anyRadio;
    NSStackView *combinationRow = [NSStackView stackViewWithViews:@[ allRadio, anyRadio ]];
    combinationRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    combinationRow.spacing = 12;

    NSTextField *sortHeading = label(l10n::get("Filter.Sorting"));
    sortHeading.font = [NSFont boldSystemFontOfSize:[NSFont smallSystemFontSize]];
    NSStackView *sortStack = [NSStackView stackViewWithViews:@[]];
    sortStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    sortStack.alignment = NSLayoutAttributeLeading;
    sortStack.spacing = 4;
    controller.sortStack = sortStack;
    NSButton *addSortButton =
        button(l10n::get("Filter.AddSortLevel"), controller, @selector(onAddSort:));

    NSTextField *countLabel = label(@"");
    controller.countLabel = countLabel;
    NSTextField *previewLabel = label(@"");
    controller.previewLabel = previewLabel;
    NSTextField *hint = label(l10n::get("Filter.TextCaseInsensitiveOrdinalOrderNumberExactDecimals"));
    hint.textColor = [NSColor secondaryLabelColor];

    NSButton *previewButton = button(l10n::get("Common.Preview"), controller, @selector(onPreview:));
    NSButton *applyButton = button(l10n::get("Filter.ApplyView"), controller, @selector(onApplyView:));
    applyButton.keyEquivalent = @"\r";
    NSButton *resetButton = button(l10n::get("Filter.ResetRules"), controller, @selector(onResetRules:));
    NSButton *cancelButton = button(l10n::get("Common.Cancel"), controller, @selector(onCancel:));
    cancelButton.keyEquivalent = @"\033";
    NSStackView *buttonRow = [NSStackView
        stackViewWithViews:@[ previewButton, applyButton, resetButton, cancelButton ]];
    buttonRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    buttonRow.spacing = 6;

    NSStackView *column = [NSStackView stackViewWithViews:@[
        filtersHeading, filtersStack, addFilterButton, combinationRow, sortHeading, sortStack,
        addSortButton, countLabel, previewLabel, hint, buttonRow
    ]];
    column.orientation = NSUserInterfaceLayoutOrientationVertical;
    column.alignment = NSLayoutAttributeLeading;
    column.spacing = 8;
    column.edgeInsets = NSEdgeInsetsMake(14, 14, 14, 14);
    column.translatesAutoresizingMaskIntoConstraints = NO;

    NSScrollView *outerScroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    outerScroll.translatesAutoresizingMaskIntoConstraints = NO;
    outerScroll.hasVerticalScroller = YES;
    outerScroll.drawsBackground = NO;
    NSClipView *clip = outerScroll.contentView;
    outerScroll.documentView = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 700, 800)];
    [outerScroll.documentView addSubview:column];
    [NSLayoutConstraint activateConstraints:@[
        [column.topAnchor constraintEqualToAnchor:outerScroll.documentView.topAnchor],
        [column.leadingAnchor constraintEqualToAnchor:outerScroll.documentView.leadingAnchor],
        [column.trailingAnchor constraintEqualToAnchor:outerScroll.documentView.trailingAnchor],
    ]];
    (void)clip;
    [window.contentView addSubview:outerScroll];
    [NSLayoutConstraint activateConstraints:@[
        [outerScroll.topAnchor constraintEqualToAnchor:window.contentView.topAnchor],
        [outerScroll.leadingAnchor constraintEqualToAnchor:window.contentView.leadingAnchor],
        [outerScroll.trailingAnchor constraintEqualToAnchor:window.contentView.trailingAnchor],
        [outerScroll.bottomAnchor constraintEqualToAnchor:window.contentView.bottomAnchor],
        [outerScroll.documentView.widthAnchor constraintEqualToAnchor:clip.widthAnchor],
    ]];

    [controller rebuildRows];
    controller.response = 0;
    [NSApp runModalForWindow:window];
    if (controller.response != 1) return std::nullopt;
    std::string error;
    auto definition = [controller buildDefinition:error];
    if (!definition.has_value()) return std::nullopt;
    return definition;
}

}  // namespace csvdlg
