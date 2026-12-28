#include "InfoSleepScreens.h"

#include <ArduinoJson.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Utf8.h>
#include <esp_random.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "RecentBooksStore.h"
#include "fontIds.h"
#include "util/BookProgress.h"
#include "util/SleepInfoMath.h"

namespace infosleep {
namespace {

constexpr const char* MONTH_NAMES[] = {"JANUARY", "FEBRUARY", "MARCH",     "APRIL",   "MAY",      "JUNE",
                                       "JULY",    "AUGUST",   "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER"};
constexpr const char* MONTH_SHORT[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                       "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
constexpr const char* WEEKDAY_NAMES[] = {"SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY"};
constexpr const char* WEEKDAY_INITIALS[] = {"S", "M", "T", "W", "T", "F", "S"};

constexpr char VOCABULARY_PATH[] = "/vocabulary.jsonl";
constexpr char SESSIONS_PATH[] = "/.crosspoint/reading_sessions.jsonl";
// Only the end of these append-only logs is read, so a long history never
// slows the sleep screen down.
constexpr size_t VOCABULARY_WINDOW_BYTES = 256 * 1024;
constexpr size_t SESSIONS_WINDOW_BYTES = 48 * 1024;
constexpr size_t MAX_RECORD_BYTES = 4096;

struct Clock {
  struct tm local {};
  time_t utc = 0;
  int64_t today = 0;  // local day number since 1970-01-01
};

// A year before 2020 means the clock chip was never set (or lost power).
bool readClock(Clock& clock) {
  if (!halClock.localTime(clock.local) || clock.local.tm_year < 120) return false;
  if (!halClock.utcNow(clock.utc)) return false;
  clock.today = sleepinfo::daysFromCivil(clock.local.tm_year + 1900, static_cast<unsigned>(clock.local.tm_mon + 1),
                                         static_cast<unsigned>(clock.local.tm_mday));
  return true;
}

void drawCentered(const GfxRenderer& renderer, const int fontId, const int centerX, const int y, const char* text,
                  const EpdFontFamily::Style style, const int8_t tracking, const bool black = true) {
  const int width = renderer.getTextAdvanceX(fontId, text, style, tracking);
  renderer.drawText(fontId, centerX - width / 2, y, text, black, style, BidiUtils::BidiBaseDir::AUTO, tracking);
}

void drawLeft(const GfxRenderer& renderer, const int fontId, const int x, const int y, const char* text,
              const EpdFontFamily::Style style, const int8_t tracking) {
  renderer.drawText(fontId, x, y, text, true, style, BidiUtils::BidiBaseDir::AUTO, tracking);
}

void drawRight(const GfxRenderer& renderer, const int fontId, const int right, const int y, const char* text,
               const EpdFontFamily::Style style, const int8_t tracking) {
  const int width = renderer.getTextAdvanceX(fontId, text, style, tracking);
  renderer.drawText(fontId, right - width, y, text, true, style, BidiUtils::BidiBaseDir::AUTO, tracking);
}

void asciiUpper(std::string& text) {
  for (char& c : text) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
}

// Large type: the built-in 18 pt bold face upscaled (as drop caps are), so no
// extra font has to be stored or loaded for the sleep screen.
int bigTextWidth(const GfxRenderer& renderer, const char* text, const int scale256) {
  return renderer.getTextAdvanceX(NOTOSANS_18_FONT_ID, text, EpdFontFamily::BOLD) * scale256 / 256;
}

void drawBigText(const GfxRenderer& renderer, const char* text, int x, const int baselineY, const int scale256) {
  const auto* cursor = reinterpret_cast<const unsigned char*>(text);
  while (*cursor != 0) {
    const uint32_t codepoint = utf8NextCodepoint(&cursor);
    x += renderer.drawScaledCodepoint(NOTOSANS_18_FONT_ID, codepoint, EpdFontFamily::BOLD, x, baselineY, scale256);
  }
}

void drawBigCentered(const GfxRenderer& renderer, const char* text, const int centerX, const int baselineY,
                     const int scale256) {
  drawBigText(renderer, text, centerX - bigTextWidth(renderer, text, scale256) / 2, baselineY, scale256);
}

// Greedy word wrap at spaces; a word wider than the line is cut by codepoint.
std::vector<std::string> wrapText(const GfxRenderer& renderer, const int fontId, const std::string& text,
                                  const int maxWidth, const size_t maxLines, const EpdFontFamily::Style style) {
  std::vector<std::string> lines;
  std::string line;
  size_t position = 0;
  const auto fits = [&](const std::string& candidate) {
    return renderer.getTextAdvanceX(fontId, candidate.c_str(), style) <= maxWidth;
  };
  while (position < text.size() && lines.size() < maxLines) {
    if (text[position] == '\n') {
      lines.push_back(line);
      line.clear();
      ++position;
      continue;
    }
    size_t end = text.find_first_of(" \n", position);
    if (end == std::string::npos) end = text.size();
    std::string word = text.substr(position, end - position);
    position = end < text.size() && text[end] == ' ' ? end + 1 : end;
    if (word.empty()) continue;
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (fits(candidate)) {
      line = candidate;
      continue;
    }
    if (!line.empty()) {
      lines.push_back(line);
      line.clear();
      if (lines.size() >= maxLines) break;
    }
    while (!fits(word) && word.size() > 1) {
      // Hard-cut an over-long word at a codepoint boundary.
      size_t cut = word.size() - 1;
      while (cut > 0 && (static_cast<unsigned char>(word[cut]) & 0xC0) == 0x80) --cut;
      size_t keep = cut;
      while (keep > 0 && !fits(word.substr(0, keep))) {
        --keep;
        while (keep > 0 && (static_cast<unsigned char>(word[keep]) & 0xC0) == 0x80) --keep;
      }
      if (keep == 0) break;
      lines.push_back(word.substr(0, keep));
      word.erase(0, keep);
      if (lines.size() >= maxLines) return lines;
    }
    line = word;
  }
  if (!line.empty() && lines.size() < maxLines) lines.push_back(line);
  if (position < text.size() && !lines.empty()) {
    std::string& last = lines.back();
    while (!last.empty() && !fits(last + "...")) {
      last.pop_back();
      while (!last.empty() && (static_cast<unsigned char>(last.back()) & 0xC0) == 0x80) last.pop_back();
    }
    last += "...";
  }
  return lines;
}

void drawFooter(const GfxRenderer& renderer) {
  drawCentered(renderer, SMALL_FONT_ID, renderer.getScreenWidth() / 2, renderer.getScreenHeight() - 26,
               tr(STR_SLEEPING), EpdFontFamily::REGULAR, 2);
}

void drawHeaderLabel(const GfxRenderer& renderer, const char* label, const Clock* clock) {
  const int centerX = renderer.getScreenWidth() / 2;
  drawCentered(renderer, UI_10_FONT_ID, centerX, 40, label, EpdFontFamily::BOLD, 4);
  if (clock) {
    char date[48];
    snprintf(date, sizeof(date), "%s, %s %d", WEEKDAY_NAMES[clock->local.tm_wday % 7],
             MONTH_NAMES[clock->local.tm_mon % 12], clock->local.tm_mday);
    drawCentered(renderer, SMALL_FONT_ID, centerX, 64, date, EpdFontFamily::REGULAR, 2);
  }
}

// Reads complete lines from the last `window` bytes of a file.
template <typename LineFn>
bool forEachTailLine(const char* path, const size_t window, LineFn&& onLine) {
  HalFile file;
  if (!Storage.exists(path) || !Storage.openFileForRead("SLPI", path, file)) return false;
  const size_t size = file.size();
  const size_t start = size > window ? size - window : 0;
  if (start > 0 && !file.seek(start)) return false;
  std::string line;
  line.reserve(512);
  bool skipPartial = start > 0;
  char chunk[512];
  int got = 0;
  while ((got = file.read(chunk, sizeof(chunk))) > 0) {
    for (int index = 0; index < got; ++index) {
      const char c = chunk[index];
      if (c == '\n') {
        if (!skipPartial && !line.empty()) onLine(line);
        skipPartial = false;
        line.clear();
      } else if (!skipPartial && line.size() < MAX_RECORD_BYTES) {
        line.push_back(c);
      }
    }
  }
  if (!skipPartial && !line.empty()) onLine(line);
  return true;
}

// ---- Calendar ----------------------------------------------------------------

void drawMonthGrid(const GfxRenderer& renderer, const Clock& clock, const int left, const int right, const int top,
                   const int cellHeight) {
  const int cellWidth = (right - left) / 7;
  for (int column = 0; column < 7; ++column) {
    drawCentered(renderer, UI_10_FONT_ID, left + column * cellWidth + cellWidth / 2, top, WEEKDAY_INITIALS[column],
                 EpdFontFamily::BOLD, 0);
  }
  const int year = clock.local.tm_year + 1900;
  const int gridTop = top + renderer.getLineHeight(UI_10_FONT_ID) + 12;
  const int firstColumn = sleepinfo::firstWeekdayOfMonth(clock.local.tm_wday, clock.local.tm_mday);
  const int days = sleepinfo::daysInMonth(year, clock.local.tm_mon);
  const int numberHeight = renderer.getLineHeight(UI_12_FONT_ID);
  char text[8];
  for (int day = 1; day <= days; ++day) {
    const int slot = firstColumn + day - 1;
    const int cellX = left + (slot % 7) * cellWidth;
    const int cellY = gridTop + (slot / 7) * cellHeight;
    const bool today = day == clock.local.tm_mday;
    if (today) renderer.fillRoundedRect(cellX + 6, cellY + 4, cellWidth - 12, cellHeight - 8, 10, Color::Black);
    snprintf(text, sizeof(text), "%d", day);
    drawCentered(renderer, UI_12_FONT_ID, cellX + cellWidth / 2, cellY + (cellHeight - numberHeight) / 2, text,
                 today ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR, 0, !today);
  }
}

bool drawCalendar(const GfxRenderer& renderer, const Clock& clock) {
  const int width = renderer.getScreenWidth();
  const int centerX = width / 2;
  char text[32];
  drawCentered(renderer, UI_12_FONT_ID, centerX, 48, WEEKDAY_NAMES[clock.local.tm_wday % 7], EpdFontFamily::BOLD, 4);
  snprintf(text, sizeof(text), "%d", clock.local.tm_mday);
  drawBigCentered(renderer, text, centerX, 210, 5 * 256);
  snprintf(text, sizeof(text), "%s %d", MONTH_NAMES[clock.local.tm_mon % 12], clock.local.tm_year + 1900);
  drawCentered(renderer, UI_12_FONT_ID, centerX, 236, text, EpdFontFamily::BOLD, 3);
  renderer.drawLine(30, 290, width - 30, 290, true);
  drawMonthGrid(renderer, clock, 30, width - 30, 304, 58);
  drawFooter(renderer);
  return true;
}

// ---- Year in Dots ----------------------------------------------------------

bool drawYearInDots(const GfxRenderer& renderer, const Clock& clock) {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int centerX = width / 2;
  const int year = clock.local.tm_year + 1900;
  char text[48];
  snprintf(text, sizeof(text), "%d", year);
  drawBigCentered(renderer, text, centerX, 140, 4 * 256);
  const int daysInYear = sleepinfo::isLeapYear(year) ? 366 : 365;
  const int dayOfYear = clock.local.tm_yday + 1;
  snprintf(text, sizeof(text), "DAY %d OF %d  /  %d%%", dayOfYear, daysInYear, dayOfYear * 100 / daysInYear);
  drawCentered(renderer, UI_12_FONT_ID, centerX, 162, text, EpdFontFamily::BOLD, 2);

  constexpr int COLUMNS = 15;
  constexpr int DOT = 14;
  const int stepX = std::min(26, (width - 60) / COLUMNS);
  const int rows = (daysInYear + COLUMNS - 1) / COLUMNS;
  const int gridTop = 220;
  const int stepY = std::min(stepX, (height - 70 - gridTop) / rows);
  const int gridLeft = centerX - (COLUMNS * stepX) / 2 + (stepX - DOT) / 2;
  for (int day = 1; day <= daysInYear; ++day) {
    const int x = gridLeft + ((day - 1) % COLUMNS) * stepX;
    const int y = gridTop + ((day - 1) / COLUMNS) * stepY;
    if (day < dayOfYear) {
      renderer.fillRoundedRect(x, y, DOT, DOT, DOT / 2, Color::Black);
    } else if (day == dayOfYear) {
      renderer.fillRoundedRect(x, y, DOT, DOT, DOT / 2, Color::Black);
      renderer.drawRoundedRect(x - 4, y - 4, DOT + 8, DOT + 8, 2, (DOT + 8) / 2, true);
    } else {
      renderer.drawRoundedRect(x, y, DOT, DOT, 1, DOT / 2, true);
    }
  }
  snprintf(text, sizeof(text), "%s %d", MONTH_NAMES[clock.local.tm_mon % 12], clock.local.tm_mday);
  drawCentered(renderer, UI_10_FONT_ID, centerX, height - 52, text, EpdFontFamily::BOLD, 3);
  drawFooter(renderer);
  return true;
}

// ---- Word of the Day --------------------------------------------------------

struct SavedWord {
  std::string word;
  std::string definition;
  std::string title;
};

// One saved lookup, chosen by the date so it stays the same all day (random
// when the clock is not set).
bool pickSavedWord(const Clock* clock, SavedWord& out) {
  size_t count = 0;
  if (!forEachTailLine(VOCABULARY_PATH, VOCABULARY_WINDOW_BYTES, [&](const std::string&) { ++count; }) ||
      count == 0) {
    return false;
  }
  const size_t target = clock ? static_cast<size_t>(clock->today % static_cast<int64_t>(count))
                              : static_cast<size_t>(esp_random() % count);
  size_t index = 0;
  bool found = false;
  forEachTailLine(VOCABULARY_PATH, VOCABULARY_WINDOW_BYTES, [&](const std::string& line) {
    if (found || index++ != target) return;
    JsonDocument filter;
    filter["word"] = true;
    filter["headword"] = true;
    filter["definition"] = true;
    filter["title"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, line, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;
    const char* headword = doc["headword"] | "";
    out.word = headword[0] != '\0' ? headword : (doc["word"] | "");
    out.definition = doc["definition"] | "";
    out.title = doc["title"] | "";
    found = !out.word.empty();
  });
  return found;
}

bool drawWordOfTheDay(const GfxRenderer& renderer, const Clock* clock, const bool allowHint) {
  SavedWord saved;
  const bool hasWord = pickSavedWord(clock, saved);
  if (!hasWord && !allowHint) return false;
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int centerX = width / 2;
  drawHeaderLabel(renderer, "WORD OF THE DAY", clock);
  if (!hasWord) {
    saved.word = "No words yet";
    saved.definition =
        "Turn on Settings > Reader > Save Vocabulary Lookups, then look words up in the dictionary while reading. "
        "A saved word will appear here each day.";
  }
  // Largest scale (up to 3.5x) that keeps the word inside the margins.
  const int available = width - 60;
  const int naturalWidth = std::max(1, bigTextWidth(renderer, saved.word.c_str(), 256));
  const int scale256 = std::max(256, std::min(896, available * 256 / naturalWidth));
  drawBigCentered(renderer, saved.word.c_str(), centerX, 190, scale256);
  renderer.drawLine(centerX - 60, 222, centerX + 60, 222, true);

  const int left = 40;
  const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID) + 4;
  const int top = 246;
  const int bottom = height - 80;
  const auto lines = wrapText(renderer, UI_12_FONT_ID, saved.definition, width - 2 * left,
                              static_cast<size_t>(std::max(1, (bottom - top) / lineHeight)), EpdFontFamily::REGULAR);
  int y = top;
  for (const auto& line : lines) {
    drawLeft(renderer, UI_12_FONT_ID, left, y, line.c_str(), EpdFontFamily::REGULAR, 0);
    y += lineHeight;
  }
  if (hasWord && !saved.title.empty()) {
    std::string source = "FROM " + saved.title;
    asciiUpper(source);
    const auto sourceLines = wrapText(renderer, SMALL_FONT_ID, source, width - 60, 1, EpdFontFamily::REGULAR);
    if (!sourceLines.empty()) {
      drawCentered(renderer, SMALL_FONT_ID, centerX, height - 52, sourceLines.front().c_str(), EpdFontFamily::REGULAR,
                   1);
    }
  }
  drawFooter(renderer);
  return true;
}

// ---- Moon Phase --------------------------------------------------------------

void drawMoonDisc(const GfxRenderer& renderer, const int centerX, const int centerY, const int radius,
                  const double fraction) {
  // The shadowed part is drawn black row by row; the lit part stays white.
  for (int dy = -radius; dy <= radius; ++dy) {
    const double halfWidth = std::sqrt(static_cast<double>(radius) * radius - static_cast<double>(dy) * dy);
    double litFrom = 0;
    double litTo = 0;
    sleepinfo::moonLitSpan(fraction, halfWidth, litFrom, litTo);
    const int rowLeft = centerX - static_cast<int>(halfWidth);
    const int rowRight = centerX + static_cast<int>(halfWidth);
    const int litLeft = centerX + static_cast<int>(std::lround(litFrom));
    const int litRight = centerX + static_cast<int>(std::lround(litTo));
    if (litLeft > rowLeft) renderer.drawLine(rowLeft, centerY + dy, std::min(litLeft, rowRight), centerY + dy, true);
    if (litRight < rowRight) {
      renderer.drawLine(std::max(litRight, rowLeft), centerY + dy, rowRight, centerY + dy, true);
    }
  }
  renderer.drawRoundedRect(centerX - radius, centerY - radius, 2 * radius + 1, 2 * radius + 1, 2, radius, true);
}

void formatDayAhead(const Clock& clock, const double daysAhead, char* out, const size_t size) {
  const int64_t days = static_cast<int64_t>(std::lround(daysAhead));
  int year = 0;
  unsigned month = 1;
  unsigned day = 1;
  sleepinfo::civilFromDays(clock.today + days, year, month, day);
  if (days <= 0) {
    snprintf(out, size, "TODAY");
  } else {
    snprintf(out, size, "%s %u  /  IN %lld DAY%s", MONTH_SHORT[(month - 1) % 12], day, static_cast<long long>(days),
             days == 1 ? "" : "S");
  }
}

bool drawMoonPhase(const GfxRenderer& renderer, const Clock& clock) {
  const int width = renderer.getScreenWidth();
  const int centerX = width / 2;
  const auto phase = sleepinfo::moonPhaseAt(static_cast<int64_t>(clock.utc));
  drawHeaderLabel(renderer, "MOON PHASE", &clock);
  const int radius = std::min(150, (width - 80) / 2);
  drawMoonDisc(renderer, centerX, 110 + radius, radius, phase.fraction);
  int y = 110 + 2 * radius + 34;
  drawCentered(renderer, UI_12_FONT_ID, centerX, y, sleepinfo::moonPhaseLabel(phase.name), EpdFontFamily::BOLD, 4);
  char text[48];
  snprintf(text, sizeof(text), "%d%% ILLUMINATED  /  DAY %d OF 29", static_cast<int>(phase.illumination * 100 + 0.5),
           static_cast<int>(phase.ageDays) + 1);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 6;
  drawCentered(renderer, SMALL_FONT_ID, centerX, y, text, EpdFontFamily::REGULAR, 2);

  y += 60;
  renderer.drawLine(40, y - 20, width - 40, y - 20, true);
  drawLeft(renderer, UI_10_FONT_ID, 40, y, "NEXT FULL MOON", EpdFontFamily::BOLD, 2);
  formatDayAhead(clock, phase.daysToFull, text, sizeof(text));
  drawRight(renderer, UI_10_FONT_ID, width - 40, y, text, EpdFontFamily::REGULAR, 1);
  y += renderer.getLineHeight(UI_10_FONT_ID) + 14;
  drawLeft(renderer, UI_10_FONT_ID, 40, y, "NEXT NEW MOON", EpdFontFamily::BOLD, 2);
  formatDayAhead(clock, phase.daysToNew, text, sizeof(text));
  drawRight(renderer, UI_10_FONT_ID, width - 40, y, text, EpdFontFamily::REGULAR, 1);
  drawFooter(renderer);
  return true;
}

// ---- Dashboard -----------------------------------------------------------------

sleepinfo::ReadingDays readReadingDays(const int64_t today) {
  sleepinfo::ReadingDays days;
  forEachTailLine(SESSIONS_PATH, SESSIONS_WINDOW_BYTES, [&](const std::string& line) {
    JsonDocument filter;
    filter["start"] = true;
    filter["secs"] = true;
    filter["tz"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, line, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;
    const int64_t start = doc["start"] | static_cast<int64_t>(0);
    const uint32_t seconds = doc["secs"] | static_cast<uint32_t>(0);
    const int32_t offset = doc["tz"] | static_cast<int32_t>(0);
    if (start > 0 && seconds > 0) days.add(start, offset, seconds, today);
  });
  return days;
}

void formatMinutes(const uint32_t minutes, char* out, const size_t size) {
  if (minutes >= 60) {
    snprintf(out, size, "%luh%02lu", static_cast<unsigned long>(minutes / 60), static_cast<unsigned long>(minutes % 60));
  } else {
    snprintf(out, size, "%lu", static_cast<unsigned long>(minutes));
  }
}

bool drawDashboard(const GfxRenderer& renderer, const Clock& clock) {
  const int width = renderer.getScreenWidth();
  const int left = 36;
  const int right = width - 36;
  char text[64];

  // Date block: big day number, weekday and month beside it, moon on the right.
  snprintf(text, sizeof(text), "%d", clock.local.tm_mday);
  drawBigText(renderer, text, left, 136, 4 * 256);
  const int besideX = left + bigTextWidth(renderer, text, 4 * 256) + 22;
  drawLeft(renderer, UI_12_FONT_ID, besideX, 66, WEEKDAY_NAMES[clock.local.tm_wday % 7], EpdFontFamily::BOLD, 3);
  snprintf(text, sizeof(text), "%s %d", MONTH_NAMES[clock.local.tm_mon % 12], clock.local.tm_year + 1900);
  drawLeft(renderer, UI_12_FONT_ID, besideX, 94, text, EpdFontFamily::REGULAR, 2);
  const auto phase = sleepinfo::moonPhaseAt(static_cast<int64_t>(clock.utc));
  drawMoonDisc(renderer, right - 28, 84, 26, phase.fraction);
  renderer.drawLine(left, 168, right, 168, true);

  // Now reading.
  int y = 186;
  drawLeft(renderer, UI_10_FONT_ID, left, y, "NOW READING", EpdFontFamily::BOLD, 3);
  y += renderer.getLineHeight(UI_10_FONT_ID) + 8;
  const auto& books = RECENT_BOOKS.getBooks();
  if (books.empty()) {
    drawLeft(renderer, UI_12_FONT_ID, left, y, "No book opened yet", EpdFontFamily::REGULAR, 0);
    y += 2 * renderer.getLineHeight(UI_12_FONT_ID);
  } else {
    const auto& book = books.front();
    const auto titleLines =
        wrapText(renderer, UI_12_FONT_ID, book.title.empty() ? book.path : book.title, right - left, 2,
                 EpdFontFamily::BOLD);
    for (const auto& line : titleLines) {
      drawLeft(renderer, UI_12_FONT_ID, left, y, line.c_str(), EpdFontFamily::BOLD, 0);
      y += renderer.getLineHeight(UI_12_FONT_ID);
    }
    if (!book.author.empty()) {
      const auto authorLines = wrapText(renderer, UI_10_FONT_ID, book.author, right - left, 1, EpdFontFamily::REGULAR);
      if (!authorLines.empty()) {
        drawLeft(renderer, UI_10_FONT_ID, left, y + 2, authorLines.front().c_str(), EpdFontFamily::REGULAR, 0);
      }
      y += renderer.getLineHeight(UI_10_FONT_ID) + 4;
    }
    const int percent = loadBookProgress(book.path);
    y += 10;
    const int barHeight = 12;
    const int barRight = right - 56;
    renderer.drawRect(left, y, barRight - left, barHeight, true);
    if (percent > 0) {
      const int fillTo = left + 3 + (barRight - left - 6) * std::min(percent, 100) / 100;
      for (int x = left + 3; x + 6 <= fillTo; x += 9) renderer.fillRect(x, y + 3, 6, barHeight - 6, true);
    }
    snprintf(text, sizeof(text), percent >= 0 ? "%d%%" : "--", percent);
    drawRight(renderer, UI_10_FONT_ID, right, y - 6, text, EpdFontFamily::BOLD, 1);
    y += barHeight;
  }
  y += 22;
  renderer.drawLine(left, y, right, y, true);

  // Reading stats from the session log.
  y += 18;
  drawLeft(renderer, UI_10_FONT_ID, left, y, "READING", EpdFontFamily::BOLD, 3);
  y += renderer.getLineHeight(UI_10_FONT_ID) + 10;
  const auto days = readReadingDays(clock.today);
  const int columnWidth = (right - left) / 3;
  const char* labels[] = {"TODAY (MIN)", "THIS WEEK", "STREAK (DAYS)"};
  char values[3][16];
  formatMinutes(days.minutesDaysAgo(0), values[0], sizeof(values[0]));
  formatMinutes(days.minutesLastDays(7), values[1], sizeof(values[1]));
  snprintf(values[2], sizeof(values[2]), "%d", days.streakDays());
  for (int column = 0; column < 3; ++column) {
    const int x = left + column * columnWidth;
    // 2x type, shrunk so a long value ("12h40") stays inside its column.
    const int natural = std::max(1, bigTextWidth(renderer, values[column], 256));
    const int scale256 = std::max(256, std::min(2 * 256, (columnWidth - 14) * 256 / natural));
    drawBigText(renderer, values[column], x, y + 40, scale256);
    drawLeft(renderer, SMALL_FONT_ID, x, y + 50, labels[column], EpdFontFamily::REGULAR, 1);
  }
  y += 92;

  // Last seven days as bars, oldest on the left.
  const int chartBottom = std::min(renderer.getScreenHeight() - 90, y + 150);
  const int chartHeight = chartBottom - y;
  uint32_t most = 1;
  for (int ago = 0; ago < 7; ++ago) most = std::max(most, days.minutesDaysAgo(ago));
  const int slot = (right - left) / 7;
  for (int index = 0; index < 7; ++index) {
    const int ago = 6 - index;
    const uint32_t minutes = days.minutesDaysAgo(ago);
    const int barHeight = minutes == 0 ? 0 : std::max(4, static_cast<int>(chartHeight * minutes / most));
    const int x = left + index * slot + slot / 4;
    if (barHeight > 0) {
      renderer.fillRect(x, chartBottom - barHeight, slot / 2, barHeight, true);
    } else {
      renderer.drawLine(x, chartBottom - 1, x + slot / 2, chartBottom - 1, true);
    }
    const int weekday = ((clock.local.tm_wday - ago) % 7 + 7) % 7;
    drawCentered(renderer, UI_10_FONT_ID, x + slot / 4, chartBottom + 8, WEEKDAY_INITIALS[weekday],
                 ago == 0 ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR, 0);
  }
  drawFooter(renderer);
  return true;
}

}  // namespace

bool draw(const GfxRenderer& renderer, const Screen screen, const bool allowHint) {
  Clock clock;
  const bool clockSet = readClock(clock);
  switch (screen) {
    case Screen::Calendar:
      return clockSet && drawCalendar(renderer, clock);
    case Screen::YearInDots:
      return clockSet && drawYearInDots(renderer, clock);
    case Screen::WordOfTheDay:
      return drawWordOfTheDay(renderer, clockSet ? &clock : nullptr, allowHint);
    case Screen::Dashboard:
      return clockSet && drawDashboard(renderer, clock);
    case Screen::MoonPhase:
      return clockSet && drawMoonPhase(renderer, clock);
  }
  return false;
}

}  // namespace infosleep
