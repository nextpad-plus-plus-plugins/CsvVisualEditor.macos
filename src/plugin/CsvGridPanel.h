// CsvGridPanel — the docked CSV Visual Editor panel: command strips, search
// bar, Table/Diagnostics tabs, the data grid and the status line. AppKit
// reimplementation of the WinForms CsvGridForm on top of the ported core.
#pragma once

#import <Cocoa/Cocoa.h>

@interface CsvGridPanelController : NSObject <NSTableViewDataSource, NSTableViewDelegate,
                                              NSTextFieldDelegate, NSSearchFieldDelegate>

@property(nonatomic, readonly) NSView *rootView;
@property(nonatomic, readonly) BOOL isEditMode;

- (instancetype)init;

// Reads the active document and (re)builds the table (no-op in edit mode when
// `force` is NO, mirroring the Windows RefreshRequested gate).
- (void)loadActiveDocument;

// Menu entry points (also reachable from the panel itself).
- (void)showDataViewDialog;
- (void)showColumnSummary;
- (void)showCellDetails;

// Host notifications.
- (void)darkModeChanged;
- (void)panelShown;

@end
