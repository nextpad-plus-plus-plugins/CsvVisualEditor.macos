// CsvVisualEditor — Nextpad++ (macOS) plugin entry point. Port of
// CsvVisualEditor Main.cs: menu commands, the docked grid panel, the active
// document reader and the single-undo replacement target.
//
// 1.1.4-compatible by design: only long-dispatched host messages are used
// (DMM panel trio + SETPANELINFO, GETFULLCURRENTPATH, ISDARKMODEENABLED,
// GETPLUGINSCONFIGDIR) and plain Scintilla. No 1.1.5-only calls.
#import <Cocoa/Cocoa.h>

#include <dlfcn.h>

#include <optional>
#include <string>

#include "Scintilla.h"
#include "NppPluginInterfaceMac.h"

#include "CsvApply.h"
#include "CsvEdit.h"
#import "CsvDialogs.h"
#import "CsvGridPanel.h"
#import "CsvHost.h"
#import "CsvL10n.h"

using namespace csv;

static NppData gNppData;
static FuncItem gFuncItems[7];
static CsvGridPanelController *gPanel = nil;
static uintptr_t gPanelHandle = 0;
static bool gPanelVisible = false;

static intptr_t npp(uint32_t message, uintptr_t wParam = 0, intptr_t lParam = 0) {
    return gNppData._sendMessage(gNppData._nppHandle, message, wParam, lParam);
}

static NppHandle activeScintilla() {
    int view = 0;
    npp(NPPM_GETCURRENTSCINTILLA, 0, (intptr_t)&view);
    return view == 1 ? gNppData._scintillaSecondHandle : gNppData._scintillaMainHandle;
}

static intptr_t sci(uint32_t message, uintptr_t wParam = 0, intptr_t lParam = 0) {
    return gNppData._sendMessage(activeScintilla(), message, wParam, lParam);
}

// ───────────────────────────── Host bridge ──────────────────────────────────

namespace csvhost {

std::optional<ActiveDocumentSnapshot> readActiveDocument(std::string &error) {
    const long long byteLength = sci(SCI_GETLENGTH);
    if (byteLength > kMaximumSnapshotBytes) {
        error = std::string(l10n::format("Host.TheActiveDocumentIsBytesTheCurrentSafe", @[
                                l10n::formatNumber(byteLength),
                                l10n::formatNumber(kMaximumSnapshotBytes)
                            ]).UTF8String);
        return std::nullopt;
    }
    std::string text(static_cast<size_t>(byteLength), '\0');
    if (byteLength > 0) sci(SCI_GETTEXT, static_cast<uintptr_t>(byteLength + 1), (intptr_t)text.data());
    char path[4096] = {0};
    npp(NPPM_GETFULLCURRENTPATH, sizeof(path), (intptr_t)path);
    const int codePage = static_cast<int>(sci(SCI_GETCODEPAGE));
    const long long caret = sci(SCI_GETCURRENTPOS);
    const long long anchor = sci(SCI_GETANCHOR);
    const bool modified = sci(SCI_GETMODIFY) != 0;
    return ActiveDocumentSnapshot::create(path, std::move(text), byteLength,
                                          codePage == 0 ? 65001 : codePage, caret, anchor,
                                          modified, [NSDate date].timeIntervalSince1970);
}

namespace {
// Thin Scintilla adapter for one-transaction whole-document replacement.
class NppEditorReplacementTarget : public IEditorReplacementTarget {
public:
    void beginUndoAction() override { sci(SCI_BEGINUNDOACTION); }
    long long replaceWholeDocument(const std::string &text) override {
        sci(SCI_SETTARGETSTART, 0);
        sci(SCI_SETTARGETEND, static_cast<uintptr_t>(sci(SCI_GETLENGTH)));
        sci(SCI_REPLACETARGET, text.size(), (intptr_t)text.data());
        return sci(SCI_GETLENGTH);
    }
    void setSelection(long long anchor, long long caret) override {
        sci(SCI_SETSEL, static_cast<uintptr_t>(anchor), static_cast<intptr_t>(caret));
    }
    void endUndoAction() override { sci(SCI_ENDUNDOACTION); }
};

// The host's explicit write authorization (CsvHostApplyCoordinator parity):
// UTF-8 plus the owner-accepted Windows-1250, strictly validated.
const CsvEncodingApplyPolicy &hostPolicy() {
    static const CsvEncodingApplyPolicy policy = CsvEncodingApplyPolicy::create(
        {CsvEncodingProfiles::kUtf8, CsvEncodingProfiles::kWindows1250});
    return policy;
}
}  // namespace

CsvEditorApplyResult applyModel(CsvRowEditModel &model,
                                const ActiveDocumentSnapshot &currentSnapshot) {
    NppEditorReplacementTarget target;
    return CsvEditorApplyCoordinator::execute(model, currentSnapshot, target, hostPolicy());
}

void setEditorSelection(long long anchor, long long caret) {
    sci(SCI_SETSEL, static_cast<uintptr_t>(anchor), static_cast<intptr_t>(caret));
}

bool isDarkModeEnabled() { return npp(NPPM_ISDARKMODEENABLED) != 0; }

}  // namespace csvhost

// ───────────────────────────── Panel plumbing ───────────────────────────────

static NSString *resourceDirectory() {
    Dl_info info{};
    if (dladdr((const void *)&resourceDirectory, &info) != 0 && info.dli_fname != nullptr) {
        NSString *dylibPath = @(info.dli_fname);
        return [[dylibPath stringByDeletingLastPathComponent]
            stringByAppendingPathComponent:@"resources/l10n"];
    }
    return @"";
}

static void ensurePanel() {
    if (gPanel == nil) gPanel = [[CsvGridPanelController alloc] init];
    if (gPanelHandle == 0) {
        gPanelHandle = static_cast<uintptr_t>(
            npp(NPPM_DMM_REGISTERPANEL, (uintptr_t)gPanel.rootView,
                (intptr_t)l10n::get("Common.Table").UTF8String));
        if (gPanelHandle != 0) {
            // Fleet standard: register restore metadata, no dock-side hint.
            NppPanelInfo info;
            info.moduleName = "CsvVisualEditor";
            info.cmdIndex = 0;  // "Open Visual Table" toggles the panel
            npp(NPPM_DMM_SETPANELINFO, gPanelHandle, (intptr_t)&info);
        }
    }
}

static void showPanel() {
    ensurePanel();
    if (gPanelHandle != 0) {
        npp(NPPM_DMM_SHOWPANEL, gPanelHandle);
        gPanelVisible = true;
    }
}

static void hidePanel() {
    if (gPanelHandle != 0) {
        npp(NPPM_DMM_HIDEPANEL, gPanelHandle);
        gPanelVisible = false;
    }
}

// ───────────────────────────── Menu commands ────────────────────────────────

static void cmdToggleDialog() {
    if (gPanel == nil || gPanelHandle == 0) {
        showPanel();
        [gPanel loadActiveDocument];
        return;
    }
    if (gPanelVisible) {
        hidePanel();
    } else {
        showPanel();
        [gPanel panelShown];
    }
}

static void cmdRefreshTable() {
    if (gPanel == nil || gPanelHandle == 0) {
        cmdToggleDialog();
        return;
    }
    if (gPanel.isEditMode) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"CSV Visual Editor";
        alert.informativeText = l10n::get("Host.RefreshIsDisabledWhileEditModeIsActive");
        [alert runModal];
        return;
    }
    if (!gPanelVisible) showPanel();
    [gPanel loadActiveDocument];
}

static void cmdFilterSort() {
    if (gPanel == nil || gPanelHandle == 0) {
        cmdToggleDialog();
        return;
    }
    if (!gPanelVisible) showPanel();
    [gPanel showDataViewDialog];
}

static void cmdColumnSummary() {
    if (gPanel == nil || gPanelHandle == 0) {
        cmdToggleDialog();
        return;
    }
    if (!gPanelVisible) showPanel();
    [gPanel showColumnSummary];
}

static void cmdAbout() { csvdlg::runAboutDialog(nil); }

static void cmdCellDetails() {
    if (gPanel == nil || gPanelHandle == 0) {
        cmdToggleDialog();
        return;
    }
    if (!gPanelVisible) showPanel();
    [gPanel showCellDetails];
}

// ───────────────────────────── Plugin exports ───────────────────────────────

extern "C" {

NPP_EXPORT void setInfo(struct NppData nppData) { gNppData = nppData; }

NPP_EXPORT const char *getName(void) { return "CSV Visual Editor"; }

NPP_EXPORT FuncItem *getFuncsArray(int *nbF) {
    // Localized captions require the catalogs; load them before READY so the
    // menu is translated from the first build (the host copies these strings).
    l10n::initializeFromHost(resourceDirectory());
    struct Command {
        const char *key;
        PFUNCPLUGINCMD callback;
    };
    static ShortcutKey openKey = {false, true, false, false, 0x79 /* VK_F10 */};
    const Command commands[] = {
        {"Native.OpenTable", cmdToggleDialog},     {"Native.RefreshTable", cmdRefreshTable},
        {"Native.FilterSort", cmdFilterSort},      {"Native.ColumnSummary", cmdColumnSummary},
        {"-", nullptr},                       {"Common.About", cmdAbout},
        {"Cell.Title", cmdCellDetails},
    };
    for (size_t i = 0; i < 7; i++) {
        const std::string name =
            commands[i].key[0] == '-' ? "-" : l10n::getStd(commands[i].key);
        strncpy(gFuncItems[i]._itemName, name.c_str(), NPP_MENU_ITEM_SIZE - 1);
        gFuncItems[i]._itemName[NPP_MENU_ITEM_SIZE - 1] = '\0';
        gFuncItems[i]._pFunc = commands[i].callback;
        gFuncItems[i]._init2Check = false;
        gFuncItems[i]._pShKey = nullptr;
    }
    gFuncItems[0]._pShKey = &openKey;  // Alt+F10, the upstream default
    *nbF = 7;
    return gFuncItems;
}

NPP_EXPORT void beNotified(struct SCNotification *notification) {
    if (notification == nullptr) return;
    switch (notification->nmhdr.code) {
        case NPPN_READY:
            // Nothing eager: the panel and edit model are created on demand.
            break;
        case NPPN_DARKMODECHANGED:
            [gPanel darkModeChanged];
            break;
        case NPPN_SHUTDOWN:
            if (gPanelHandle != 0) {
                npp(NPPM_DMM_UNREGISTERPANEL, gPanelHandle);
                gPanelHandle = 0;
            }
            gPanel = nil;
            break;
        default:
            break;
    }
}

NPP_EXPORT intptr_t messageProc(uint32_t message, uintptr_t wParam, intptr_t lParam) {
    (void)message;
    (void)wParam;
    (void)lParam;
    return 1;
}

NPP_EXPORT int isUnicode(void) { return 1; }

}  // extern "C"
