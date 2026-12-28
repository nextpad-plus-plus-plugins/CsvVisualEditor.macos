// CsvApply — strict encoding representability, the host write policy, the
// conflict-checked apply coordinator and source navigation planning. Port of
// CsvEncodingProfile/Representability/ApplyPolicy, CsvEditorApplyCoordinator
// and CsvSourceNavigation. On the macOS host Scintilla is always UTF-8
// (code page 65001); the other profiles stay for policy parity and tests.
#pragma once

#include <functional>

#include "CsvEdit.h"

namespace csv {

// ── Encoding profiles ───────────────────────────────────────────────────────
struct CsvEncodingProfile {
    int codePage = 0;
    std::string webName;
};

class CsvEncodingProfiles {
public:
    static constexpr int kUtf8 = 65001;
    static constexpr int kAscii = 20127;
    static constexpr int kWindows1250 = 1250;
    static constexpr int kWindows1252 = 1252;
    static const std::vector<CsvEncodingProfile> &supported();
    static bool tryGet(int codePage, CsvEncodingProfile &profile);
};

enum class CsvEncodingRepresentabilityStatus {
    ExactRoundTrip,
    UnsupportedCodePage,
    TextNotRepresentable,
    RoundTripMismatch,
};

struct CsvEncodingRepresentabilityResult {
    CsvEncodingRepresentabilityStatus status =
        CsvEncodingRepresentabilityStatus::UnsupportedCodePage;
    int codePage = 0;
    std::string encodingWebName;  // empty when unknown
    std::optional<long long> encodedByteCount;
    bool isExact() const {
        return status == CsvEncodingRepresentabilityStatus::ExactRoundTrip;
    }
};

class CsvEncodingRepresentability {
public:
    static CsvEncodingRepresentabilityResult evaluate(int codePage, const std::string &text);
};

enum class CsvEncodingApplyPreflightStatus {
    Ready,
    HostWriteNotEnabled,
    UnsupportedCodePage,
    TextNotRepresentable,
    RoundTripMismatch,
};

struct CsvEncodingApplyPreflightResult {
    CsvEncodingApplyPreflightStatus status =
        CsvEncodingApplyPreflightStatus::UnsupportedCodePage;
    int codePage = 0;
    std::string encodingWebName;
    std::optional<long long> encodedByteCount;
    std::optional<CsvEncodingRepresentabilityResult> representability;
    bool isReady() const { return status == CsvEncodingApplyPreflightStatus::Ready; }
};

class CsvEncodingApplyPolicy {
public:
    // Throws CsvError for a code page without a profile.
    static CsvEncodingApplyPolicy create(std::vector<int> hostWriteEnabledCodePages);
    static const CsvEncodingApplyPolicy &utf8Only();
    const std::vector<int> &hostWriteEnabledCodePages() const { return orderedCodePages_; }
    CsvEncodingApplyPreflightResult evaluate(int codePage, const std::string &replacementText) const;

private:
    std::vector<int> orderedCodePages_;
};

// ── Apply coordinator ───────────────────────────────────────────────────────
// Minimal host contract for replacing an editor buffer as one undoable action.
class IEditorReplacementTarget {
public:
    virtual ~IEditorReplacementTarget() = default;
    virtual void beginUndoAction() = 0;
    virtual long long replaceWholeDocument(const std::string &text) = 0;
    virtual void setSelection(long long anchorPosition, long long caretPosition) = 0;
    virtual void endUndoAction() = 0;
};

enum class CsvEditorApplyStatus {
    NoChanges,
    Applied,
    DocumentIdentityChanged,
    CodePageChanged,
    ContentChanged,
    EncodingWriteNotEnabled,
    UnsupportedCodePage,
    TextNotRepresentable,
    EncodingRoundTripMismatch,
};

struct CsvEditorApplyResult {
    CsvEditorApplyStatus status = CsvEditorApplyStatus::NoChanges;
    int changedCellCount = 0;
    int changedRecordCount = 0;
    int insertedRowCount = 0;
    int deletedRowCount = 0;
    std::optional<std::string> replacementSha256;
    bool selectionRestored = false;
    std::optional<CsvEncodingApplyPreflightResult> encodingPreflight;
    bool wasApplied() const { return status == CsvEditorApplyStatus::Applied; }
};

class CsvEditorApplyCoordinator {
public:
    static CsvEditorApplyResult execute(CsvEditSession &session,
                                        const ActiveDocumentSnapshot &currentSnapshot,
                                        IEditorReplacementTarget &target,
                                        const CsvEncodingApplyPolicy &policy =
                                            CsvEncodingApplyPolicy::utf8Only());
    static CsvEditorApplyResult execute(CsvRowEditModel &rowModel,
                                        const ActiveDocumentSnapshot &currentSnapshot,
                                        IEditorReplacementTarget &target,
                                        const CsvEncodingApplyPolicy &policy =
                                            CsvEncodingApplyPolicy::utf8Only());
    static CsvEditorApplyResult executePlan(const CsvEditorReplacementPlan &plan,
                                            const ActiveDocumentSnapshot &currentSnapshot,
                                            IEditorReplacementTarget &target,
                                            const CsvEncodingApplyPolicy &policy);
};

// ── Source navigation ───────────────────────────────────────────────────────
struct CsvSourceNavigationAddress {
    int sourceRecordIndex = 0;
    std::optional<int> columnIndex;
};

enum class CsvSourceNavigationStatus {
    Ready,
    DocumentIdentityChanged,
    CodePageChanged,
    ContentChanged,
    SourceRecordUnavailable,
    SourceColumnUnavailable,
    UnsupportedCodePage,
    PositionEncodingFailed,
    EditorByteLengthMismatch,
};

struct CsvSourceNavigationPlan {
    CsvSourceNavigationStatus status = CsvSourceNavigationStatus::SourceRecordUnavailable;
    CsvSourceNavigationAddress address;
    std::optional<CsvSourceSpan> characterSpan;
    long long anchorBytePosition = 0;
    long long caretBytePosition = 0;
    bool isReady() const { return status == CsvSourceNavigationStatus::Ready; }
};

class CsvScintillaPositionMapper {
public:
    // Maps a snapshot byte offset to the byte position Scintilla uses for the
    // given code page. For UTF-8 these are identical.
    static bool tryMapCharacterOffset(const std::string &text, int characterOffset, int codePage,
                                      long long &bytePosition);
    static bool tryGetStrictDocumentByteLength(const std::string &text, int codePage,
                                               long long &byteLength);
};

class CsvSourceNavigationPlanner {
public:
    static CsvSourceNavigationPlan create(const ActiveDocumentSnapshot &sourceSnapshot,
                                          const ActiveDocumentSnapshot &currentSnapshot,
                                          const CsvParseResult &parseResult,
                                          const CsvSourceNavigationAddress &address);
};

}  // namespace csv
