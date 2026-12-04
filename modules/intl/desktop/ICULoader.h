/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * The system ICU4C, resolved at run time.
 *
 * WHY NO ICU HEADERS AND NO LINK
 *   Linux distributions put ICU's major version in every file and symbol name
 *   (libicui18n.so.78, ucol_open_78), so a binary linked against one ICU loads
 *   only where that exact version is installed. macOS ships ICU as
 *   libicucore.A.dylib and Windows 10 as icu.dll, neither with public headers.
 *   So nothing here is linked: the library is opened with dlopen/LoadLibrary
 *   and each entry point is resolved once into the table below.
 *
 *   The types and constants are declared here instead of included. ICU's C API
 *   is a stable ABI: every enum value used below has been fixed since the ICU
 *   release that introduced it, and the handles are opaque pointers.
 *
 * VERSIONS
 *   ICU 64 is the oldest accepted. Entry points newer than that are optional
 *   and null when absent; each caller checks for null and degrades.
 */

#pragma once

#include <cstdint>

namespace rnqjs::intl::icu {

using UChar = char16_t;
using UBool = int8_t;
using UErrorCode = int32_t;
using UDate = double;

constexpr UErrorCode U_ZERO_ERROR = 0;
constexpr UErrorCode U_BUFFER_OVERFLOW_ERROR = 15;
inline bool failed(UErrorCode e) {
  return e > U_ZERO_ERROR;
}

struct UEnumeration;
struct UCalendar;
struct UDateFormat;
struct UDateTimePatternGenerator;
struct UFieldPositionIterator;
struct UNumberFormatter;
struct UFormattedNumber;
struct UNumberFormat;
struct UNumberingSystem;
struct UCollator;
struct URelativeDateTimeFormatter;
struct UListFormatter;
struct ULocaleDisplayNames;
struct UBreakIterator;

struct UFieldPosition {
  int32_t field;
  int32_t beginIndex;
  int32_t endIndex;
};

/* udat.h */
constexpr int32_t UDAT_FULL = 0;
constexpr int32_t UDAT_LONG = 1;
constexpr int32_t UDAT_MEDIUM = 2;
constexpr int32_t UDAT_SHORT = 3;
constexpr int32_t UDAT_NONE = -1;
constexpr int32_t UDAT_PATTERN = -2;

/* UDateFormatField */
constexpr int32_t UDAT_ERA_FIELD = 0;
constexpr int32_t UDAT_YEAR_FIELD = 1;
constexpr int32_t UDAT_MONTH_FIELD = 2;
constexpr int32_t UDAT_DATE_FIELD = 3;
constexpr int32_t UDAT_HOUR_OF_DAY1_FIELD = 4;
constexpr int32_t UDAT_HOUR_OF_DAY0_FIELD = 5;
constexpr int32_t UDAT_MINUTE_FIELD = 6;
constexpr int32_t UDAT_SECOND_FIELD = 7;
constexpr int32_t UDAT_FRACTIONAL_SECOND_FIELD = 8;
constexpr int32_t UDAT_DAY_OF_WEEK_FIELD = 9;
constexpr int32_t UDAT_AM_PM_FIELD = 14;
constexpr int32_t UDAT_HOUR1_FIELD = 15;
constexpr int32_t UDAT_HOUR0_FIELD = 16;
constexpr int32_t UDAT_TIMEZONE_FIELD = 17;
constexpr int32_t UDAT_YEAR_WOY_FIELD = 18;
constexpr int32_t UDAT_DOW_LOCAL_FIELD = 19;
constexpr int32_t UDAT_EXTENDED_YEAR_FIELD = 20;
constexpr int32_t UDAT_TIMEZONE_RFC_FIELD = 23;
constexpr int32_t UDAT_TIMEZONE_GENERIC_FIELD = 24;
constexpr int32_t UDAT_STANDALONE_DAY_FIELD = 25;
constexpr int32_t UDAT_STANDALONE_MONTH_FIELD = 26;
constexpr int32_t UDAT_TIMEZONE_SPECIAL_FIELD = 29;
constexpr int32_t UDAT_YEAR_NAME_FIELD = 30;
constexpr int32_t UDAT_TIMEZONE_LOCALIZED_GMT_OFFSET_FIELD = 31;
constexpr int32_t UDAT_TIMEZONE_ISO_FIELD = 32;
constexpr int32_t UDAT_TIMEZONE_ISO_LOCAL_FIELD = 33;
constexpr int32_t UDAT_RELATED_YEAR_FIELD = 34;
constexpr int32_t UDAT_AM_PM_MIDNIGHT_NOON_FIELD = 35;
constexpr int32_t UDAT_FLEXIBLE_DAY_PERIOD_FIELD = 36;

/* udatpg.h */
constexpr int32_t UDATPG_MATCH_NO_OPTIONS = 0;
constexpr int32_t UDATPG_MATCH_HOUR_FIELD_LENGTH = 1 << 11;
constexpr int32_t UDATPG_ERA_FIELD = 0;
constexpr int32_t UDATPG_YEAR_FIELD = 1;
constexpr int32_t UDATPG_QUARTER_FIELD = 2;
constexpr int32_t UDATPG_MONTH_FIELD = 3;
constexpr int32_t UDATPG_WEEK_OF_YEAR_FIELD = 4;
constexpr int32_t UDATPG_WEEKDAY_FIELD = 6;
constexpr int32_t UDATPG_DAY_FIELD = 9;
constexpr int32_t UDATPG_DAYPERIOD_FIELD = 10;
constexpr int32_t UDATPG_HOUR_FIELD = 11;
constexpr int32_t UDATPG_MINUTE_FIELD = 12;
constexpr int32_t UDATPG_SECOND_FIELD = 13;
constexpr int32_t UDATPG_ZONE_FIELD = 15;
constexpr int32_t UDATPG_WIDE = 0;
constexpr int32_t UDATPG_ABBREVIATED = 1;
constexpr int32_t UDATPG_NARROW = 2;

/* ucal.h */
constexpr int32_t UCAL_DEFAULT = 0;
constexpr int32_t UCAL_GREGORIAN = 1;
constexpr int32_t UCAL_FIRST_DAY_OF_WEEK = 1;
constexpr int32_t UCAL_MINIMAL_DAYS_IN_FIRST_WEEK = 2;
constexpr int32_t UCAL_SUNDAY = 1;
constexpr int32_t UCAL_WEEKDAY = 0;
constexpr int32_t UCAL_ZONE_TYPE_CANONICAL_LOCATION = 2;

/* ucol.h */
constexpr int32_t UCOL_ALTERNATE_HANDLING = 1;
constexpr int32_t UCOL_CASE_FIRST = 2;
constexpr int32_t UCOL_CASE_LEVEL = 3;
constexpr int32_t UCOL_STRENGTH = 5;
constexpr int32_t UCOL_NUMERIC_COLLATION = 7;
constexpr int32_t UCOL_PRIMARY = 0;
constexpr int32_t UCOL_SECONDARY = 1;
constexpr int32_t UCOL_TERTIARY = 2;
constexpr int32_t UCOL_OFF = 16;
constexpr int32_t UCOL_ON = 17;
constexpr int32_t UCOL_SHIFTED = 20;
constexpr int32_t UCOL_LOWER_FIRST = 24;
constexpr int32_t UCOL_UPPER_FIRST = 25;

/* unum.h */
constexpr int32_t UNUM_DECIMAL = 1;
constexpr int32_t UNUM_DECIMAL_SEPARATOR_SYMBOL = 0;
constexpr int32_t UNUM_GROUPING_SEPARATOR_SYMBOL = 1;
constexpr int32_t UNUM_PERCENT_SYMBOL = 3;
constexpr int32_t UNUM_MINUS_SIGN_SYMBOL = 6;
constexpr int32_t UNUM_PLUS_SIGN_SYMBOL = 7;
constexpr int32_t UNUM_EXPONENTIAL_SYMBOL = 11;
constexpr int32_t UNUM_INFINITY_SYMBOL = 14;
constexpr int32_t UNUM_NAN_SYMBOL = 15;
constexpr int32_t UNUM_CURRENCY_FIELD = 7;

/* ureldatefmt.h */
constexpr int32_t UDAT_STYLE_LONG = 0;
constexpr int32_t UDAT_STYLE_SHORT = 1;
constexpr int32_t UDAT_STYLE_NARROW = 2;
constexpr int32_t UDAT_REL_UNIT_YEAR = 0;
constexpr int32_t UDAT_REL_UNIT_QUARTER = 1;
constexpr int32_t UDAT_REL_UNIT_MONTH = 2;
constexpr int32_t UDAT_REL_UNIT_WEEK = 3;
constexpr int32_t UDAT_REL_UNIT_DAY = 4;
constexpr int32_t UDAT_REL_UNIT_HOUR = 5;
constexpr int32_t UDAT_REL_UNIT_MINUTE = 6;
constexpr int32_t UDAT_REL_UNIT_SECOND = 7;

/* udisplaycontext.h */
constexpr int32_t UDISPCTX_STANDARD_NAMES = 0;
constexpr int32_t UDISPCTX_DIALECT_NAMES = 1;
constexpr int32_t UDISPCTX_CAPITALIZATION_NONE = 256;
constexpr int32_t UDISPCTX_LENGTH_FULL = 512;
constexpr int32_t UDISPCTX_LENGTH_SHORT = 513;
constexpr int32_t UDISPCTX_NO_SUBSTITUTE = 769;

/* ulistformatter.h */
constexpr int32_t ULISTFMT_TYPE_AND = 0;
constexpr int32_t ULISTFMT_TYPE_OR = 1;
constexpr int32_t ULISTFMT_TYPE_UNITS = 2;
constexpr int32_t ULISTFMT_WIDTH_WIDE = 0;
constexpr int32_t ULISTFMT_WIDTH_SHORT = 1;
constexpr int32_t ULISTFMT_WIDTH_NARROW = 2;

/* ucurr.h */
constexpr int32_t UCURR_LONG_NAME = 1;
constexpr uint32_t UCURR_ALL = 0x7fffffff;

/* uloc.h */
constexpr int32_t ULOC_LAYOUT_RTL = 1;
constexpr int32_t ULOC_VALID_LOCALE = 1;

/* ubrk.h */
constexpr int32_t UBRK_CHARACTER = 0;
constexpr int32_t UBRK_WORD = 1;
constexpr int32_t UBRK_SENTENCE = 3;
constexpr int32_t kBreakDone = -1;
constexpr int32_t UBRK_WORD_NONE_LIMIT = 100;

/*
 * X(name, return type, parameter list). REQUIRED entries exist in every ICU
 * from 64 on; the table is handed out only when all of them resolved.
 */
#define RNQJS_ICU_REQUIRED(X)                                                \
  X(u_getVersion, void, (uint8_t *))                                         \
  X(u_strToUpper, int32_t,                                                   \
    (UChar *, int32_t, const UChar *, int32_t, const char *, UErrorCode *))  \
  X(u_strToLower, int32_t,                                                   \
    (UChar *, int32_t, const UChar *, int32_t, const char *, UErrorCode *))  \
  X(uenum_next, const char *, (UEnumeration *, int32_t *, UErrorCode *))     \
  X(uenum_close, void, (UEnumeration *))                                     \
  X(uloc_getDefault, const char *, ())                                       \
  X(uloc_countAvailable, int32_t, ())                                        \
  X(uloc_getAvailable, const char *, (int32_t))                              \
  X(uloc_forLanguageTag, int32_t,                                            \
    (const char *, char *, int32_t, int32_t *, UErrorCode *))                \
  X(uloc_toLanguageTag, int32_t,                                             \
    (const char *, char *, int32_t, UBool, UErrorCode *))                    \
  X(uloc_addLikelySubtags, int32_t,                                          \
    (const char *, char *, int32_t, UErrorCode *))                           \
  X(uloc_minimizeSubtags, int32_t,                                           \
    (const char *, char *, int32_t, UErrorCode *))                           \
  X(uloc_getCountry, int32_t, (const char *, char *, int32_t, UErrorCode *)) \
  X(uloc_setKeywordValue, int32_t,                                           \
    (const char *, const char *, char *, int32_t, UErrorCode *))             \
  X(uloc_getCharacterOrientation, int32_t, (const char *, UErrorCode *))     \
  X(uloc_getKeywordValue, int32_t,                                           \
    (const char *, const char *, char *, int32_t, UErrorCode *))             \
  X(ucal_openTimeZones, UEnumeration *, (UErrorCode *))                      \
  X(ucal_openTimeZoneIDEnumeration, UEnumeration *,                          \
    (int32_t, const char *, const int32_t *, UErrorCode *))                  \
  X(ucal_getCanonicalTimeZoneID, int32_t,                                    \
    (const UChar *, int32_t, UChar *, int32_t, UBool *, UErrorCode *))       \
  X(ucal_getDefaultTimeZone, int32_t, (UChar *, int32_t, UErrorCode *))      \
  X(ucal_open, UCalendar *,                                                  \
    (const UChar *, int32_t, const char *, int32_t, UErrorCode *))           \
  X(ucal_close, void, (UCalendar *))                                         \
  X(ucal_clone, UCalendar *, (const UCalendar *, UErrorCode *))              \
  X(ucal_setGregorianChange, void, (UCalendar *, UDate, UErrorCode *))       \
  X(ucal_getType, const char *, (const UCalendar *, UErrorCode *))           \
  X(ucal_getAttribute, int32_t, (const UCalendar *, int32_t))                \
  X(ucal_getDayOfWeekType, int32_t,                                          \
    (const UCalendar *, int32_t, UErrorCode *))                              \
  X(ucal_getKeywordValuesForLocale, UEnumeration *,                          \
    (const char *, const char *, UBool, UErrorCode *))                       \
  X(udat_open, UDateFormat *,                                                \
    (int32_t, int32_t, const char *, const UChar *, int32_t, const UChar *,  \
     int32_t, UErrorCode *))                                                 \
  X(udat_close, void, (UDateFormat *))                                       \
  X(udat_format, int32_t,                                                    \
    (const UDateFormat *, UDate, UChar *, int32_t, UFieldPosition *,         \
     UErrorCode *))                                                          \
  X(udat_formatForFields, int32_t,                                           \
    (const UDateFormat *, UDate, UChar *, int32_t, UFieldPositionIterator *, \
     UErrorCode *))                                                          \
  X(udat_toPattern, int32_t,                                                 \
    (const UDateFormat *, UBool, UChar *, int32_t, UErrorCode *))            \
  X(udat_getCalendar, const UCalendar *, (const UDateFormat *))              \
  X(udat_setCalendar, void, (UDateFormat *, const UCalendar *))              \
  X(ufieldpositer_open, UFieldPositionIterator *, (UErrorCode *))            \
  X(ufieldpositer_close, void, (UFieldPositionIterator *))                   \
  X(ufieldpositer_next, int32_t,                                             \
    (UFieldPositionIterator *, int32_t *, int32_t *))                        \
  X(udatpg_open, UDateTimePatternGenerator *, (const char *, UErrorCode *))  \
  X(udatpg_close, void, (UDateTimePatternGenerator *))                       \
  X(udatpg_getBestPatternWithOptions, int32_t,                               \
    (UDateTimePatternGenerator *, const UChar *, int32_t, int32_t, UChar *,  \
     int32_t, UErrorCode *))                                                 \
  X(udatpg_getFieldDisplayName, int32_t,                                     \
    (const UDateTimePatternGenerator *, int32_t, int32_t, UChar *, int32_t,  \
     UErrorCode *))                                                          \
  X(unumf_openForSkeletonAndLocale, UNumberFormatter *,                      \
    (const UChar *, int32_t, const char *, UErrorCode *))                    \
  X(unumf_openResult, UFormattedNumber *, (UErrorCode *))                    \
  X(unumf_formatDouble, void,                                                \
    (const UNumberFormatter *, double, UFormattedNumber *, UErrorCode *))    \
  X(unumf_formatDecimal, void,                                               \
    (const UNumberFormatter *, const char *, int32_t, UFormattedNumber *,    \
     UErrorCode *))                                                          \
  X(unumf_resultToString, int32_t,                                           \
    (const UFormattedNumber *, UChar *, int32_t, UErrorCode *))              \
  X(unumf_resultNextFieldPosition, UBool,                                    \
    (const UFormattedNumber *, UFieldPosition *, UErrorCode *))              \
  X(unumf_close, void, (UNumberFormatter *))                                 \
  X(unumf_closeResult, void, (UFormattedNumber *))                           \
  X(unum_open, UNumberFormat *,                                              \
    (int32_t, const UChar *, int32_t, const char *, void *, UErrorCode *))   \
  X(unum_close, void, (UNumberFormat *))                                     \
  X(unum_getSymbol, int32_t,                                                 \
    (const UNumberFormat *, int32_t, UChar *, int32_t, UErrorCode *))        \
  X(unumsys_open, UNumberingSystem *, (const char *, UErrorCode *))          \
  X(unumsys_close, void, (UNumberingSystem *))                               \
  X(unumsys_getName, const char *, (const UNumberingSystem *))               \
  X(unumsys_isAlgorithmic, UBool, (const UNumberingSystem *))                \
  X(unumsys_getRadix, int32_t, (const UNumberingSystem *))                   \
  X(unumsys_getDescription, int32_t,                                         \
    (const UNumberingSystem *, UChar *, int32_t, UErrorCode *))              \
  X(unumsys_openAvailableNames, UEnumeration *, (UErrorCode *))              \
  X(ucol_open, UCollator *, (const char *, UErrorCode *))                    \
  X(ucol_close, void, (UCollator *))                                         \
  X(ucol_setAttribute, void, (UCollator *, int32_t, int32_t, UErrorCode *))  \
  X(ucol_getLocaleByType, const char *,                                      \
    (const UCollator *, int32_t, UErrorCode *))                              \
  X(ucol_strcoll, int32_t,                                                   \
    (const UCollator *, const UChar *, int32_t, const UChar *, int32_t))     \
  X(ucol_getKeywordValues, UEnumeration *, (const char *, UErrorCode *))     \
  X(ucol_getKeywordValuesForLocale, UEnumeration *,                          \
    (const char *, const char *, UBool, UErrorCode *))                       \
  X(ureldatefmt_open, URelativeDateTimeFormatter *,                          \
    (const char *, UNumberFormat *, int32_t, int32_t, UErrorCode *))         \
  X(ureldatefmt_close, void, (URelativeDateTimeFormatter *))                 \
  X(ureldatefmt_format, int32_t,                                             \
    (const URelativeDateTimeFormatter *, double, int32_t, UChar *, int32_t,  \
     UErrorCode *))                                                          \
  X(ureldatefmt_formatNumeric, int32_t,                                      \
    (const URelativeDateTimeFormatter *, double, int32_t, UChar *, int32_t,  \
     UErrorCode *))                                                          \
  X(ulistfmt_open, UListFormatter *, (const char *, UErrorCode *))           \
  X(ulistfmt_close, void, (UListFormatter *))                                \
  X(ulistfmt_format, int32_t,                                                \
    (const UListFormatter *, const UChar *const *, const int32_t *, int32_t, \
     UChar *, int32_t, UErrorCode *))                                        \
  X(uldn_openForContext, ULocaleDisplayNames *,                              \
    (const char *, int32_t *, int32_t, UErrorCode *))                        \
  X(uldn_close, void, (ULocaleDisplayNames *))                               \
  X(uldn_localeDisplayName, int32_t,                                         \
    (const ULocaleDisplayNames *, const char *, UChar *, int32_t,            \
     UErrorCode *))                                                          \
  X(uldn_regionDisplayName, int32_t,                                         \
    (const ULocaleDisplayNames *, const char *, UChar *, int32_t,            \
     UErrorCode *))                                                          \
  X(uldn_scriptDisplayName, int32_t,                                         \
    (const ULocaleDisplayNames *, const char *, UChar *, int32_t,            \
     UErrorCode *))                                                          \
  X(uldn_keyValueDisplayName, int32_t,                                       \
    (const ULocaleDisplayNames *, const char *, const char *, UChar *,       \
     int32_t, UErrorCode *))                                                 \
  X(ucurr_getName, const UChar *,                                            \
    (const UChar *, const char *, int32_t, UBool *, int32_t *, UErrorCode *))\
  X(ucurr_getDefaultFractionDigits, int32_t, (const UChar *, UErrorCode *))  \
  X(ucurr_openISOCurrencies, UEnumeration *, (uint32_t, UErrorCode *))       \
  X(ubrk_open, UBreakIterator *,                                             \
    (int32_t, const char *, const UChar *, int32_t, UErrorCode *))           \
  X(ubrk_close, void, (UBreakIterator *))                                    \
  X(ubrk_first, int32_t, (UBreakIterator *))                                 \
  X(ubrk_next, int32_t, (UBreakIterator *))                                  \
  X(ubrk_getRuleStatus, int32_t, (UBreakIterator *))

/* Entry points newer than ICU 64. Null when the system ICU predates them. */
#define RNQJS_ICU_OPTIONAL(X)                                               \
  X(ulistfmt_openForType, UListFormatter *,                                 \
    (const char *, int32_t, int32_t, UErrorCode *))

struct Functions {
#define RNQJS_ICU_MEMBER(name, ret, params) ret(*name) params;
  RNQJS_ICU_REQUIRED(RNQJS_ICU_MEMBER)
  RNQJS_ICU_OPTIONAL(RNQJS_ICU_MEMBER)
#undef RNQJS_ICU_MEMBER
  int majorVersion;
};

/**
 * The system ICU's function table, or nullptr when no ICU 64 or later with
 * every required entry point could be loaded. The search runs once, on first
 * call; the result is never unloaded.
 *
 * The environment variable RNQJS_ICU_VERSION forces one Linux major version,
 * and 0 disables loading on every platform, so the no-ICU path can be tested.
 */
const Functions *load();

}  // namespace rnqjs::intl::icu
