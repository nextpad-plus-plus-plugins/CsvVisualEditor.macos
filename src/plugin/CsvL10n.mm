#import "CsvL10n.h"

namespace l10n {

namespace {

NSDictionary<NSString *, NSString *> *gMessages = nil;   // key -> translated text
NSDictionary<NSString *, NSString *> *gFallback = nil;   // key -> English text
NSString *gLanguageName = @"English";

NSDictionary<NSString *, NSString *> *loadCatalog(NSString *directory, NSString *code) {
    NSString *path = [directory stringByAppendingPathComponent:
                                    [NSString stringWithFormat:@"%@.json", code]];
    NSData *data = [NSData dataWithContentsOfFile:path];
    if (data == nil) return nil;
    NSError *error = nil;
    NSDictionary *root = [NSJSONSerialization JSONObjectWithData:data options:0 error:&error];
    if (![root isKindOfClass:[NSDictionary class]]) return nil;
    NSDictionary *messages = root[@"messages"];
    if (![messages isKindOfClass:[NSDictionary class]]) return nil;
    NSMutableDictionary<NSString *, NSString *> *out = [NSMutableDictionary dictionary];
    [messages enumerateKeysAndObjectsUsingBlock:^(NSString *key, id value, BOOL *) {
        if ([value isKindOfClass:[NSDictionary class]] &&
            [value[@"text"] isKindOfClass:[NSString class]])
            out[key] = value[@"text"];
    }];
    return out;
}

// Maps the host's language stem (english.xml stem in NSUserDefaults) to a
// translated catalog code. Unknown stems fall back to English.
NSString *codeForHostLanguage(NSString *stem) {
    if (stem.length == 0) return @"en";
    NSString *lower = stem.lowercaseString;
    struct Entry {
        const char *prefix;
        const char *code;
        const char *name;
    };
    static const Entry entries[] = {
        {"english", "en", "English"},
        {"french", "fr", "Français"},
        {"spanish", "es", "Español"},
        {"hungarian", "hu", "Magyar"},
        {"arabic", "ar", "العربية"},
        {"hindi", "hi", "हिन्दी"},
        {"chinese", "zh-CN", "简体中文"},
        {"taiwanese", "zh-CN", "简体中文"},
    };
    for (const auto &entry : entries) {
        if ([lower hasPrefix:@(entry.prefix)]) {
            gLanguageName = @(entry.name);
            return @(entry.code);
        }
    }
    return @"en";
}

}  // namespace

void initializeFromHost(NSString *resourceDirectory) {
    gFallback = loadCatalog(resourceDirectory, @"en") ?: @{};
    NSString *stem = [[NSUserDefaults standardUserDefaults] stringForKey:@"language"];
    NSString *code = codeForHostLanguage(stem);
    gMessages = [code isEqualToString:@"en"] ? gFallback
                                             : (loadCatalog(resourceDirectory, code) ?: gFallback);
    if (gMessages == gFallback && ![code isEqualToString:@"en"]) gLanguageName = @"English";
}

NSString *get(const char *key) {
    NSString *k = @(key);
    NSString *text = gMessages[k] ?: gFallback[k];
    return text ?: k;
}

std::string getStd(const char *key) { return std::string(get(key).UTF8String); }

NSString *formatNumber(long long value) {
    static NSNumberFormatter *formatter = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        formatter = [[NSNumberFormatter alloc] init];
        formatter.numberStyle = NSNumberFormatterDecimalStyle;
    });
    return [formatter stringFromNumber:@(value)];
}

NSString *format(const char *key, NSArray<NSString *> *arguments) {
    NSString *pattern = get(key);
    NSMutableString *out = [NSMutableString string];
    const NSUInteger length = pattern.length;
    NSUInteger i = 0;
    while (i < length) {
        unichar c = [pattern characterAtIndex:i];
        if (c == '{' && i + 1 < length) {
            // Parse {index} or {index:format}; "{{" is a literal brace.
            if ([pattern characterAtIndex:i + 1] == '{') {
                [out appendString:@"{"];
                i += 2;
                continue;
            }
            NSUInteger close = [pattern rangeOfString:@"}"
                                              options:0
                                                range:NSMakeRange(i, length - i)].location;
            if (close != NSNotFound) {
                NSString *body = [pattern substringWithRange:NSMakeRange(i + 1, close - i - 1)];
                NSArray<NSString *> *parts = [body componentsSeparatedByString:@":"];
                const NSInteger index = parts.firstObject.integerValue;
                if (index >= 0 && static_cast<NSUInteger>(index) < arguments.count) {
                    [out appendString:arguments[static_cast<NSUInteger>(index)]];
                    i = close + 1;
                    continue;
                }
            }
        }
        if (c == '}' && i + 1 < length && [pattern characterAtIndex:i + 1] == '}') {
            [out appendString:@"}"];
            i += 2;
            continue;
        }
        [out appendFormat:@"%C", c];
        i++;
    }
    return out;
}

NSString *languageName() { return gLanguageName; }

}  // namespace l10n
