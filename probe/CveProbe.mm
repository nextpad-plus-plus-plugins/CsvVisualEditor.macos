// CveProbe — in-app validation probe for CsvVisualEditor.macos. NOT part of
// the plugin. Installed as plugins/CveProbe/CveProbe.dylib next to the plugin,
// it drives the real app from NPPN_READY and writes [PASS]/[FAIL] lines plus a
// final "RESULT: ..." to /tmp/claude-502/cve-probe/cve-probe.log, then touches
// /tmp/claude-502/cve-probe/cve-probe-done.
//
// Driver pattern (host bead nppmac-c3e.19): a REPEATING NSTimer pump with a
// due-time ledger; waits across tab churn are pure waits. The plugin menu walk
// matches top.submenu.title == "Plugins" (session lore: the top item's own
// title is no longer "Plugins").
//
// Compile (from the repo root):
//   clang++ -std=c++17 -fobjc-arc -ObjC++ -dynamiclib -O2 -arch arm64 -arch x86_64 \
//     -I ../../notepad-plus-plus-macos/src -I ../../notepad-plus-plus-macos/scintilla/include \
//     -framework Cocoa -o probe/CveProbe.dylib probe/CveProbe.mm

#import <Cocoa/Cocoa.h>

#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "Scintilla.h"
#include "NppPluginInterfaceMac.h"

#define IDM_FILE_CLOSE 41003

static NppData g_npp;
static FuncItem g_item[1];
static FILE *g_log = nullptr;
static int g_pass = 0, g_fail = 0;
static NSTimer *g_pump = nil;
static int g_pendingStep = -1;
static CFAbsoluteTime g_due = 0;
static bool g_inPump = false;

static const char *kDir = "/tmp/claude-502/cve-probe";
static NSString *const kFixturePath = @"/tmp/claude-502/cve-probe/cve-test.csv";

static intptr_t npp(uint32_t msg, uintptr_t w = 0, intptr_t l = 0) {
    return g_npp._sendMessage(g_npp._nppHandle, msg, w, l);
}
static uintptr_t sciHandle() {
    int view = 0;
    npp(NPPM_GETCURRENTSCINTILLA, 0, (intptr_t)&view);
    return view == 1 ? g_npp._scintillaSecondHandle : g_npp._scintillaMainHandle;
}
static intptr_t sci(uint32_t msg, uintptr_t w = 0, intptr_t l = 0) {
    return g_npp._sendMessage(sciHandle(), msg, w, l);
}

static void logLine(const char *fmt, ...) {
    if (!g_log) return;
    va_list args;
    va_start(args, fmt);
    vfprintf(g_log, fmt, args);
    va_end(args);
    fputc('\n', g_log);
    fflush(g_log);
}

static void check(bool ok, const char *what) {
    (ok ? g_pass : g_fail)++;
    logLine("[%s] %s", ok ? "PASS" : "FAIL", what);
}

static void next(int step, double delaySeconds) {
    g_pendingStep = step;
    g_due = CFAbsoluteTimeGetCurrent() + delaySeconds;
}

static void finish() {
    logLine("RESULT: %s (%d pass, %d fail)", g_fail ? "FAILURES" : "ALL PASS", g_pass, g_fail);
    if (g_log) fclose(g_log);
    g_log = nullptr;
    char done[256];
    snprintf(done, sizeof(done), "%s/cve-probe-done", kDir);
    FILE *marker = fopen(done, "w");
    if (marker) fclose(marker);
    [g_pump invalidate];
    g_pump = nil;
}

static bool invokePluginCommand(const char *pluginName, const char *itemTitle) {
    NSMenu *mainMenu = [NSApp mainMenu];
    for (NSMenuItem *top in mainMenu.itemArray) {
        if (![top.submenu.title isEqualToString:@"Plugins"]) continue;
        for (NSMenuItem *pluginItem in top.submenu.itemArray) {
            if (![pluginItem.title isEqualToString:@(pluginName)]) continue;
            NSMenu *submenu = pluginItem.submenu;
            for (NSInteger i = 0; i < (NSInteger)submenu.itemArray.count; ++i) {
                if ([submenu.itemArray[(NSUInteger)i].title isEqualToString:@(itemTitle)]) {
                    [submenu performActionForItemAtIndex:i];
                    return true;
                }
            }
            logLine("  menu '%s' found but item '%s' missing", pluginName, itemTitle);
            return false;
        }
    }
    return false;
}

// Finds the panel's data table: an NSTableView whose column 0 is titled "#".
static NSTableView *findPanelTable() {
    for (NSWindow *window in [NSApp windows]) {
        if (!window.contentView) continue;
        NSMutableArray<NSView *> *queue = [NSMutableArray arrayWithObject:window.contentView];
        while (queue.count) {
            NSView *view = queue.firstObject;
            [queue removeObjectAtIndex:0];
            if ([view isKindOfClass:[NSTableView class]]) {
                NSTableView *table = (NSTableView *)view;
                if (table.tableColumns.count > 0 &&
                    [table.tableColumns[0].identifier isEqualToString:@"#"] &&
                    !view.isHiddenOrHasHiddenAncestor)
                    return table;
            }
            [queue addObjectsFromArray:view.subviews];
        }
    }
    return nil;
}

static NSTextField *cellField(NSTableView *table, NSInteger row, NSInteger column) {
    NSView *cell = [table viewAtColumn:column row:row makeIfNecessary:YES];
    return [cell isKindOfClass:[NSTextField class]] ? (NSTextField *)cell : nil;
}

static void step(int index);

static void pump() {
    if (g_inPump) return;
    g_inPump = true;
    if (g_pendingStep >= 0 && CFAbsoluteTimeGetCurrent() >= g_due) {
        const int idx = g_pendingStep;
        g_pendingStep = -1;
        step(idx);
    }
    g_inPump = false;
}

static void step(int index) {
    switch (index) {
        case 1: {
            // Fixture: 4 data rows + header, one quoted multiline cell.
            const char *fixture =
                "Name,Age,City\n"
                "Anna,42,Budapest\n"
                "Bela,38,\"Sze,ged\"\n"
                "Cecil,55,Debrecen\n"
                "Dora,29,Pecs\n";
            FILE *f = fopen(kFixturePath.UTF8String, "w");
            if (f) {
                fwrite(fixture, 1, strlen(fixture), f);
                fclose(f);
            }
            check(npp(NPPM_DOOPEN, 0, (intptr_t)kFixturePath.UTF8String) == 1,
                  "DOOPEN cve-test.csv");
            next(2, 1.2);
            break;
        }
        case 2: {
            check(invokePluginCommand("CSV Visual Editor", "Open Visual Table"),
                  "menu item 'Open Visual Table' invoked");
            next(3, 2.0);  // panel registration + background build
            break;
        }
        case 3: {
            NSTableView *table = findPanelTable();
            check(table != nil, "panel data table is on screen");
            if (table == nil) {
                finish();
                return;
            }
            check(table.numberOfRows == 4, "4 data rows displayed (header excluded)");
            check(table.tableColumns.count == 4, "3 data columns + row indicator");
            NSTextField *cell = cellField(table, 1, 3);  // Bela's city
            check(cell != nil &&
                      [cell.attributedStringValue.string containsString:@"Sze,ged"],
                  "quoted delimiter cell decoded ('Sze,ged')");
            next(4, 0.3);
            break;
        }
        case 4: {
            // Edit through Scintilla, then Refresh Table re-reads the buffer.
            const char *replacement =
                "Name,Age,City\n"
                "Anna,42,Budapest\n"
                "Zoltan,61,Szeged\n";
            sci(SCI_SETTEXT, 0, (intptr_t)replacement);
            check(invokePluginCommand("CSV Visual Editor", "Refresh Table"),
                  "menu item 'Refresh Table' invoked");
            next(5, 1.5);
            break;
        }
        case 5: {
            NSTableView *table = findPanelTable();
            check(table != nil && table.numberOfRows == 2, "refresh shows the 2 new data rows");
            NSTextField *cell = table != nil ? cellField(table, 1, 1) : nil;
            check(cell != nil && [cell.attributedStringValue.string isEqualToString:@"Zoltan"],
                  "refreshed cell content is 'Zoltan'");
            // Drop the fixture tab without saving; the panel stays open.
            sci(SCI_SETSAVEPOINT);
            npp(NPPM_MENUCOMMAND, 0, IDM_FILE_CLOSE);
            next(6, 1.2);
            break;
        }
        case 6: {
            // Hide the panel again (toggle) so the user session stays clean.
            check(invokePluginCommand("CSV Visual Editor", "Open Visual Table"),
                  "panel toggle (hide) invoked");
            finish();
            break;
        }
    }
}

extern "C" {

NPP_EXPORT void setInfo(struct NppData data) { g_npp = data; }

NPP_EXPORT const char *getName() { return "CveProbe"; }

static void probeNoop() {}

NPP_EXPORT FuncItem *getFuncsArray(int *count) {
    strncpy(g_item[0]._itemName, "CveProbe (no-op)", sizeof(g_item[0]._itemName) - 1);
    g_item[0]._pFunc = &probeNoop;
    g_item[0]._pShKey = nullptr;
    *count = 1;
    return g_item;
}

NPP_EXPORT void beNotified(SCNotification *notification) {
    if (!notification || notification->nmhdr.code != NPPN_READY) return;
    mkdir("/tmp/claude-502", 0755);
    mkdir(kDir, 0755);
    char path[256];
    snprintf(path, sizeof(path), "%s/cve-probe.log", kDir);
    g_log = fopen(path, "w");
    logLine("CveProbe start");
    g_pump = [NSTimer timerWithTimeInterval:0.1 repeats:YES block:^(NSTimer *) { pump(); }];
    [NSRunLoop.mainRunLoop addTimer:g_pump forMode:NSRunLoopCommonModes];
    next(1, 6.0);  // full-set slots build the Plugins menu well after READY
}

NPP_EXPORT intptr_t messageProc(uint32_t, uintptr_t, intptr_t) { return 1; }

NPP_EXPORT int isUnicode() { return 1; }

}  // extern "C"
