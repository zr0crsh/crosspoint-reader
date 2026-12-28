#include <gtest/gtest.h>

#include "util/SleepInfoMath.h"

namespace {

using sleepinfo::MoonPhaseName;

TEST(SleepInfoCalendar, DaysFromCivilMatchesKnownDates) {
  EXPECT_EQ(sleepinfo::daysFromCivil(1970, 1, 1), 0);
  EXPECT_EQ(sleepinfo::daysFromCivil(1969, 12, 31), -1);
  EXPECT_EQ(sleepinfo::daysFromCivil(2000, 2, 29), 11016);
  EXPECT_EQ(sleepinfo::daysFromCivil(2026, 12, 28), 20815);
}

TEST(SleepInfoCalendar, CivilFromDaysRoundTrips) {
  for (const int64_t days : {int64_t{-1}, int64_t{0}, int64_t{11016}, int64_t{20815}, int64_t{20821}}) {
    int year = 0;
    unsigned month = 0;
    unsigned day = 0;
    sleepinfo::civilFromDays(days, year, month, day);
    EXPECT_EQ(sleepinfo::daysFromCivil(year, month, day), days);
  }
  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  sleepinfo::civilFromDays(20821, year, month, day);  // six days after 28 Dec 2026
  EXPECT_EQ(year, 2027);
  EXPECT_EQ(month, 1u);
  EXPECT_EQ(day, 3u);
}

TEST(SleepInfoCalendar, MonthLengthsAndLeapYears) {
  EXPECT_EQ(sleepinfo::daysInMonth(2024, 1), 29);
  EXPECT_EQ(sleepinfo::daysInMonth(2026, 1), 28);
  EXPECT_EQ(sleepinfo::daysInMonth(1900, 1), 28);
  EXPECT_EQ(sleepinfo::daysInMonth(2000, 1), 29);
  EXPECT_EQ(sleepinfo::daysInMonth(2026, 11), 31);
}

TEST(SleepInfoCalendar, FirstWeekdayOfMonth) {
  // Monday 28 December 2026 -> 1 December 2026 is a Tuesday.
  EXPECT_EQ(sleepinfo::firstWeekdayOfMonth(1, 28), 2);
  // Sunday 1 March 2026 is its own first day.
  EXPECT_EQ(sleepinfo::firstWeekdayOfMonth(0, 1), 0);
  // Saturday 31 January 2026 -> 1 January 2026 is a Thursday.
  EXPECT_EQ(sleepinfo::firstWeekdayOfMonth(6, 31), 4);
}

TEST(SleepInfoMoon, NamesKnownPhasesOfApril2024) {
  const auto newMoon = sleepinfo::moonPhaseAt(1712600460);  // 2024-04-08 18:21 UTC (eclipse)
  EXPECT_EQ(newMoon.name, MoonPhaseName::New);
  EXPECT_LT(newMoon.illumination, 0.03);
  const auto firstQuarter = sleepinfo::moonPhaseAt(1713208380);  // 2024-04-15 19:13 UTC
  EXPECT_EQ(firstQuarter.name, MoonPhaseName::FirstQuarter);
  EXPECT_NEAR(firstQuarter.illumination, 0.5, 0.1);
  const auto full = sleepinfo::moonPhaseAt(1713916140);  // 2024-04-23 23:49 UTC
  EXPECT_EQ(full.name, MoonPhaseName::Full);
  EXPECT_GT(full.illumination, 0.97);
  const auto lastQuarter = sleepinfo::moonPhaseAt(1714562820);  // 2024-05-01 11:27 UTC
  EXPECT_EQ(lastQuarter.name, MoonPhaseName::LastQuarter);
}

TEST(SleepInfoMoon, CountdownsStayWithinOneCycle) {
  const auto newMoon = sleepinfo::moonPhaseAt(1712600460);
  EXPECT_NEAR(newMoon.daysToFull, 15.2, 1.0);  // full moon on 23 April
  const auto full = sleepinfo::moonPhaseAt(1713916140);
  EXPECT_LT(full.daysToFull, 1.0 + sleepinfo::SYNODIC_MONTH_DAYS);
  EXPECT_NEAR(full.daysToNew, 14.8, 1.0);
  EXPECT_GT(full.daysToNew, 0.0);
}

TEST(SleepInfoMoon, LitSpanGrowsFromTheRightWhileWaxing) {
  double from = 0;
  double to = 0;
  sleepinfo::moonLitSpan(0.25, 100.0, from, to);  // first quarter: right half
  EXPECT_NEAR(from, 0.0, 1e-6);
  EXPECT_NEAR(to, 100.0, 1e-6);
  sleepinfo::moonLitSpan(0.5, 100.0, from, to);  // full
  EXPECT_NEAR(from, -100.0, 1e-6);
  EXPECT_NEAR(to, 100.0, 1e-6);
  sleepinfo::moonLitSpan(0.75, 100.0, from, to);  // last quarter: left half
  EXPECT_NEAR(from, -100.0, 1e-6);
  EXPECT_NEAR(to, 0.0, 1e-6);
}

TEST(SleepInfoReading, GroupsSessionsByLocalDayAndCountsStreak) {
  sleepinfo::ReadingDays days;
  const int64_t today = sleepinfo::daysFromCivil(2026, 12, 28);
  const int64_t midnightUtc = today * 86400;
  // 23:30 local on the 27th in New York (UTC-5) is 04:30 UTC on the 28th.
  days.add(midnightUtc + 4 * 3600 + 1800, -300, 600, today);
  // Today 10:00 local, 25 minutes.
  days.add(midnightUtc + 15 * 3600, -300, 1500, today);
  // The 26th, 5 minutes.
  days.add(midnightUtc - 2 * 86400 + 15 * 3600, -300, 300, today);
  // Outside the window is ignored.
  days.add(midnightUtc - 400LL * 86400, -300, 9999, today);
  EXPECT_EQ(days.minutesDaysAgo(0), 25u);
  EXPECT_EQ(days.minutesDaysAgo(1), 10u);
  EXPECT_EQ(days.minutesDaysAgo(2), 5u);
  EXPECT_EQ(days.minutesLastDays(7), 40u);
  EXPECT_EQ(days.streakDays(), 3);
}

TEST(SleepInfoReading, StreakSurvivesAnUnreadToday) {
  sleepinfo::ReadingDays days;
  const int64_t today = 20815;
  days.add((today - 1) * 86400 + 3600, 0, 120, today);
  days.add((today - 2) * 86400 + 3600, 0, 120, today);
  days.add((today - 4) * 86400 + 3600, 0, 120, today);
  EXPECT_EQ(days.streakDays(), 2);
}

}  // namespace
