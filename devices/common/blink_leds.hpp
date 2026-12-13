#pragma once

#include "led_strip.h"

#include <cstddef>
#include <cstdint>

namespace bricks::tet {

/**
 * The board's chain of WS2812 LEDs, flashed white for 5 s when the organizer looks for the device
 * (docs/sessions.md). On the root they glow blue all the time, and flash blue for 2 s as it becomes the root
 * (docs/devices.md#one-of-them-is-the-root); otherwise they are dark. Never asks the game anything. Driven by Espressif's
 * led_strip over the RMT, as the semaphore's (devices/semaphore/main/lamps.hpp).
 */
template <std::size_t Count> class BlinkLeds {
  public:
    explicit BlinkLeds(gpio_num_t pin) {
        // A bit is 1.2 us, high for 0.3 us or 0.9 us.
        const led_strip_config_t strip{.strip_gpio_num = pin,
                                       .max_leds = Count,
                                       .led_model = LED_MODEL_CUSTOM,
                                       .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
                                       .timings = {.t0h_ns = 300, .t1h_ns = 900, .t0l_ns = 900, .t1l_ns = 300, .reset_us = 280},
                                       .flags = {}};
        const led_strip_rmt_config_t rmt{
            .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10'000'000, .mem_block_symbols = 0, .flags = {}};
        ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip, &rmt, &m_strip));
        show({});
    }

    void start(std::uint64_t now_ms) {
        m_until_ms = now_ms + s_blink_ms;
    }

    /// Whether the device is the root, shown until it changes.
    void root(bool is_root) {
        m_root = is_root;
    }

    /// The device has just become the root.
    void confirm(std::uint64_t now_ms) {
        m_confirm_until_ms = now_ms + s_confirm_ms;
    }

    /// Every pass of the main loop. Each colour is sent once more than needed, should the radio have disturbed a frame.
    void poll(std::uint64_t now_ms) {
        const auto phase = now_ms / s_phase_ms;

        if (phase == m_phase)
            return;

        m_phase = phase;
        const bool lit = phase % 2 == 0;
        Colour colour{};

        if (now_ms < m_until_ms)
            colour = lit ? Colour{s_level, s_level, s_level} : Colour{};
        else if (now_ms < m_confirm_until_ms)
            colour = lit ? Colour{0, 0, s_level} : Colour{};
        else if (m_root)
            colour = Colour{0, 0, s_root_level};

        if (colour == m_shown && m_repeated)
            return;

        m_repeated = colour == m_shown;
        m_shown = colour;
        show(colour);
    }

  private:
    struct Colour {
        std::uint8_t red = 0, green = 0, blue = 0;
        bool operator==(const Colour&) const = default;
    };

    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_confirm_ms = 2000;
    static constexpr std::uint8_t s_root_level = 8; ///< A glow that a board can keep up all game.
    static constexpr std::uint64_t s_phase_ms = 250;
    static constexpr std::uint8_t s_level = 32; ///< Of 255: as 12 LEDs at full white take more than a board has.

    led_strip_handle_t m_strip = nullptr;
    std::uint64_t m_until_ms = 0;
    std::uint64_t m_confirm_until_ms = 0;
    std::uint64_t m_phase = 0;
    bool m_root = false;
    Colour m_shown{};
    bool m_repeated = false;

    void show(Colour colour) {
        for (std::size_t i = 0; i < Count; ++i)
            led_strip_set_pixel(m_strip, i, colour.red, colour.green, colour.blue);

        // Waits for the frame and the reset after it, under half a millisecond.
        ESP_ERROR_CHECK_WITHOUT_ABORT(led_strip_refresh(m_strip));
    }
};

} // namespace bricks::tet
