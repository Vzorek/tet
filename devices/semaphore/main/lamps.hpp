#pragma once

#include "../screen.hpp"

#include "SmartLeds.h"

#include <cstdint>

namespace bricks::tet::semaphore {

/**
 * The semaphore's 12 WS2812 LEDs, driven by SmartLeds: the game's colours (`decode_leds`), under the organizer's blink, the
 * root's flash and glow, and a hard error (`shown`). The one driver of their pin.
 */
class Lamps {
  public:
    explicit Lamps(gpio_num_t pin) : m_leds(LED_WS2812B_NEWVARIANT, Leds{}.size(), pin, 0, SingleBuffer) {}

    /// The organizer looks for the device: white flashes for 5 s.
    void start(std::uint64_t now_ms) {
        m_indications._blink_until_ms = now_ms + s_blink_ms;
    }

    /// Whether the device is the root, shown until it changes.
    void root(bool is_root) {
        m_indications._root = is_root;
    }

    /// The device has just become the root: blue flashes for 2 s.
    void confirm(std::uint64_t now_ms) {
        m_indications._confirm_until_ms = now_ms + s_confirm_ms;
    }

    /// Whether a hard error stops the game.
    void error(bool failed) {
        m_indications._error = failed;
    }

    /// The game's colours, from its last render.
    void game(const Leds& colours) {
        m_game = colours;
    }

    /// Every pass of the main loop. Each picture is sent once more than needed, should the radio have disturbed a frame.
    void poll(std::uint64_t now_ms) {
        const auto leds = shown(m_game, m_indications, now_ms);

        if (leds == m_sent && m_repeated)
            return;

        // The last frame (0.4 ms) is long sent; if not, the next pass tries again.
        if (!m_leds.wait(0))
            return;

        m_repeated = leds == m_sent;
        m_sent = leds;

        for (std::size_t i = 0; i < leds.size(); ++i)
            m_leds[i] = Rgb{leds[i]._red, leds[i]._green, leds[i]._blue};

        m_leds.show();
    }

  private:
    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_confirm_ms = 2000;

    SmartLed m_leds;
    Leds m_game{};
    Indications m_indications;
    Leds m_sent{};
    bool m_repeated = false;
};

} // namespace bricks::tet::semaphore
