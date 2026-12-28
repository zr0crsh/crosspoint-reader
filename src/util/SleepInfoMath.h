#pragma once

// Pure date, moon-phase and reading-stat helpers for the information sleep
// screens (Calendar, Year in Dots, Word of the Day, Dashboard, Moon Phase).
// No hardware or Arduino dependencies, so the host tests can cover them.

#include <cmath>
#include <cstdint>

namespace sleepinfo {

inline bool isLeapYear(const int year) { return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0; }

// month0: 0 = January.
inline int daysInMonth(const int year, const int month0) {
  static constexpr int DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month0 < 0 || month0 > 11) return 30;
  return month0 == 1 && isLeapYear(year) ? 29 : DAYS[month0];
}

// Days since 1970-01-01 for a proleptic Gregorian date (month1: 1 = January).
inline int64_t daysFromCivil(int year, const unsigned month1, const unsigned day) {
  year -= month1 <= 2 ? 1 : 0;
  const int64_t era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
  const unsigned dayOfYear = (153 * (month1 + (month1 > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const unsigned dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  return era * 146097 + static_cast<int64_t>(dayOfEra) - 719468;
}

// Inverse of daysFromCivil. month1: 1 = January.
inline void civilFromDays(int64_t days, int& year, unsigned& month1, unsigned& day) {
  days += 719468;
  const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const unsigned dayOfEra = static_cast<unsigned>(days - era * 146097);
  const unsigned yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
  const unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
  const unsigned mp = (5 * dayOfYear + 2) / 153;
  day = dayOfYear - (153 * mp + 2) / 5 + 1;
  month1 = mp < 10 ? mp + 3 : mp - 9;
  year = static_cast<int>(yearOfEra) + static_cast<int>(era) * 400 + (month1 <= 2 ? 1 : 0);
}

// Weekday (0 = Sunday) of the first day of a month, from any day in it.
inline int firstWeekdayOfMonth(const int weekdayToday, const int dayOfMonth) {
  return ((weekdayToday - (dayOfMonth - 1)) % 7 + 7) % 7;
}

// Floor division for day numbers from (possibly negative) epochs.
inline int64_t floorDiv(const int64_t value, const int64_t divisor) {
  int64_t q = value / divisor;
  if ((value % divisor != 0) && ((value < 0) != (divisor < 0))) --q;
  return q;
}

// ---- Moon phase ----------------------------------------------------------
// Mean synodic month from a reference new moon (2000-01-06 18:14 UTC). The
// mean month drifts from the true one by up to about half a day, which is
// fine for naming the phase and showing its shape.
inline constexpr double SYNODIC_MONTH_DAYS = 29.530588853;
inline constexpr int64_t REFERENCE_NEW_MOON_UTC = 947182440;

enum class MoonPhaseName : uint8_t {
  New,
  WaxingCrescent,
  FirstQuarter,
  WaxingGibbous,
  Full,
  WaningGibbous,
  LastQuarter,
  WaningCrescent
};

struct MoonPhase {
  double ageDays = 0;       // days since the last new moon
  double fraction = 0;      // 0..1 through the cycle (0 new, 0.5 full)
  double illumination = 0;  // lit share of the disc, 0..1
  MoonPhaseName name = MoonPhaseName::New;
  double daysToFull = 0;
  double daysToNew = 0;
};

inline MoonPhase moonPhaseAt(const int64_t utcEpoch) {
  MoonPhase phase;
  const double days = static_cast<double>(utcEpoch - REFERENCE_NEW_MOON_UTC) / 86400.0;
  double age = std::fmod(days, SYNODIC_MONTH_DAYS);
  if (age < 0) age += SYNODIC_MONTH_DAYS;
  phase.ageDays = age;
  phase.fraction = age / SYNODIC_MONTH_DAYS;
  phase.illumination = (1.0 - std::cos(2.0 * M_PI * phase.fraction)) / 2.0;
  // Eight names, each centred on its point of the cycle.
  const int index = static_cast<int>(std::floor(phase.fraction * 8.0 + 0.5)) % 8;
  phase.name = static_cast<MoonPhaseName>(index);
  const double half = SYNODIC_MONTH_DAYS / 2.0;
  phase.daysToFull = age < half ? half - age : SYNODIC_MONTH_DAYS - age + half;
  phase.daysToNew = SYNODIC_MONTH_DAYS - age;
  return phase;
}

inline const char* moonPhaseLabel(const MoonPhaseName name) {
  switch (name) {
    case MoonPhaseName::New:
      return "NEW MOON";
    case MoonPhaseName::WaxingCrescent:
      return "WAXING CRESCENT";
    case MoonPhaseName::FirstQuarter:
      return "FIRST QUARTER";
    case MoonPhaseName::WaxingGibbous:
      return "WAXING GIBBOUS";
    case MoonPhaseName::Full:
      return "FULL MOON";
    case MoonPhaseName::WaningGibbous:
      return "WANING GIBBOUS";
    case MoonPhaseName::LastQuarter:
      return "LAST QUARTER";
    case MoonPhaseName::WaningCrescent:
      return "WANING CRESCENT";
  }
  return "";
}

// Lit span of one row of the disc, as offsets from the centre in [-halfWidth,
// halfWidth]. Northern-hemisphere view: waxing light grows from the right.
inline void moonLitSpan(const double fraction, const double halfWidth, double& litFrom, double& litTo) {
  const double c = std::cos(2.0 * M_PI * fraction);
  if (fraction <= 0.5) {
    litFrom = halfWidth * c;
    litTo = halfWidth;
  } else {
    litFrom = -halfWidth;
    litTo = -halfWidth * c;
  }
}

// ---- Reading stats ---------------------------------------------------------
// Minutes per local day for the last DAYS days, index DAYS-1 = today.
struct ReadingDays {
  static constexpr int DAYS = 60;
  uint32_t seconds[DAYS] = {};

  // startUtc and utcOffsetMinutes as recorded in reading_sessions.jsonl.
  void add(const int64_t startUtc, const int32_t utcOffsetMinutes, const uint32_t secs, const int64_t todayDay) {
    const int64_t day = floorDiv(startUtc + static_cast<int64_t>(utcOffsetMinutes) * 60, 86400);
    const int64_t back = todayDay - day;
    if (back < 0 || back >= DAYS) return;
    seconds[DAYS - 1 - back] += secs;
  }
  uint32_t minutesDaysAgo(const int daysAgo) const {
    return daysAgo < 0 || daysAgo >= DAYS ? 0 : seconds[DAYS - 1 - daysAgo] / 60;
  }
  uint32_t minutesLastDays(const int count) const {
    uint32_t total = 0;
    for (int day = 0; day < count && day < DAYS; ++day) total += seconds[DAYS - 1 - day];
    return total / 60;
  }
  // Consecutive days with at least a minute of reading, ending today (or
  // yesterday, so an unread morning does not break the streak yet).
  int streakDays() const {
    int start = minutesDaysAgo(0) > 0 ? 0 : 1;
    int streak = 0;
    for (int day = start; day < DAYS && minutesDaysAgo(day) > 0; ++day) ++streak;
    return streak;
  }
};

}  // namespace sleepinfo
