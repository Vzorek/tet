#pragma once

#include "../screen.hpp"

#include "led_strip.h"

#include <cstdint>

namespace bricks::tet::semaphore {

/**
 * The semaphore's 12 WS2812 LEDs, driven by Espressif's led_strip over the RMT: the game's colours (`decode_leds`), under the organizer's blink, the
 * root's flash and glow, and a hard error (`shown`). The one driver of their pin.
 */
class Lamps {
  public:
    explicit Lamps(gpio_num_t pin) {
        // The WS2812B's new-variant timing, as GhostBuster's original firmware sent it (SmartLeds' LED_WS2812B_NEWVARIANT),
        // in ticks of 50 ns so that no time is rounded.
        const led_strip_config_t strip{.strip_gpio_num = pin,
                                       .max_leds = Leds{}.size(),
                                       .led_model = LED_MODEL_CUSTOM,
                                       .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
                                       .timings = {.t0h_ns = 200, .t1h_ns = 750, .t0l_ns = 750, .t1l_ns = 200, .reset_us = 300},
                                       .flags = {}};
        const led_strip_rmt_config_t rmt{
            .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 20'000'000, .mem_block_symbols = 0, .flags = {}};
        ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip, &rmt, &m_strip));
    }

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

        m_repeated = leds == m_sent;
        m_sent = leds;

        for (std::size_t i = 0; i < leds.size(); ++i)
            led_strip_set_pixel(m_strip, i, leds[i]._red, leds[i]._green, leds[i]._blue);

        // Waits for the frame and the reset after it, under a millisecond.
        ESP_ERROR_CHECK_WITHOUT_ABORT(led_strip_refresh(m_strip));
    }

  private:
    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_confirm_ms = 2000;

    led_strip_handle_t m_strip = nullptr;
    Leds m_game{};
    Indications m_indications;
    Leds m_sent{};
    bool m_repeated = false;
};

} // namespace bricks::tet::semaphore
