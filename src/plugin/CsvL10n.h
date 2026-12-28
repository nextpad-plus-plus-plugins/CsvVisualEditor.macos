// CsvL10n — embedded, keyed interface resources, loaded from the plugin's
// resources/l10n/*.json catalogs (the upstream translation data, verbatim).
// The display language never changes data parsing or document values. The host
// does not dispatch NPPM_GETNATIVELANGFILENAME on macOS, so the language is
// read once from the host's NSUserDefaults "language" key at NPPN_READY
// (upstream itself applies language changes only at the next startup).
#pragma once

#import <Foundation/Foundation.h>

#include <string>

namespace l10n {

// Initializes from the host's language preference; safe to call once at READY.
void initializeFromHost(NSString *resourceDirectory);

// Returns the translated text for a key like "Table.AddRow" (English fallback).
NSString *get(const char *key);
std::string getStd(const char *key);

// .NET-style composite formatting for the catalog texts: {0}, {1:N0}, …
NSString *format(const char *key, NSArray<NSString *> *arguments);
NSString *formatNumber(long long value);  // "N0" group formatting

NSString *languageName();

}  // namespace l10n
