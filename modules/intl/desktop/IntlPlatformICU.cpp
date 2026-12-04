/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * The desktop backend: Linux, macOS and Windows, on the system ICU4C.
 *
 * It answers every question the Android backend answers, from the same CLDR
 * data through the C API of the same library (android.icu is ICU4J), so for a
 * given input the two produce the same text. Where they differ it is stated at
 * the place it happens. The ICU entry points come from ICULoader, so the binary
 * neither links ICU nor depends on one ICU version.
 *
 * NumberFormat is the one service written on a different ICU API than
 * Android's: unumf (number skeletons) rather than DecimalFormat. ICU4C's
 * DecimalFormat C API has no sign-display, unit or compact-long control, and
 * skeletons express all of them directly; the text is what the same ICU
 * renders for the same options.
 *
 * rnqjs_intl_install_desktop_platform() installs it. When no ICU loads it
 * installs nothing and the default backend stays in place.
 */

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "ICULoader.h"
#include "IntlPlatform.h"

namespace rnqjs::intl {

namespace {

using namespace icu;

const Functions *F = nullptr;

/* ---- strings ------------------------------------------------------------ */

std::u16string toU16(const std::string &s) {
  std::u16string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    uint32_t c = static_cast<unsigned char>(s[i]);
    int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n > 1) c &= (0xFF >> (n + 1));
    for (int k = 1; k < n && i + k < s.size(); k++)
      c = (c << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    i += n;
    if (c >= 0x10000) {
      c -= 0x10000;
      out.push_back(static_cast<char16_t>(0xD800 + (c >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00 + (c & 0x3FF)));
    } else {
      out.push_back(static_cast<char16_t>(c));
    }
  }
  return out;
}

std::string toUtf8(const char16_t *s, size_t len) {
  std::string out;
  out.reserve(len);
  for (size_t i = 0; i < len; i++) {
    uint32_t c = s[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < len && s[i + 1] >= 0xDC00 &&
        s[i + 1] < 0xE000) {
      c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
      i++;
    }
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (c >> 6)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (c >> 12)));
      out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (c >> 18)));
      out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
  }
  return out;
}

std::string toUtf8(const std::u16string &s) {
  return toUtf8(s.data(), s.size());
}

/**
 * Runs an ICU "preflight" call: `call(buffer, capacity, &status)` returns the
 * full length, and on U_BUFFER_OVERFLOW_ERROR it is called again with room.
 * False when ICU reports a failure.
 */
template <typename Ch, typename Call>
bool fillBuffer(std::basic_string<Ch> &out, Call call) {
  out.resize(64);
  UErrorCode status = U_ZERO_ERROR;
  int32_t n = call(out.data(), static_cast<int32_t>(out.size()), &status);
  if (status == U_BUFFER_OVERFLOW_ERROR) {
    out.resize(static_cast<size_t>(n) + 1);
    status = U_ZERO_ERROR;
    n = call(out.data(), static_cast<int32_t>(out.size()), &status);
  }
  if (failed(status) || n < 0) {
    out.clear();
    return false;
  }
  out.resize(static_cast<size_t>(n));
  return true;
}

template <typename Call>
std::u16string u16Result(Call call) {
  std::u16string s;
  fillBuffer(s, call);
  return s;
}

template <typename Call>
std::string charResult(Call call) {
  std::string s;
  fillBuffer(s, call);
  return s;
}

/* ---- locales ------------------------------------------------------------ */

/// BCP-47 -> ICU locale id ("de-DE-u-co-phonebk" -> "de_DE@collation=phonebook").
/// "und" parses to the empty root id, which is spelled "und" here so that an
/// empty result still means failure.
std::string icuId(const std::string &tag) {
  std::string id;
  const bool ok = fillBuffer(id, [&](char *b, int32_t n, UErrorCode *s) {
    int32_t parsed = 0;
    return F->uloc_forLanguageTag(tag.c_str(), b, n, &parsed, s);
  });
  if (ok && id.empty()) return "und";
  return id;
}

/// ICU locale id -> BCP-47.
std::string bcp47(const std::string &id) {
  return charResult([&](char *b, int32_t n, UErrorCode *s) {
    return F->uloc_toLanguageTag(id.c_str(), b, n, 0, s);
  });
}

/// Sets one ICU keyword ("calendar", "numbers", "collation", "hours") on an
/// ICU locale id. An empty value leaves the id unchanged.
std::string withKeyword(
    const std::string &id, const char *key, const std::string &value) {
  if (value.empty()) return id;
  std::string buf = id;
  buf.resize(id.size() + std::strlen(key) + value.size() + 64);
  UErrorCode status = U_ZERO_ERROR;
  const int32_t n = F->uloc_setKeywordValue(
      key, value.c_str(), buf.data(), static_cast<int32_t>(buf.size()),
      &status);
  if (failed(status)) return id;
  buf.resize(static_cast<size_t>(n));
  return buf;
}

/// Drains an ICU string enumeration and closes it.
std::vector<std::string> drain(UEnumeration *e) {
  std::vector<std::string> out;
  if (e == nullptr) return out;
  UErrorCode status = U_ZERO_ERROR;
  int32_t len = 0;
  while (const char *s = F->uenum_next(e, &len, &status)) {
    if (failed(status)) break;
    out.emplace_back(s, static_cast<size_t>(len));
  }
  F->uenum_close(e);
  return out;
}

/// BCP-47 `ca` / `co` value -> the ICU keyword value a locale id carries.
std::string legacyCalendar(const std::string &ca) {
  if (ca == "gregory") return "gregorian";
  if (ca == "ethioaa") return "ethiopic-amete-alem";
  return ca;
}

std::string legacyCollation(const std::string &co) {
  if (co == "dict") return "dictionary";
  if (co == "gb2312") return "gb2312han";
  if (co == "phonebk") return "phonebook";
  if (co == "trad") return "traditional";
  return co;
}

/// ICU legacy collation type -> BCP-47 `co` value.
std::string collationKeywordOf(const std::string &c) {
  if (c == "dictionary") return "dict";
  if (c == "gb2312han") return "gb2312";
  if (c == "phonebook") return "phonebk";
  if (c == "traditional") return "trad";
  return c;
}

/// One keyword of an ICU locale id ("collation", "calendar"), or "".
std::string keywordOf(const std::string &id, const char *key) {
  return charResult([&](char *b, int32_t n, UErrorCode *s) {
    return F->uloc_getKeywordValue(id.c_str(), key, b, n, s);
  });
}

/// ICU legacy calendar type -> the BCP-47 `ca` value ECMA-402 reports.
std::string calendarKeywordOf(const std::string &type) {
  if (type == "gregorian") return "gregory";
  if (type == "ethiopic-amete-alem") return "ethioaa";
  if (type == "islamicc") return "islamic-civil";
  return type;
}

/// The hour cycle of a pattern, read from its first hour field outside quotes.
std::string hourCycleOfPattern(const std::u16string &p) {
  for (size_t i = 0; i < p.size(); i++) {
    const char16_t c = p[i];
    if (c == u'\'') {
      i++;
      while (i < p.size() && p[i] != u'\'') i++;
      continue;
    }
    switch (c) {
      case u'h': return "h12";
      case u'H': return "h23";
      case u'K': return "h11";
      case u'k': return "h24";
      default: break;
    }
  }
  return "";
}

std::string numberingSystemOf(const std::string &id) {
  UErrorCode status = U_ZERO_ERROR;
  UNumberingSystem *ns = F->unumsys_open(id.c_str(), &status);
  if (failed(status) || ns == nullptr) return {};
  std::string name = F->unumsys_getName(ns);
  F->unumsys_close(ns);
  return name;
}

/* ---- DateTimeFormat ----------------------------------------------------- */

int32_t dateStyleOf(const std::string &s) {
  if (s == "full") return UDAT_FULL;
  if (s == "long") return UDAT_LONG;
  if (s == "medium") return UDAT_MEDIUM;
  if (s == "short") return UDAT_SHORT;
  return UDAT_NONE;
}

PartType datePartOf(int32_t field) {
  switch (field) {
    case UDAT_ERA_FIELD: return PartType::Era;
    case UDAT_YEAR_FIELD:
    case UDAT_EXTENDED_YEAR_FIELD:
    case UDAT_YEAR_WOY_FIELD: return PartType::Year;
    case UDAT_MONTH_FIELD:
    case UDAT_STANDALONE_MONTH_FIELD: return PartType::Month;
    case UDAT_DATE_FIELD: return PartType::Day;
    case UDAT_DAY_OF_WEEK_FIELD:
    case UDAT_DOW_LOCAL_FIELD:
    case UDAT_STANDALONE_DAY_FIELD: return PartType::Weekday;
    case UDAT_AM_PM_FIELD:
    case UDAT_AM_PM_MIDNIGHT_NOON_FIELD:
    case UDAT_FLEXIBLE_DAY_PERIOD_FIELD: return PartType::DayPeriod;
    case UDAT_HOUR_OF_DAY0_FIELD:
    case UDAT_HOUR_OF_DAY1_FIELD:
    case UDAT_HOUR0_FIELD:
    case UDAT_HOUR1_FIELD: return PartType::Hour;
    case UDAT_MINUTE_FIELD: return PartType::Minute;
    case UDAT_SECOND_FIELD: return PartType::Second;
    case UDAT_FRACTIONAL_SECOND_FIELD: return PartType::FractionalSecond;
    case UDAT_TIMEZONE_FIELD:
    case UDAT_TIMEZONE_RFC_FIELD:
    case UDAT_TIMEZONE_GENERIC_FIELD:
    case UDAT_TIMEZONE_SPECIAL_FIELD:
    case UDAT_TIMEZONE_LOCALIZED_GMT_OFFSET_FIELD:
    case UDAT_TIMEZONE_ISO_FIELD:
    case UDAT_TIMEZONE_ISO_LOCAL_FIELD: return PartType::TimeZoneName;
    case UDAT_RELATED_YEAR_FIELD: return PartType::RelatedYear;
    case UDAT_YEAR_NAME_FIELD: return PartType::YearName;
    default: return PartType::Unknown;
  }
}

class ICUDateTimeFormatter final : public DateTimeFormatter {
 public:
  ICUDateTimeFormatter(
      UDateFormat *fmt, std::string id, std::string timeZone,
      std::u16string pattern)
      : fmt_(fmt),
        id_(std::move(id)),
        timeZone_(std::move(timeZone)),
        pattern_(std::move(pattern)) {}
  ~ICUDateTimeFormatter() override {
    F->udat_close(fmt_);
  }

  bool format(double epochMs, std::u16string &out) override {
    return fillBuffer(out, [&](UChar *b, int32_t n, UErrorCode *s) {
      return F->udat_format(fmt_, epochMs, b, n, nullptr, s);
    });
  }

  /// Real boundaries from udat_formatForFields, the C form of the
  /// formatToCharacterIterator Android reads. Gaps between fields are literal
  /// runs, and adjacent runs of one type merge, as on Android.
  bool formatToParts(double epochMs, FormattedParts &out) override {
    UErrorCode status = U_ZERO_ERROR;
    UFieldPositionIterator *it = F->ufieldpositer_open(&status);
    if (failed(status) || it == nullptr) return false;
    const bool ok = fillBuffer(out.text, [&](UChar *b, int32_t n, UErrorCode *s) {
      return F->udat_formatForFields(fmt_, epochMs, b, n, it, s);
    });
    if (!ok) {
      F->ufieldpositer_close(it);
      return false;
    }
    struct Run {
      int32_t begin, end;
      PartType type;
    };
    std::vector<Run> runs;
    int32_t b = 0, e = 0;
    for (int32_t f; (f = F->ufieldpositer_next(it, &b, &e)) >= 0;) {
      runs.push_back(Run{b, e, datePartOf(f)});
    }
    F->ufieldpositer_close(it);
    std::sort(runs.begin(), runs.end(),
              [](const Run &x, const Run &y) { return x.begin < y.begin; });

    out.parts.clear();
    auto add = [&](PartType t, int32_t from, int32_t to) {
      if (to <= from) return;
      if (!out.parts.empty() && out.parts.back().type == t &&
          out.parts.back().end == from) {
        out.parts.back().end = to;
      } else {
        out.parts.push_back(Part{t, from, to});
      }
    };
    int32_t pos = 0;
    for (const Run &r : runs) {
      if (r.begin < pos) continue;  // nested field; the outer one covers it
      add(PartType::Literal, pos, r.begin);
      add(r.type, r.begin, r.end);
      pos = r.end;
    }
    add(PartType::Literal, pos, static_cast<int32_t>(out.text.size()));
    return true;
  }

  std::string resolved(const std::string &key) override {
    if (key == "calendar") {
      UErrorCode status = U_ZERO_ERROR;
      const UCalendar *cal = F->udat_getCalendar(fmt_);
      const char *type = cal ? F->ucal_getType(cal, &status) : nullptr;
      return calendarKeywordOf(
          (type != nullptr && !failed(status)) ? type : "gregorian");
    }
    if (key == "numberingSystem") {
      std::string ns = numberingSystemOf(id_);
      return ns.empty() ? "latn" : ns;
    }
    if (key == "timeZone") return timeZone_;
    if (key == "hourCycle") return hourCycleOfPattern(pattern_);
    if (key == "pattern") return toUtf8(pattern_);
    if (key == "locale") return bcp47(id_);
    return {};
  }

 private:
  UDateFormat *fmt_;
  std::string id_;
  std::string timeZone_;
  std::u16string pattern_;
};

/* ---- NumberFormat ------------------------------------------------------- */

std::string roundingModeToken(const std::string &m) {
  if (m == "ceil") return "rounding-mode-ceiling";
  if (m == "floor") return "rounding-mode-floor";
  if (m == "expand") return "rounding-mode-up";
  if (m == "trunc") return "rounding-mode-down";
  if (m == "halfEven") return "rounding-mode-half-even";
  if (m == "halfTrunc") return "rounding-mode-half-down";
  if (m == "halfCeil") return "rounding-mode-half-ceiling";
  if (m == "halfFloor") return "rounding-mode-half-floor";
  return "rounding-mode-half-up";
}

/// The rounding mode Android uses for halfCeil/halfFloor, which ICU before 69
/// does not have as skeleton tokens.
std::string legacyRoundingModeToken(const std::string &m) {
  if (m == "halfCeil") return "rounding-mode-half-up";
  if (m == "halfFloor") return "rounding-mode-half-down";
  return roundingModeToken(m);
}

std::string fractionStem(int32_t minFrac, int32_t maxFrac) {
  if (minFrac < 0) minFrac = 0;
  if (maxFrac < minFrac) maxFrac = minFrac;
  if (maxFrac == 0) return "precision-integer";
  return "." + std::string(static_cast<size_t>(minFrac), '0') +
         std::string(static_cast<size_t>(maxFrac - minFrac), '#');
}

std::string significantStem(int32_t minSig, int32_t maxSig) {
  if (minSig < 1) minSig = 1;
  if (maxSig < minSig) maxSig = minSig;
  return std::string(static_cast<size_t>(minSig), '@') +
         std::string(static_cast<size_t>(maxSig - minSig), '#');
}

/**
 * The skeleton tokens that do not depend on rounding: style, notation, sign,
 * grouping and integer width.
 */
std::string styleTokens(const NumberOptions &o, bool scalePercent) {
  std::string s;
  auto add = [&](const std::string &t) {
    if (t.empty()) return;
    if (!s.empty()) s += ' ';
    s += t;
  };
  const bool accounting =
      o.style == "currency" && o.currencySign == "accounting";
  if (o.style == "currency") {
    add("currency/" + o.currency);
    if (o.currencyDisplay == "code") add("unit-width-iso-code");
    else if (o.currencyDisplay == "narrowSymbol") add("unit-width-narrow");
    else if (o.currencyDisplay == "name") add("unit-width-full-name");
  } else if (o.style == "unit") {
    add("unit/" + o.unit);
    if (o.unitDisplay == "long") add("unit-width-full-name");
    else if (o.unitDisplay == "narrow") add("unit-width-narrow");
  } else if (o.style == "percent") {
    // The decimalString contract: js/intl.js has already multiplied by 100.
    // Only the notations it leaves to the platform get the raw value.
    add("percent");
    if (scalePercent) add("scale/100");
  }

  if (o.notation == "compact") {
    add(o.compactDisplay == "long" ? "compact-long" : "compact-short");
  } else if (o.notation == "scientific") {
    add("scientific");
  } else if (o.notation == "engineering") {
    add("engineering");
  }

  const std::string &sd = o.signDisplay;
  if (accounting) {
    if (sd == "always") add("sign-accounting-always");
    else if (sd == "exceptZero") add("sign-accounting-except-zero");
    else if (sd == "negative") add("sign-accounting-negative");
    else if (sd == "never") add("sign-never");
    else add("sign-accounting");
  } else {
    if (sd == "always") add("sign-always");
    else if (sd == "exceptZero") add("sign-except-zero");
    else if (sd == "negative") add("sign-negative");
    else if (sd == "never") add("sign-never");
  }

  if (o.useGrouping.empty()) add("group-off");
  else if (o.useGrouping == "always") add("group-on-aligned");
  else if (o.useGrouping == "min2") add("group-min2");
  else add("group-auto");

  if (o.minimumIntegerDigits > 1) {
    add("integer-width/*" +
        std::string(static_cast<size_t>(o.minimumIntegerDigits), '0'));
  }
  return s;
}

/// The rounding tokens for the notations js/intl.js does not pre-round.
std::string roundingTokens(const NumberOptions &o, bool legacy) {
  std::string precision;
  const bool sig = o.minimumSignificantDigits > 0 || o.maximumSignificantDigits > 0;
  const bool frac = o.minimumFractionDigits >= 0 || o.maximumFractionDigits >= 0;
  if (o.roundingType == "morePrecision" || o.roundingType == "lessPrecision") {
    precision = fractionStem(o.minimumFractionDigits, o.maximumFractionDigits);
    if (precision == "precision-integer") precision = ".";
    precision += "/" +
                 significantStem(o.minimumSignificantDigits,
                                 o.maximumSignificantDigits) +
                 (o.roundingType == "morePrecision" ? "r" : "s");
  } else if (o.roundingType == "significantDigits" || (sig && !frac)) {
    precision =
        significantStem(o.minimumSignificantDigits, o.maximumSignificantDigits);
  } else if (o.roundingIncrement > 1 && o.maximumFractionDigits >= 0) {
    std::string inc = std::to_string(o.roundingIncrement);
    const int32_t digits = o.maximumFractionDigits;
    while (static_cast<int32_t>(inc.size()) <= digits) inc = "0" + inc;
    if (digits > 0) inc.insert(inc.size() - static_cast<size_t>(digits), ".");
    precision = "precision-increment/" + inc;
  } else if (frac) {
    precision = fractionStem(o.minimumFractionDigits, o.maximumFractionDigits);
  }
  if (!precision.empty() && o.trailingZeroDisplay == "stripIfInteger" && !legacy) {
    precision += "/w";
  }
  std::string mode = legacy ? legacyRoundingModeToken(o.roundingMode)
                            : roundingModeToken(o.roundingMode);
  return precision.empty() ? mode : precision + " " + mode;
}

/// The locale id with `nu` applied, or without it when ICU does not know that
/// numbering system: an unknown one would make the formatter fail to open,
/// where ECMA-402 ignores it and uses the locale's own.
std::string localeIdFor(const std::string &tag, const std::string &nu) {
  const std::string id = icuId(tag);
  if (nu.empty()) return id;
  const std::string with = withKeyword(id, "numbers", nu);
  return numberingSystemOf(with) == nu ? with : id;
}

UNumberFormatter *openSkeleton(const std::string &skeleton, const std::string &id) {
  const std::u16string s = toU16(skeleton);
  UErrorCode status = U_ZERO_ERROR;
  UNumberFormatter *f = F->unumf_openForSkeletonAndLocale(
      s.data(), static_cast<int32_t>(s.size()), id.c_str(), &status);
  if (failed(status)) {
    if (f != nullptr) F->unumf_close(f);
    return nullptr;
  }
  return f;
}

class ICUNumberFormatter final : public NumberFormatter {
 public:
  ICUNumberFormatter(
      NumberOptions o, std::string id, UNumberFormatter *full,
      UFormattedNumber *result)
      : o_(std::move(o)), id_(std::move(id)), full_(full), result_(result) {}

  ~ICUNumberFormatter() override {
    for (auto &kv : exact_) F->unumf_close(kv.second);
    F->unumf_close(full_);
    F->unumf_closeResult(result_);
  }

  /**
   * A non-empty decimalString is rendered with a formatter pinned to exactly
   * its fraction digits and no rounding (`.00+`), one per digit count and kept,
   * so the digits js/intl.js computed are the digits shown — the BigDecimal
   * route Android takes, with no precision limit. Everything else goes through
   * the formatter built from the full option bag.
   */
  bool format(
      double value, const std::string &decimalString, uint32_t,
      std::u16string &out) override {
    UErrorCode status = U_ZERO_ERROR;
    if (!decimalString.empty()) {
      UNumberFormatter *f = exactFor(decimalString);
      if (f == nullptr) return false;
      F->unumf_formatDecimal(
          f, decimalString.data(), static_cast<int32_t>(decimalString.size()),
          result_, &status);
    } else {
      F->unumf_formatDouble(full_, value, result_, &status);
    }
    if (failed(status)) return false;
    return fillBuffer(out, [&](UChar *b, int32_t n, UErrorCode *s) {
      return F->unumf_resultToString(result_, b, n, s);
    });
  }

  std::string resolved(const std::string &key) override {
    if (key == "numberingSystem") return numberingSystemOf(id_);
    return {};
  }

  void symbols(NumberSymbols &s) override {
    UErrorCode status = U_ZERO_ERROR;
    UNumberFormat *nf =
        F->unum_open(UNUM_DECIMAL, nullptr, 0, id_.c_str(), nullptr, &status);
    if (!failed(status) && nf != nullptr) {
      auto sym = [&](int32_t which) {
        return u16Result([&](UChar *b, int32_t n, UErrorCode *st) {
          return F->unum_getSymbol(nf, which, b, n, st);
        });
      };
      s.decimal = sym(UNUM_DECIMAL_SEPARATOR_SYMBOL);
      s.group = sym(UNUM_GROUPING_SEPARATOR_SYMBOL);
      s.minusSign = sym(UNUM_MINUS_SIGN_SYMBOL);
      s.plusSign = sym(UNUM_PLUS_SIGN_SYMBOL);
      s.percent = sym(UNUM_PERCENT_SYMBOL);
      s.exponential = sym(UNUM_EXPONENTIAL_SYMBOL);
      s.nan = sym(UNUM_NAN_SYMBOL);
      s.infinity = sym(UNUM_INFINITY_SYMBOL);
    }
    if (nf != nullptr) F->unum_close(nf);

    // The ten digits of a decimal numbering system are its description; an
    // algorithmic one (roman, hebrew) has none and leaves `digits` empty.
    status = U_ZERO_ERROR;
    UNumberingSystem *ns = F->unumsys_open(id_.c_str(), &status);
    if (!failed(status) && ns != nullptr && !F->unumsys_isAlgorithmic(ns) &&
        F->unumsys_getRadix(ns) == 10) {
      const std::u16string d = u16Result([&](UChar *b, int32_t n, UErrorCode *st) {
        return F->unumsys_getDescription(ns, b, n, st);
      });
      for (size_t i = 0; i < d.size() && s.digits.size() < 10;) {
        const size_t len =
            (d[i] >= 0xD800 && d[i] < 0xDC00 && i + 1 < d.size()) ? 2 : 1;
        s.digits.push_back(d.substr(i, len));
        i += len;
      }
      if (s.digits.size() != 10) s.digits.clear();
    }
    if (ns != nullptr) F->unumsys_close(ns);

    if (o_.style == "currency") s.currency = currencyText();
  }

 private:
  UNumberFormatter *exactFor(const std::string &decimalString) {
    const size_t dot = decimalString.find('.');
    size_t frac = 0;
    if (dot != std::string::npos) {
      size_t end = decimalString.find_first_of("eE", dot);
      if (end == std::string::npos) end = decimalString.size();
      frac = end - dot - 1;
    }
    auto it = exact_.find(frac);
    if (it != exact_.end()) return it->second;
    NumberOptions plain = o_;
    plain.notation.clear();
    std::string skeleton = styleTokens(plain, false);
    skeleton += frac == 0 ? " precision-unlimited"
                          : " ." + std::string(frac, '0') + "+";
    UNumberFormatter *f = openSkeleton(skeleton, id_);
    if (f != nullptr) exact_[frac] = f;
    return f;
  }

  /// The currency text exactly as this formatter renders it, read from the
  /// currency field of a formatted 1.
  std::u16string currencyText() {
    UErrorCode status = U_ZERO_ERROR;
    F->unumf_formatDouble(full_, 1.0, result_, &status);
    if (failed(status)) return {};
    std::u16string text = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
      return F->unumf_resultToString(result_, b, n, s);
    });
    UFieldPosition pos{UNUM_CURRENCY_FIELD, 0, 0};
    if (F->unumf_resultNextFieldPosition(result_, &pos, &status) &&
        !failed(status) && pos.endIndex <= static_cast<int32_t>(text.size())) {
      return text.substr(
          static_cast<size_t>(pos.beginIndex),
          static_cast<size_t>(pos.endIndex - pos.beginIndex));
    }
    return {};
  }

  NumberOptions o_;
  std::string id_;
  UNumberFormatter *full_;
  UFormattedNumber *result_;
  std::map<size_t, UNumberFormatter *> exact_;
};

/* ---- Collator ----------------------------------------------------------- */

class ICUCollator final : public Collator {
 public:
  ICUCollator(UCollator *c, std::string baseId, std::string requested)
      : c_(c), baseId_(std::move(baseId)), requested_(std::move(requested)) {}
  ~ICUCollator() override {
    F->ucol_close(c_);
  }
  int32_t compare(std::u16string_view a, std::u16string_view b) override {
    const int32_t r = F->ucol_strcoll(
        c_, a.data(), static_cast<int32_t>(a.size()), b.data(),
        static_cast<int32_t>(b.size()));
    return r < 0 ? -1 : r > 0 ? 1 : 0;
  }
  /// The collation ICU applied, read from the collator's valid locale, so an
  /// unknown or unsupported `co` resolves to "default" instead of being echoed.
  /// Android has no such accessor and reports no opinion.
  std::string resolved(const std::string &key) override {
    if (key != "collation") return {};
    UErrorCode status = U_ZERO_ERROR;
    const char *valid = F->ucol_getLocaleByType(c_, ULOC_VALID_LOCALE, &status);
    if (failed(status) || valid == nullptr) return {};
    const std::string co = keywordOf(valid, "collation");
    if (!co.empty() && co != "standard" && co != "search") {
      return collationKeywordOf(co);
    }
    // ICU drops a keyword that names the locale's default collation ("zh" with
    // pinyin), which was honoured all the same.
    if (!requested_.empty()) {
      UErrorCode st = U_ZERO_ERROR;
      UEnumeration *e = F->ucol_getKeywordValuesForLocale(
          "collation", baseId_.c_str(), 1, &st);
      const std::vector<std::string> preferred = drain(e);
      if (!failed(st) && !preferred.empty() &&
          collationKeywordOf(preferred.front()) == requested_) {
        return requested_;
      }
    }
    return "default";
  }

 private:
  UCollator *c_;
  std::string baseId_;
  std::string requested_;
};

/* ---- RelativeTimeFormat ------------------------------------------------- */

class ICURelativeTimeFormatter final : public RelativeTimeFormatter {
 public:
  ICURelativeTimeFormatter(
      URelativeDateTimeFormatter *f, std::string id, bool numericAlways)
      : f_(f), id_(std::move(id)), numericAlways_(numericAlways) {}
  ~ICURelativeTimeFormatter() override {
    F->ureldatefmt_close(f_);
  }
  bool format(double value, const std::string &unit, std::u16string &out) override {
    int32_t u;
    if (unit == "year") u = UDAT_REL_UNIT_YEAR;
    else if (unit == "quarter") u = UDAT_REL_UNIT_QUARTER;
    else if (unit == "month") u = UDAT_REL_UNIT_MONTH;
    else if (unit == "week") u = UDAT_REL_UNIT_WEEK;
    else if (unit == "day") u = UDAT_REL_UNIT_DAY;
    else if (unit == "hour") u = UDAT_REL_UNIT_HOUR;
    else if (unit == "minute") u = UDAT_REL_UNIT_MINUTE;
    else if (unit == "second") u = UDAT_REL_UNIT_SECOND;
    else return false;
    return fillBuffer(out, [&](UChar *b, int32_t n, UErrorCode *s) {
      return numericAlways_ ? F->ureldatefmt_formatNumeric(f_, value, u, b, n, s)
                            : F->ureldatefmt_format(f_, value, u, b, n, s);
    });
  }
  std::string resolved(const std::string &key) override {
    return key == "numberingSystem" ? numberingSystemOf(id_) : std::string();
  }

 private:
  URelativeDateTimeFormatter *f_;
  std::string id_;
  bool numericAlways_;
};

/* ---- ListFormat --------------------------------------------------------- */

class ICUListFormatter final : public ListFormatter {
 public:
  explicit ICUListFormatter(UListFormatter *f) : f_(f) {}
  ~ICUListFormatter() override {
    F->ulistfmt_close(f_);
  }
  bool format(const std::vector<std::u16string> &items, std::u16string &out) override {
    std::vector<const UChar *> ptrs;
    std::vector<int32_t> lens;
    ptrs.reserve(items.size());
    lens.reserve(items.size());
    for (const auto &i : items) {
      ptrs.push_back(i.data());
      lens.push_back(static_cast<int32_t>(i.size()));
    }
    return fillBuffer(out, [&](UChar *b, int32_t n, UErrorCode *s) {
      return F->ulistfmt_format(
          f_, ptrs.data(), lens.data(), static_cast<int32_t>(items.size()), b,
          n, s);
    });
  }
  std::string resolved(const std::string &) override {
    return {};
  }

 private:
  UListFormatter *f_;
};

/**
 * ICU's Gregorian calendar switches to Julian before 1582; ECMA-402's is
 * proleptic. Moving the change date to the start of time makes it so.
 */
void makeProleptic(UDateFormat *fmt) {
  UErrorCode status = U_ZERO_ERROR;
  const UCalendar *cal = F->udat_getCalendar(fmt);
  const char *type = cal ? F->ucal_getType(cal, &status) : nullptr;
  if (failed(status) || type == nullptr || std::strcmp(type, "gregorian") != 0) {
    return;
  }
  UCalendar *copy = F->ucal_clone(cal, &status);
  if (failed(status) || copy == nullptr) return;
  F->ucal_setGregorianChange(copy, -8.64e15, &status);
  if (!failed(status)) F->udat_setCalendar(fmt, copy);
  F->ucal_close(copy);
}

/**
 * The Java-compatibility ids ICU accepts that are not IANA zones: three-letter
 * aliases such as "ACT" and "PST", and the SystemV zones. ECMA-402 rejects
 * them. EST, MST and HST are IANA ids and are not listed.
 */
bool isLegacyNonIana(const std::string &tz) {
  static const char *const kLegacy[] = {
      "ACT", "AET", "AGT", "ART", "AST", "BET", "BST", "CAT", "CNT",
      "CST", "CTT", "EAT", "ECT", "IET", "IST", "JST", "MIT", "NET",
      "NST", "PLT", "PNT", "PRT", "PST", "SST", "VST",
  };
  std::string upper = tz;
  for (char &c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (upper.rfind("SYSTEMV/", 0) == 0) return true;
  for (const char *l : kLegacy) {
    if (upper == l) return true;
  }
  return false;
}

/* ---- the platform ------------------------------------------------------- */

class ICUPlatform final : public PlatformDefaults {
 public:
  const char *name() override {
    return "icu";
  }

  /**
   * ICU's locales, plus the script-less form of each language-script-region
   * locale whose likely script is that script: ICU lists zh_Hans_CN but not
   * zh_CN, and without the alias "zh-CN" would negotiate down to "zh". V8 adds
   * the same aliases.
   */
  std::vector<std::string> availableLocales() override {
    std::vector<std::string> out;
    std::set<std::string> seen;
    const int32_t n = F->uloc_countAvailable();
    out.reserve(static_cast<size_t>(n));
    for (int32_t i = 0; i < n; i++) {
      const char *id = F->uloc_getAvailable(i);
      std::string tag = bcp47(id);
      if (tag.empty() || !seen.insert(tag).second) continue;
      out.push_back(tag);
      const size_t a = tag.find('-');
      const size_t b = a == std::string::npos ? a : tag.find('-', a + 1);
      if (b == std::string::npos || b - a != 5) continue;
      if (tag.find('-', b + 1) != std::string::npos) continue;
      std::string alias = tag.substr(0, a) + tag.substr(b);
      if (!seen.count(alias) && maximize(alias) == maximize(tag)) {
        seen.insert(alias);
        out.push_back(std::move(alias));
      }
    }
    return out;
  }

  /// The process locale, as ICU derived it (LANG/LC_* on Linux, the user
  /// locale on macOS and Windows). ICU maps the C/POSIX locale to
  /// en-US-u-va-posix, which is en-US for formatting purposes.
  std::string defaultLocale() override {
    std::string tag = bcp47(F->uloc_getDefault());
    const size_t posix = tag.find("-u-va-posix");
    if (posix != std::string::npos) tag.erase(posix);
    if (tag.empty() || tag == "und" || tag == "c") return "en-US";
    return tag;
  }

  std::string defaultTimeZone() override {
    std::u16string tz = u16Result([](UChar *b, int32_t n, UErrorCode *s) {
      return F->ucal_getDefaultTimeZone(b, n, s);
    });
    std::string id = toUtf8(tz);
    if (id.empty() || id == "Etc/Unknown") return "UTC";
    return id;
  }

  std::string maximize(const std::string &tag) override {
    const std::string id = icuId(tag);
    if (id.empty()) return {};
    return bcp47(charResult([&](char *b, int32_t n, UErrorCode *s) {
      return F->uloc_addLikelySubtags(id.c_str(), b, n, s);
    }));
  }

  std::string minimize(const std::string &tag) override {
    const std::string id = icuId(tag);
    if (id.empty()) return {};
    return bcp47(charResult([&](char *b, int32_t n, UErrorCode *s) {
      return F->uloc_minimizeSubtags(id.c_str(), b, n, s);
    }));
  }

  std::string canonicalize(const std::string &tag) override {
    const std::string id = icuId(tag);
    return id.empty() ? std::string() : bcp47(id);
  }

  /// Case-insensitive match against ICU's zone list, then ICU's canonical id,
  /// as Android does. An unknown zone is "".
  std::string normalizeTimeZone(const std::string &tz) override {
    if (isLegacyNonIana(tz)) return {};
    std::string match;
    for (const std::string &id : zones()) {
      if (id.size() == tz.size() &&
          std::equal(id.begin(), id.end(), tz.begin(), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
          })) {
        match = id;
        break;
      }
    }
    const std::string candidate = match.empty() ? tz : match;
    const std::u16string u = toU16(candidate);
    UBool system = 0;
    std::u16string canonical = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
      return F->ucal_getCanonicalTimeZoneID(
          u.data(), static_cast<int32_t>(u.size()), b, n, &system, s);
    });
    const std::string c = toUtf8(canonical);
    // ECMA-402 reports every spelling of UTC as "UTC"; ICU's canonical id is
    // Etc/UTC (Etc/GMT for GMT).
    if (c == "Etc/UTC" || c == "Etc/GMT") return "UTC";
    if (!c.empty() && c != "Etc/Unknown") return c;
    return match;
  }

  /// One id per zone, ICU's canonical location ids, as V8 lists them.
  /// Android lists every id ICU knows, links included.
  std::vector<std::string> timeZones() override {
    UErrorCode status = U_ZERO_ERROR;
    std::vector<std::string> out = drain(F->ucal_openTimeZoneIDEnumeration(
        UCAL_ZONE_TYPE_CANONICAL_LOCATION, nullptr, nullptr, &status));
    std::sort(out.begin(), out.end());
    return out;
  }

  /// Probed, as on Android: every calendar ICU lists, kept only when a
  /// calendar opened for it reports the same type back.
  std::vector<std::string> calendars() override {
    std::vector<std::string> out{"gregory"};
    UErrorCode status = U_ZERO_ERROR;
    for (const std::string &type : drain(
             F->ucal_getKeywordValuesForLocale("calendar", "en", 0, &status))) {
      const std::string keyword = calendarKeywordOf(type);
      if (std::find(out.begin(), out.end(), keyword) != out.end()) continue;
      UErrorCode st = U_ZERO_ERROR;
      const std::string id = withKeyword("en", "calendar", legacyCalendar(keyword));
      UCalendar *cal = F->ucal_open(nullptr, 0, id.c_str(), UCAL_DEFAULT, &st);
      if (failed(st) || cal == nullptr) continue;
      const char *t = F->ucal_getType(cal, &st);
      if (!failed(st) && t != nullptr && calendarKeywordOf(t) == keyword) {
        out.push_back(keyword);
      }
      F->ucal_close(cal);
    }
    return out;
  }

  std::vector<std::string> numberingSystems() override {
    std::vector<std::string> out{"latn"};
    UErrorCode status = U_ZERO_ERROR;
    for (const std::string &name : drain(F->unumsys_openAvailableNames(&status))) {
      if (name == "latn") continue;
      if (numberingSystemOf(withKeyword("en", "numbers", name)) == name) {
        out.push_back(name);
      }
    }
    return out;
  }

  std::unique_ptr<DateTimeFormatter> openDateTimeFormat(
      const DateTimeOptions &o) override {
    std::string id = localeIdFor(o.locale, o.numberingSystem);
    if (id.empty()) return nullptr;
    // Keywords go on the locale, so ICU picks the calendar, digits and hour
    // cycle instead of the output being patched afterwards.
    id = withKeyword(id, "calendar", legacyCalendar(o.calendar));
    id = withKeyword(id, "hours", o.hourCycle);

    std::u16string pattern;
    if (!o.dateStyle.empty() || !o.timeStyle.empty()) {
      UErrorCode status = U_ZERO_ERROR;
      UDateFormat *styled = F->udat_open(
          dateStyleOf(o.timeStyle), dateStyleOf(o.dateStyle), id.c_str(),
          nullptr, 0, nullptr, 0, &status);
      if (failed(status) || styled == nullptr) return nullptr;
      fillBuffer(pattern, [&](UChar *b, int32_t n, UErrorCode *s) {
        return F->udat_toPattern(styled, 0, b, n, s);
      });
      F->udat_close(styled);
    } else {
      UErrorCode status = U_ZERO_ERROR;
      UDateTimePatternGenerator *g = F->udatpg_open(id.c_str(), &status);
      if (failed(status) || g == nullptr) return nullptr;
      // ICU's pattern generator drops a day period (B) that precedes the
      // locale hour field (j) and falls back to AM/PM ("BBBBj" gives "h a",
      // "jBBBB" gives "h BBBB"). A skeleton is order-free, so B goes last.
      std::string sk;
      std::string periods;
      for (char ch : o.skeleton) (ch == 'B' ? periods : sk).push_back(ch);
      const std::u16string skeleton = toU16(sk + periods);
      fillBuffer(pattern, [&](UChar *b, int32_t n, UErrorCode *s) {
        return F->udatpg_getBestPatternWithOptions(
            g, skeleton.data(), static_cast<int32_t>(skeleton.size()),
            UDATPG_MATCH_HOUR_FIELD_LENGTH, b, n, s);
      });
      F->udatpg_close(g);
    }
    if (pattern.empty()) return nullptr;

    const std::string zone = o.timeZone.empty() ? defaultTimeZone() : o.timeZone;
    const std::u16string zone16 = toU16(zone);
    UErrorCode status = U_ZERO_ERROR;
    UDateFormat *fmt = F->udat_open(
        UDAT_PATTERN, UDAT_PATTERN, id.c_str(), zone16.data(),
        static_cast<int32_t>(zone16.size()), pattern.data(),
        static_cast<int32_t>(pattern.size()), &status);
    if (failed(status) || fmt == nullptr) return nullptr;
    makeProleptic(fmt);
    return std::make_unique<ICUDateTimeFormatter>(fmt, id, zone, pattern);
  }

  std::unique_ptr<NumberFormatter> openNumberFormat(
      const NumberOptions &o) override {
    const std::string id = localeIdFor(o.locale, o.numberingSystem);
    if (id.empty()) return nullptr;
    const std::string base = styleTokens(o, true);
    // A skeleton an older ICU cannot parse (half-ceiling, /w, sign-negative
    // and the r/s rounding priority are ICU 69) is retried with the closest
    // spelling it has.
    UNumberFormatter *full = openSkeleton(base + " " + roundingTokens(o, false), id);
    if (full == nullptr) full = openSkeleton(base + " " + roundingTokens(o, true), id);
    if (full == nullptr) full = openSkeleton(base, id);
    if (full == nullptr) return nullptr;
    UErrorCode status = U_ZERO_ERROR;
    UFormattedNumber *result = F->unumf_openResult(&status);
    if (failed(status) || result == nullptr) {
      F->unumf_close(full);
      return nullptr;
    }
    return std::make_unique<ICUNumberFormatter>(o, id, full, result);
  }

  /// The levers Android sets on its RuleBasedCollator, as ICU attributes.
  /// `co` is applied only for usage "sort", as on Android.
  std::unique_ptr<Collator> openCollator(const CollatorOptions &o) override {
    const std::string base = icuId(o.locale);
    if (base.empty()) return nullptr;
    std::string id = base;
    if (o.usage != "search") id = withKeyword(id, "collation", legacyCollation(o.collation));
    UErrorCode status = U_ZERO_ERROR;
    UCollator *c = F->ucol_open(id.c_str(), &status);
    if (failed(status) || c == nullptr) return nullptr;
    int32_t strength = UCOL_TERTIARY;
    if (o.sensitivity == "base" || o.sensitivity == "case") strength = UCOL_PRIMARY;
    else if (o.sensitivity == "accent") strength = UCOL_SECONDARY;
    F->ucol_setAttribute(c, UCOL_STRENGTH, strength, &status);
    if (o.sensitivity == "case") {
      F->ucol_setAttribute(c, UCOL_CASE_LEVEL, UCOL_ON, &status);
    }
    if (o.caseFirst == "upper") {
      F->ucol_setAttribute(c, UCOL_CASE_FIRST, UCOL_UPPER_FIRST, &status);
    } else if (o.caseFirst == "lower") {
      F->ucol_setAttribute(c, UCOL_CASE_FIRST, UCOL_LOWER_FIRST, &status);
    }
    F->ucol_setAttribute(
        c, UCOL_NUMERIC_COLLATION, o.numeric ? UCOL_ON : UCOL_OFF, &status);
    if (o.ignorePunctuation) {
      F->ucol_setAttribute(c, UCOL_ALTERNATE_HANDLING, UCOL_SHIFTED, &status);
    }
    if (failed(status)) {
      F->ucol_close(c);
      return nullptr;
    }
    return std::make_unique<ICUCollator>(
        c, base, o.usage == "search" ? std::string() : o.collation);
  }

  std::unique_ptr<RelativeTimeFormatter> openRelativeTimeFormat(
      const RelativeTimeOptions &o) override {
    const std::string id = localeIdFor(o.locale, o.numberingSystem);
    if (id.empty()) return nullptr;
    int32_t width = UDAT_STYLE_LONG;
    if (o.style == "short") width = UDAT_STYLE_SHORT;
    else if (o.style == "narrow") width = UDAT_STYLE_NARROW;
    UErrorCode status = U_ZERO_ERROR;
    URelativeDateTimeFormatter *f = F->ureldatefmt_open(
        id.c_str(), nullptr, width, UDISPCTX_CAPITALIZATION_NONE, &status);
    if (failed(status) || f == nullptr) return nullptr;
    return std::make_unique<ICURelativeTimeFormatter>(f, id, o.numeric == "always");
  }

  /// ICU before 67 has only the conjunction/wide list, which is what Android
  /// API 26-32 gets too.
  std::unique_ptr<ListFormatter> openListFormat(
      const ListFormatOptions &o) override {
    const std::string id = icuId(o.locale);
    if (id.empty()) return nullptr;
    UErrorCode status = U_ZERO_ERROR;
    UListFormatter *f = nullptr;
    if (F->ulistfmt_openForType != nullptr) {
      int32_t type = ULISTFMT_TYPE_AND;
      if (o.type == "disjunction") type = ULISTFMT_TYPE_OR;
      else if (o.type == "unit") type = ULISTFMT_TYPE_UNITS;
      int32_t width = ULISTFMT_WIDTH_WIDE;
      if (o.style == "short") width = ULISTFMT_WIDTH_SHORT;
      else if (o.style == "narrow") width = ULISTFMT_WIDTH_NARROW;
      f = F->ulistfmt_openForType(id.c_str(), type, width, &status);
    } else {
      f = F->ulistfmt_open(id.c_str(), &status);
    }
    if (failed(status) || f == nullptr) return nullptr;
    return std::make_unique<ICUListFormatter>(f);
  }

  /**
   * Locale display names with dialect names, the short display length for
   * style "short", and no substitution, so a code ICU has no name for comes
   * back empty and js/intl.js applies `fallback`. dateTimeField uses the
   * pattern generator's field display names at the requested width.
   */
  std::string displayName(
      const std::string &locale, const std::string &type,
      const std::string &style, const std::string &code,
      const std::string &languageDisplay) override {
    const std::string id = icuId(locale);
    if (id.empty()) return {};
    if (type == "currency") {
      const std::u16string c = toU16(code);
      if (c.size() != 3) return {};
      UErrorCode status = U_ZERO_ERROR;
      UBool isChoice = 0;
      int32_t len = 0;
      const UChar *name = F->ucurr_getName(
          c.data(), id.c_str(), UCURR_LONG_NAME, &isChoice, &len, &status);
      if (failed(status) || name == nullptr) return {};
      const std::string n = toUtf8(name, static_cast<size_t>(len));
      return n == code ? std::string() : n;
    }
    if (type == "dateTimeField") {
      int32_t field;
      if (code == "era") field = UDATPG_ERA_FIELD;
      else if (code == "year") field = UDATPG_YEAR_FIELD;
      else if (code == "quarter") field = UDATPG_QUARTER_FIELD;
      else if (code == "month") field = UDATPG_MONTH_FIELD;
      else if (code == "weekOfYear") field = UDATPG_WEEK_OF_YEAR_FIELD;
      else if (code == "weekday") field = UDATPG_WEEKDAY_FIELD;
      else if (code == "day") field = UDATPG_DAY_FIELD;
      else if (code == "dayPeriod") field = UDATPG_DAYPERIOD_FIELD;
      else if (code == "hour") field = UDATPG_HOUR_FIELD;
      else if (code == "minute") field = UDATPG_MINUTE_FIELD;
      else if (code == "second") field = UDATPG_SECOND_FIELD;
      else if (code == "timeZoneName") field = UDATPG_ZONE_FIELD;
      else return {};
      const int32_t width = style == "short"    ? UDATPG_ABBREVIATED
                            : style == "narrow" ? UDATPG_NARROW
                                                : UDATPG_WIDE;
      UErrorCode status = U_ZERO_ERROR;
      UDateTimePatternGenerator *g = F->udatpg_open(id.c_str(), &status);
      if (failed(status) || g == nullptr) return {};
      std::u16string name = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
        return F->udatpg_getFieldDisplayName(g, field, width, b, n, s);
      });
      F->udatpg_close(g);
      return toUtf8(name);
    }

    int32_t contexts[] = {
        languageDisplay == "standard" ? UDISPCTX_STANDARD_NAMES
                                      : UDISPCTX_DIALECT_NAMES,
        style == "long" ? UDISPCTX_LENGTH_FULL : UDISPCTX_LENGTH_SHORT,
        UDISPCTX_NO_SUBSTITUTE,
    };
    UErrorCode status = U_ZERO_ERROR;
    ULocaleDisplayNames *dn =
        F->uldn_openForContext(id.c_str(), contexts, 3, &status);
    if (failed(status) || dn == nullptr) return {};
    std::u16string name;
    if (type == "language") {
      const std::string target = icuId(code);
      name = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
        return F->uldn_localeDisplayName(dn, target.c_str(), b, n, s);
      });
    } else if (type == "region") {
      name = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
        return F->uldn_regionDisplayName(dn, code.c_str(), b, n, s);
      });
    } else if (type == "script") {
      name = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
        return F->uldn_scriptDisplayName(dn, code.c_str(), b, n, s);
      });
    } else if (type == "calendar") {
      name = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
        return F->uldn_keyValueDisplayName(dn, "calendar", legacyCalendar(code).c_str(), b, n, s);
      });
    }
    F->uldn_close(dn);
    return toUtf8(name);
  }

  /// ICU's break iterator; isWordLike is a rule status outside the
  /// UBRK_WORD_NONE range, ICU's own answer as on Android.
  std::vector<Segment> segment(
      const std::string &locale, const std::string &granularity,
      const std::u16string &text) override {
    std::vector<Segment> out;
    if (text.empty()) return out;
    const std::string id = icuId(locale);
    int32_t type = UBRK_CHARACTER;
    if (granularity == "word") type = UBRK_WORD;
    else if (granularity == "sentence") type = UBRK_SENTENCE;
    UErrorCode status = U_ZERO_ERROR;
    UBreakIterator *it = F->ubrk_open(
        type, id.c_str(), text.data(), static_cast<int32_t>(text.size()), &status);
    if (failed(status) || it == nullptr) return out;
    const bool word = type == UBRK_WORD;
    int32_t start = F->ubrk_first(it);
    for (int32_t end = F->ubrk_next(it); end != kBreakDone;
         end = F->ubrk_next(it)) {
      const bool wordLike =
          word && F->ubrk_getRuleStatus(it) >= UBRK_WORD_NONE_LIMIT;
      out.push_back(Segment{start, end, wordLike});
      start = end;
    }
    F->ubrk_close(it);
    return out;
  }

  std::u16string caseMap(
      const std::string &locale, bool upper, const std::u16string &text) override {
    if (text.empty()) return text;
    const std::string id = icuId(locale);
    std::u16string out;
    const bool ok = fillBuffer(out, [&](UChar *b, int32_t n, UErrorCode *s) {
      return upper ? F->u_strToUpper(b, n, text.data(),
                                     static_cast<int32_t>(text.size()),
                                     id.c_str(), s)
                   : F->u_strToLower(b, n, text.data(),
                                     static_cast<int32_t>(text.size()),
                                     id.c_str(), s);
    });
    return ok ? out : text;
  }

  std::vector<std::string> collations() override {
    UErrorCode status = U_ZERO_ERROR;
    std::vector<std::string> out;
    for (std::string &c : drain(F->ucol_getKeywordValues("collation", &status))) {
      if (c != "standard" && c != "search") out.push_back(collationKeywordOf(c));
    }
    return out;
  }

  /// Every ISO code ICU knows, historic ones included, that ICU can also name:
  /// a listed currency must be one Intl.DisplayNames answers for, and ICU
  /// knows a few codes (LSM) it has no name for.
  std::vector<std::string> currencies() override {
    UErrorCode status = U_ZERO_ERROR;
    std::set<std::string> seen;
    for (std::string &c : drain(F->ucurr_openISOCurrencies(UCURR_ALL, &status))) {
      if (c.size() == 3 && !displayName("en", "currency", "long", c, "").empty()) {
        seen.insert(c);
      }
    }
    return std::vector<std::string>(seen.begin(), seen.end());
  }

  int32_t currencyDigits(const std::string &code) override {
    const std::u16string c = toU16(code);
    UErrorCode status = U_ZERO_ERROR;
    const int32_t d = F->ucurr_getDefaultFractionDigits(c.data(), &status);
    return failed(status) ? -1 : d;
  }

  /// The locale's preferred calendars (commonly used only), canonical-location
  /// zones of its region and preferred collations, as V8 reports them.
  /// Android lists every calendar and every collation here instead.
  std::vector<std::string> localeCalendars(const std::string &l) override {
    const std::string id = icuId(l);
    UErrorCode status = U_ZERO_ERROR;
    std::vector<std::string> out;
    for (const std::string &t : drain(F->ucal_getKeywordValuesForLocale(
             "calendar", id.c_str(), 1, &status))) {
      out.push_back(calendarKeywordOf(t));
    }
    return out;
  }

  std::vector<std::string> localeNumberingSystems(const std::string &l) override {
    const std::string ns = numberingSystemOf(icuId(l));
    return ns.empty() ? std::vector<std::string>{} : std::vector<std::string>{ns};
  }

  std::vector<std::string> localeTimeZones(const std::string &l) override {
    const std::string country = charResult([&](char *b, int32_t n, UErrorCode *s) {
      return F->uloc_getCountry(icuId(l).c_str(), b, n, s);
    });
    if (country.empty()) return {};
    UErrorCode status = U_ZERO_ERROR;
    std::vector<std::string> out = drain(F->ucal_openTimeZoneIDEnumeration(
        UCAL_ZONE_TYPE_CANONICAL_LOCATION, country.c_str(), nullptr, &status));
    std::sort(out.begin(), out.end());
    return out;
  }

  std::vector<std::string> localeCollations(const std::string &l) override {
    const std::string id = icuId(l);
    UErrorCode status = U_ZERO_ERROR;
    std::vector<std::string> out;
    for (const std::string &c : drain(F->ucol_getKeywordValuesForLocale(
             "collation", id.c_str(), 1, &status))) {
      if (c != "standard" && c != "search") out.push_back(collationKeywordOf(c));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
  }

  std::string localeHourCycle(const std::string &l) override {
    UErrorCode status = U_ZERO_ERROR;
    UDateTimePatternGenerator *g = F->udatpg_open(icuId(l).c_str(), &status);
    if (failed(status) || g == nullptr) return {};
    const std::u16string j = u"j";
    std::u16string p = u16Result([&](UChar *b, int32_t n, UErrorCode *s) {
      return F->udatpg_getBestPatternWithOptions(g, j.data(), 1, 0, b, n, s);
    });
    F->udatpg_close(g);
    return hourCycleOfPattern(p);
  }

  std::string localeTextDirection(const std::string &l) override {
    UErrorCode status = U_ZERO_ERROR;
    const int32_t o = F->uloc_getCharacterOrientation(icuId(l).c_str(), &status);
    if (failed(status)) return {};
    return o == ULOC_LAYOUT_RTL ? "rtl" : "ltr";
  }

  /// ICU numbers weekdays Sunday = 1; the seam carries ECMA-402's Monday = 1.
  bool localeWeekInfo(const std::string &locale, WeekInfo &out) override {
    UErrorCode status = U_ZERO_ERROR;
    UCalendar *cal = F->ucal_open(
        nullptr, 0, icuId(locale).c_str(), UCAL_GREGORIAN, &status);
    if (failed(status) || cal == nullptr) return false;
    auto toSpec = [](int32_t d) { return d == UCAL_SUNDAY ? 7 : d - 1; };
    out.firstDay = toSpec(F->ucal_getAttribute(cal, UCAL_FIRST_DAY_OF_WEEK));
    out.minimalDays = F->ucal_getAttribute(cal, UCAL_MINIMAL_DAYS_IN_FIRST_WEEK);
    out.weekend.clear();
    for (int32_t d = 1; d <= 7; d++) {
      UErrorCode st = U_ZERO_ERROR;
      if (F->ucal_getDayOfWeekType(cal, d, &st) != UCAL_WEEKDAY && !failed(st)) {
        out.weekend.push_back(toSpec(d));
      }
    }
    std::sort(out.weekend.begin(), out.weekend.end());
    F->ucal_close(cal);
    return true;
  }

 private:

  /// ICU's zone ids, read once: normalizeTimeZone scans them on every
  /// DateTimeFormat construction that names a zone.
  const std::vector<std::string> &zones() {
    if (zones_.empty()) {
      UErrorCode status = U_ZERO_ERROR;
      zones_ = drain(F->ucal_openTimeZones(&status));
    }
    return zones_;
  }

  std::vector<std::string> zones_;
};

}  // namespace

}  // namespace rnqjs::intl

extern "C" void rnqjs_intl_install_desktop_platform() {
  using namespace rnqjs::intl;
  static ICUPlatform *const platform = []() -> ICUPlatform * {
    F = icu::load();
    return F != nullptr ? new ICUPlatform() : nullptr;
  }();
  if (platform != nullptr) setPlatform(platform);
}
