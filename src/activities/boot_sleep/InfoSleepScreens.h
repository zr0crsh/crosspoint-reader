#pragma once

#include <cstdint>

class GfxRenderer;

// Built-in information sleep screens, drawn from the clock chip and data the
// firmware already keeps (vocabulary history, reading sessions, recent books).
// No plugin, image or network is needed.
namespace infosleep {

enum class Screen : uint8_t { Calendar, YearInDots, WordOfTheDay, Dashboard, MoonPhase };
inline constexpr Screen ROTATION[] = {Screen::Calendar, Screen::WordOfTheDay, Screen::Dashboard, Screen::MoonPhase,
                                      Screen::YearInDots};
inline constexpr uint8_t ROTATION_COUNT = sizeof(ROTATION) / sizeof(ROTATION[0]);

// Draws `screen` into the cleared framebuffer (the caller presents it).
// Returns false when it cannot be shown: the clock is not set, or, with
// allowHint false, Word of the Day has no saved words yet. With allowHint
// true an empty Word of the Day draws a short how-to instead.
bool draw(const GfxRenderer& renderer, Screen screen, bool allowHint);

}  // namespace infosleep
