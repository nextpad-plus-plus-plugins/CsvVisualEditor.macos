#include "CsvApply.h"

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>

#include "CsvUtf8.h"

namespace csv {

// ── Encoding profiles ───────────────────────────────────────────────────────

const std::vector<CsvEncodingProfile> &CsvEncodingProfiles::supported() {
    static const std::vector<CsvEncodingProfile> profiles = {
        {kUtf8, "utf-8"},
        {kAscii, "us-ascii"},
        {kWindows1250, "windows-1250"},
        {kWindows1252, "windows-1252"},
    };
    return profiles;
}

bool CsvEncodingProfiles::tryGet(int codePage, CsvEncodingProfile &profile) {
    for (const auto &candidate : supported()) {
        if (candidate.codePage == codePage) {
            profile = candidate;
            return true;
        }
    }
    return false;
}

namespace {

bool isValidUtf8(const std::string &text) {
    size_t i = 0;
    const auto *b = reinterpret_cast<const unsigned char *>(text.data());
    const size_t n = text.size();
    while (i < n) {
        const unsigned char c = b[i];
        if (c < 0x80) {
            i++;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || (b[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n || (b[i + 1] & 0xC0) != 0x80 || (b[i + 2] & 0xC0) != 0x80) return false;
            const uint32_t cp = ((c & 0x0Fu) << 12) | ((b[i + 1] & 0x3Fu) << 6) | (b[i + 2] & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n || (b[i + 1] & 0xC0) != 0x80 || (b[i + 2] & 0xC0) != 0x80 ||
                (b[i + 3] & 0xC0) != 0x80)
                return false;
            const uint32_t cp = ((c & 0x07u) << 18) | ((b[i + 1] & 0x3Fu) << 12) |
                                ((b[i + 2] & 0x3Fu) << 6) | (b[i + 3] & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool cfEncodingFor(int codePage, CFStringEncoding &encoding) {
    switch (codePage) {
        case CsvEncodingProfiles::kAscii: encoding = kCFStringEncodingASCII; return true;
        case CsvEncodingProfiles::kWindows1250: encoding = kCFStringEncodingWindowsLatin2; return true;
        case CsvEncodingProfiles::kWindows1252: encoding = kCFStringEncodingWindowsLatin1; return true;
        default: return false;
    }
}

// Strict encode of UTF-8 text into the target single-byte code page, then a
// strict decode and ordinal comparison. Mirrors EncoderFallback.ExceptionFallback.
enum class StrictCodePageResult { Exact, NotRepresentable, RoundTripMismatch };

StrictCodePageResult strictRoundTrip(int codePage, const std::string &text,
                                     long long &encodedByteCount) {
    CFStringEncoding target = 0;
    if (!cfEncodingFor(codePage, target)) return StrictCodePageResult::NotRepresentable;

    CFStringRef s = CFStringCreateWithBytes(kCFAllocatorDefault,
                                            reinterpret_cast<const UInt8 *>(text.data()),
                                            static_cast<CFIndex>(text.size()),
                                            kCFStringEncodingUTF8, false);
    if (s == nullptr) return StrictCodePageResult::NotRepresentable;

    const CFIndex length = CFStringGetLength(s);
    CFIndex usedBytes = 0;
    // lossByte 0 = strict conversion; a partial conversion means not representable.
    const CFIndex converted =
        CFStringGetBytes(s, CFRangeMake(0, length), target, 0, false, nullptr, 0, &usedBytes);
    if (converted != length) {
        CFRelease(s);
        return StrictCodePageResult::NotRepresentable;
    }
    std::string encoded(static_cast<size_t>(usedBytes), '\0');
    CFIndex written = 0;
    CFStringGetBytes(s, CFRangeMake(0, length), target, 0, false,
                     reinterpret_cast<UInt8 *>(encoded.data()), usedBytes, &written);
    encoded.resize(static_cast<size_t>(written));

    // Strict decode back and compare.
    CFStringRef back = CFStringCreateWithBytes(kCFAllocatorDefault,
                                               reinterpret_cast<const UInt8 *>(encoded.data()),
                                               static_cast<CFIndex>(encoded.size()), target, false);
    StrictCodePageResult result = StrictCodePageResult::Exact;
    if (back == nullptr) {
        result = StrictCodePageResult::RoundTripMismatch;
    } else {
        CFIndex backUtf8Bytes = 0;
        const CFIndex backLength = CFStringGetLength(back);
        CFStringGetBytes(back, CFRangeMake(0, backLength), kCFStringEncodingUTF8, 0, false, nullptr,
                         0, &backUtf8Bytes);
        std::string decoded(static_cast<size_t>(backUtf8Bytes), '\0');
        CFIndex used = 0;
        CFStringGetBytes(back, CFRangeMake(0, backLength), kCFStringEncodingUTF8, 0, false,
                         reinterpret_cast<UInt8 *>(decoded.data()), backUtf8Bytes, &used);
        decoded.resize(static_cast<size_t>(used));
        if (decoded != text) result = StrictCodePageResult::RoundTripMismatch;
        CFRelease(back);
    }
    CFRelease(s);
    encodedByteCount = static_cast<long long>(encoded.size());
    return result;
}

}  // namespace

CsvEncodingRepresentabilityResult CsvEncodingRepresentability::evaluate(int codePage,
                                                                        const std::string &text) {
    CsvEncodingRepresentabilityResult result;
    result.codePage = codePage;
    CsvEncodingProfile profile;
    if (!CsvEncodingProfiles::tryGet(codePage, profile)) {
        result.status = CsvEncodingRepresentabilityStatus::UnsupportedCodePage;
        return result;
    }
    result.encodingWebName = profile.webName;

    if (codePage == CsvEncodingProfiles::kUtf8) {
        if (!isValidUtf8(text)) {
            result.status = CsvEncodingRepresentabilityStatus::TextNotRepresentable;
            return result;
        }
        result.status = CsvEncodingRepresentabilityStatus::ExactRoundTrip;
        result.encodedByteCount = static_cast<long long>(text.size());
        return result;
    }

    long long encodedByteCount = 0;
    switch (strictRoundTrip(codePage, text, encodedByteCount)) {
        case StrictCodePageResult::Exact:
            result.status = CsvEncodingRepresentabilityStatus::ExactRoundTrip;
            result.encodedByteCount = encodedByteCount;
            return result;
        case StrictCodePageResult::NotRepresentable:
            result.status = CsvEncodingRepresentabilityStatus::TextNotRepresentable;
            return result;
        case StrictCodePageResult::RoundTripMismatch:
        default:
            result.status = CsvEncodingRepresentabilityStatus::RoundTripMismatch;
            return result;
    }
}

CsvEncodingApplyPolicy CsvEncodingApplyPolicy::create(std::vector<int> hostWriteEnabledCodePages) {
    CsvEncodingApplyPolicy policy;
    std::sort(hostWriteEnabledCodePages.begin(), hostWriteEnabledCodePages.end());
    hostWriteEnabledCodePages.erase(
        std::unique(hostWriteEnabledCodePages.begin(), hostWriteEnabledCodePages.end()),
        hostWriteEnabledCodePages.end());
    for (int codePage : hostWriteEnabledCodePages) {
        CsvEncodingProfile profile;
        if (!CsvEncodingProfiles::tryGet(codePage, profile))
            throw CsvError("Every host-write-enabled code page requires an explicit profile.");
    }
    policy.orderedCodePages_ = std::move(hostWriteEnabledCodePages);
    return policy;
}

const CsvEncodingApplyPolicy &CsvEncodingApplyPolicy::utf8Only() {
    static const CsvEncodingApplyPolicy policy = create({CsvEncodingProfiles::kUtf8});
    return policy;
}

CsvEncodingApplyPreflightResult CsvEncodingApplyPolicy::evaluate(
    int codePage, const std::string &replacementText) const {
    CsvEncodingApplyPreflightResult result;
    result.codePage = codePage;
    CsvEncodingProfile profile;
    if (!CsvEncodingProfiles::tryGet(codePage, profile)) {
        result.status = CsvEncodingApplyPreflightStatus::UnsupportedCodePage;
        return result;
    }
    result.encodingWebName = profile.webName;
    if (std::find(orderedCodePages_.begin(), orderedCodePages_.end(), codePage) ==
        orderedCodePages_.end()) {
        result.status = CsvEncodingApplyPreflightStatus::HostWriteNotEnabled;
        return result;
    }
    const CsvEncodingRepresentabilityResult representability =
        CsvEncodingRepresentability::evaluate(codePage, replacementText);
    result.representability = representability;
    result.encodedByteCount = representability.encodedByteCount;
    switch (representability.status) {
        case CsvEncodingRepresentabilityStatus::ExactRoundTrip:
            result.status = CsvEncodingApplyPreflightStatus::Ready;
            break;
        case CsvEncodingRepresentabilityStatus::UnsupportedCodePage:
            result.status = CsvEncodingApplyPreflightStatus::UnsupportedCodePage;
            break;
        case CsvEncodingRepresentabilityStatus::TextNotRepresentable:
            result.status = CsvEncodingApplyPreflightStatus::TextNotRepresentable;
            break;
        case CsvEncodingRepresentabilityStatus::RoundTripMismatch:
            result.status = CsvEncodingApplyPreflightStatus::RoundTripMismatch;
            break;
    }
    return result;
}

// ── Apply coordinator ───────────────────────────────────────────────────────

namespace {

CsvEditorApplyStatus mapConflictStatus(CsvEditApplyStatus status) {
    switch (status) {
        case CsvEditApplyStatus::NoChanges: return CsvEditorApplyStatus::NoChanges;
        case CsvEditApplyStatus::DocumentIdentityChanged:
            return CsvEditorApplyStatus::DocumentIdentityChanged;
        case CsvEditApplyStatus::CodePageChanged: return CsvEditorApplyStatus::CodePageChanged;
        case CsvEditApplyStatus::ContentChanged: return CsvEditorApplyStatus::ContentChanged;
        case CsvEditApplyStatus::Ready:
        default:
            throw CsvError("A Ready plan must be executed instead of converted directly.");
    }
}

CsvEditorApplyStatus mapEncodingStatus(CsvEncodingApplyPreflightStatus status) {
    switch (status) {
        case CsvEncodingApplyPreflightStatus::HostWriteNotEnabled:
            return CsvEditorApplyStatus::EncodingWriteNotEnabled;
        case CsvEncodingApplyPreflightStatus::UnsupportedCodePage:
            return CsvEditorApplyStatus::UnsupportedCodePage;
        case CsvEncodingApplyPreflightStatus::TextNotRepresentable:
            return CsvEditorApplyStatus::TextNotRepresentable;
        case CsvEncodingApplyPreflightStatus::RoundTripMismatch:
            return CsvEditorApplyStatus::EncodingRoundTripMismatch;
        case CsvEncodingApplyPreflightStatus::Ready:
        default:
            throw CsvError(
                "A successful encoding preflight cannot be mapped to a blocked Apply status.");
    }
}

long long clampPosition(long long position, long long documentByteLength) {
    if (position <= 0) return 0;
    return std::min(position, documentByteLength);
}

}  // namespace

CsvEditorApplyResult CsvEditorApplyCoordinator::executePlan(
    const CsvEditorReplacementPlan &plan, const ActiveDocumentSnapshot &currentSnapshot,
    IEditorReplacementTarget &target, const CsvEncodingApplyPolicy &policy) {
    CsvEditorApplyResult result;
    result.changedCellCount = plan.changedCellCount;
    result.changedRecordCount = plan.changedRecordCount;
    result.insertedRowCount = plan.insertedRowCount;
    result.deletedRowCount = plan.deletedRowCount;

    if (!plan.isReady()) {
        result.status = mapConflictStatus(plan.status);
        return result;
    }
    if (!plan.replacementText.has_value())
        throw CsvError("The Ready replacement plan did not contain replacement text.");

    const CsvEncodingApplyPreflightResult preflight =
        policy.evaluate(currentSnapshot.codePage, *plan.replacementText);
    if (!preflight.isReady()) {
        result.status = mapEncodingStatus(preflight.status);
        result.encodingPreflight = preflight;
        return result;
    }

    bool selectionRestored = false;
    target.beginUndoAction();
    long long newByteLength = -1;
    try {
        newByteLength = target.replaceWholeDocument(*plan.replacementText);
        if (newByteLength < 0)
            throw CsvError("The editor replacement returned an invalid document length.");
        try {
            target.setSelection(clampPosition(currentSnapshot.anchorPosition, newByteLength),
                                clampPosition(currentSnapshot.caretPosition, newByteLength));
            selectionRestored = true;
        } catch (...) {
            // Selection restoration is non-critical after a successful atomic
            // replacement; the result records the failure.
            selectionRestored = false;
        }
    } catch (...) {
        target.endUndoAction();
        throw;
    }
    target.endUndoAction();

    result.status = CsvEditorApplyStatus::Applied;
    result.replacementSha256 = plan.replacementSha256;
    result.selectionRestored = selectionRestored;
    result.encodingPreflight = preflight;
    return result;
}

CsvEditorApplyResult CsvEditorApplyCoordinator::execute(CsvEditSession &session,
                                                        const ActiveDocumentSnapshot &currentSnapshot,
                                                        IEditorReplacementTarget &target,
                                                        const CsvEncodingApplyPolicy &policy) {
    const CsvEditApplyPlan cellPlan = session.createApplyPlan(currentSnapshot);
    CsvEditorReplacementPlan plan;
    plan.status = cellPlan.status;
    plan.changedCellCount = cellPlan.changedCellCount;
    if (cellPlan.isReady()) {
        plan.replacementText = cellPlan.preview->text;
        plan.replacementSha256 = cellPlan.preview->contentSha256;
        plan.changedCellCount = cellPlan.preview->changedCellCount;
        plan.changedRecordCount = cellPlan.preview->changedRecordCount;
    }
    return executePlan(plan, currentSnapshot, target, policy);
}

CsvEditorApplyResult CsvEditorApplyCoordinator::execute(CsvRowEditModel &rowModel,
                                                        const ActiveDocumentSnapshot &currentSnapshot,
                                                        IEditorReplacementTarget &target,
                                                        const CsvEncodingApplyPolicy &policy) {
    return executePlan(rowModel.createApplyPlan(currentSnapshot), currentSnapshot, target, policy);
}

// ── Source navigation ───────────────────────────────────────────────────────

bool CsvScintillaPositionMapper::tryMapCharacterOffset(const std::string &text, int characterOffset,
                                                       int codePage, long long &bytePosition) {
    if (characterOffset < 0 || characterOffset > static_cast<int>(text.size()))
        throw CsvError("The character offset is outside the snapshot text.");
    bytePosition = 0;
    CsvEncodingProfile profile;
    if (!CsvEncodingProfiles::tryGet(codePage, profile)) return false;
    if (codePage == CsvEncodingProfiles::kUtf8) {
        if (!isValidUtf8(text.substr(0, static_cast<size_t>(characterOffset)))) return false;
        bytePosition = characterOffset;
        return true;
    }
    long long count = 0;
    if (strictRoundTrip(codePage, text.substr(0, static_cast<size_t>(characterOffset)), count) !=
        StrictCodePageResult::Exact)
        return false;
    bytePosition = count;
    return true;
}

bool CsvScintillaPositionMapper::tryGetStrictDocumentByteLength(const std::string &text,
                                                                int codePage,
                                                                long long &byteLength) {
    byteLength = 0;
    CsvEncodingProfile profile;
    if (!CsvEncodingProfiles::tryGet(codePage, profile)) return false;
    if (codePage == CsvEncodingProfiles::kUtf8) {
        if (!isValidUtf8(text)) return false;
        byteLength = static_cast<long long>(text.size());
        return true;
    }
    return strictRoundTrip(codePage, text, byteLength) == StrictCodePageResult::Exact;
}

namespace {
CsvSourceNavigationPlan blockedPlan(const CsvSourceNavigationAddress &address,
                                    CsvSourceNavigationStatus status) {
    CsvSourceNavigationPlan plan;
    plan.status = status;
    plan.address = address;
    return plan;
}
}  // namespace

CsvSourceNavigationPlan CsvSourceNavigationPlanner::create(
    const ActiveDocumentSnapshot &sourceSnapshot, const ActiveDocumentSnapshot &currentSnapshot,
    const CsvParseResult &parseResult, const CsvSourceNavigationAddress &address) {
    CsvEditSessionBaseline baseline{sourceSnapshot.documentPath, sourceSnapshot.displayName,
                                    sourceSnapshot.contentSha256, sourceSnapshot.codePage,
                                    sourceSnapshot.capturedAtUnixTime};
    if (!baseline.isSameDocument(currentSnapshot))
        return blockedPlan(address, CsvSourceNavigationStatus::DocumentIdentityChanged);
    if (sourceSnapshot.codePage != currentSnapshot.codePage)
        return blockedPlan(address, CsvSourceNavigationStatus::CodePageChanged);
    if (sourceSnapshot.contentSha256 != currentSnapshot.contentSha256)
        return blockedPlan(address, CsvSourceNavigationStatus::ContentChanged);

    ensureParseMatchesSnapshot(sourceSnapshot.text, parseResult);

    const CsvRecord *record = nullptr;
    if (address.sourceRecordIndex < static_cast<int>(parseResult.records.size()) &&
        parseResult.records[static_cast<size_t>(address.sourceRecordIndex)].index ==
            address.sourceRecordIndex) {
        record = &parseResult.records[static_cast<size_t>(address.sourceRecordIndex)];
    } else {
        for (const auto &candidate : parseResult.records)
            if (candidate.index == address.sourceRecordIndex) {
                record = &candidate;
                break;
            }
    }
    if (record == nullptr)
        return blockedPlan(address, CsvSourceNavigationStatus::SourceRecordUnavailable);

    CsvSourceSpan span;
    if (address.columnIndex.has_value()) {
        if (*address.columnIndex >= record->fieldCount())
            return blockedPlan(address, CsvSourceNavigationStatus::SourceColumnUnavailable);
        span = record->cells[static_cast<size_t>(*address.columnIndex)].sourceSpan;
    } else {
        span = record->sourceSpan;
    }

    CsvEncodingProfile profile;
    if (!CsvEncodingProfiles::tryGet(currentSnapshot.codePage, profile))
        return blockedPlan(address, CsvSourceNavigationStatus::UnsupportedCodePage);

    long long computedByteLength = 0;
    if (!CsvScintillaPositionMapper::tryGetStrictDocumentByteLength(
            currentSnapshot.text, currentSnapshot.codePage, computedByteLength))
        return blockedPlan(address, CsvSourceNavigationStatus::PositionEncodingFailed);
    if (computedByteLength != currentSnapshot.editorByteLength)
        return blockedPlan(address, CsvSourceNavigationStatus::EditorByteLengthMismatch);

    long long startBytePosition = 0, endBytePosition = 0;
    if (!CsvScintillaPositionMapper::tryMapCharacterOffset(currentSnapshot.text, span.start,
                                                           currentSnapshot.codePage,
                                                           startBytePosition) ||
        !CsvScintillaPositionMapper::tryMapCharacterOffset(currentSnapshot.text, span.end(),
                                                           currentSnapshot.codePage,
                                                           endBytePosition))
        return blockedPlan(address, CsvSourceNavigationStatus::PositionEncodingFailed);

    if (endBytePosition < startBytePosition || endBytePosition > currentSnapshot.editorByteLength)
        return blockedPlan(address, CsvSourceNavigationStatus::PositionEncodingFailed);

    CsvSourceNavigationPlan plan;
    plan.status = CsvSourceNavigationStatus::Ready;
    plan.address = address;
    plan.characterSpan = span;
    plan.anchorBytePosition = startBytePosition;
    plan.caretBytePosition = endBytePosition;
    return plan;
}

}  // namespace csv
