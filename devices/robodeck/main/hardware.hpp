#pragma once

#include "../../common/blink_leds.hpp"
#include "../screen.hpp"
#include "panel.hpp"

#include "bricks/tet/hardware.hpp"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace bricks::tet::robodeck {

/// A press of button `Index` of `buttons`.
template <std::size_t Index> struct Press {
    static constexpr std::string_view name = buttons[Index];
};

template <typename> struct PressList;

template <std::size_t... Index> struct PressList<std::index_sequence<Index...>> {
    using type = bricks::utility::type_list::type<Press<Index>...>;
};

/// Saturn v1.1.0 (RoboticsBrno/Saturn: saturn.kicad_pcb; HARDWARE.md).
struct Pins {
    /// In the order of `buttons`; each to ground when pressed. BOOT has a 10k pull-up on the board, the D-pad module a
    /// 10k pull-up each (RB00-pmod-gadgets pmod/DPad). The D-pad sits in PMOD 2, as on the tested deck: its pins 1 to 4 are
    /// GPIO 2, 10, 42, 40, none of them a strapping pin. Which of its switches is which direction is the pin order of
    /// RoboCamp 2026's lesson 4.5, unchecked on a module.
    static constexpr std::array<gpio_num_t, 5> buttons{GPIO_NUM_0, GPIO_NUM_2, GPIO_NUM_10, GPIO_NUM_42, GPIO_NUM_40};
    /// The board's own WS2812B (SaturnPins.ILED).
    static constexpr gpio_num_t led = GPIO_NUM_48;
};

/// The buttons polled: BOOT, and the D-pad's unless it is configured away (Kconfig.projbuild).
#ifdef CONFIG_TET_ROBODECK_DPAD
inline constexpr std::size_t polled_buttons = 5;
#else
inline constexpr std::size_t polled_buttons = 1;
#endif

/**
 * The deck's buttons, its 64×64 panel and its RGB LED, and the serial console. A press is the event of its button's
 * name, as is `in <name>` on the console; `reading(<name>)` is 1 while it is held. Each render sets the panel's pixels
 * (`decode_screen`) and is printed as `TET OUTPUT <ms> <output>` when it changes. A hard error darkens the panel but for
 * a red frame, and prints `TET ERROR <Name>`. `blink` flashes a white frame on the panel, and the RGB LED, for 5 s. On
 * the root, the panel's top row is blue over the game's picture and the RGB LED glows dim blue; `confirm` flashes a blue
 * frame and the LED for 2 s as it becomes the root (docs/devices.md#one-of-them-is-the-root).
 */
class RoboDeckHardware {
  public:
    using Events = PressList<std::make_index_sequence<buttons.size()>>::type;
    using State = std::optional<std::string>;

    RoboDeckHardware() : m_panel(flipped), m_led(Pins::led) {
        gpio_config_t inputs{};

        for (std::size_t i = 0; i < polled_buttons; ++i)
            inputs.pin_bit_mask |= 1ULL << Pins::buttons[i];

        inputs.mode = GPIO_MODE_INPUT;
        // For a PMOD 2 without the D-pad: its pins then read released.
        inputs.pull_up_en = GPIO_PULLUP_ENABLE;
        ESP_ERROR_CHECK(gpio_config(&inputs));
    }

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        m_handlers[index_of(Event::name)] = [handler = std::move(handler)] { handler(Event{}); };
    }

    /// Posts the press of the button named `name`; false if the deck has none of that name.
    bool post(std::string_view name) {
        const auto index = index_of(name);

        if (index == buttons.size() || !m_handlers[index])
            return false;

        m_handlers[index]();
        return true;
    }

    /// Every pass of the main loop, some 20 ms apart, which is enough to ignore a button's bounce.
    void poll(std::uint64_t now_ms) {
        for (std::size_t i = 0; i < polled_buttons; ++i) {
            const bool held = gpio_get_level(Pins::buttons[i]) == 0;

            if (held == m_held[i])
                continue;

            m_held[i] = held;
            ++m_version;

            if (held && m_handlers[i])
                m_handlers[i]();
        }

        m_led.poll(now_ms);
        show(now_ms);
    }

    void apply(const State& state) {
        const auto output = state.value_or("null");

        if (!m_error && output == m_shown)
            return;

        m_error.reset();
        m_shown = output;

        if (!decode_screen(state ? std::optional<std::string_view>(*state) : std::nullopt, m_screen))
            m_screen = Screen{};

        ++m_drawn;
        printf("TET OUTPUT %llu %s\n", static_cast<unsigned long long>(esp_timer_get_time() / 1000), output.c_str());
        fflush(stdout);
    }

    /// A warning beside the game, such as a setup that is not the root's, on the console; empty when it is over.
    void warning(std::string_view text) {
        printf("TET WARNING %.*s\n", static_cast<int>(text.size()), text.data());
        fflush(stdout);
    }

    void error(bricks::tet::Error error) {
        if (m_error == error)
            return;

        m_error = error;
        ++m_drawn;
        printf("TET ERROR %s\n", std::string(bricks::tet::name(error)).c_str());
        fflush(stdout);
    }

    void blink(std::uint64_t now_ms) {
        m_blink_until_ms = now_ms + s_blink_ms;
        m_led.start(now_ms);
    }

    /// Whether the deck is the root, shown until it changes: the panel's top row blue, the RGB LED a dim blue.
    void root(bool is_root) {
        m_root = is_root;
        m_led.root(is_root);
    }

    /// The deck has just become the root: the panel's frame and the RGB LED flash blue for 2 s.
    void confirm(std::uint64_t now_ms) {
        m_confirm_until_ms = now_ms + s_confirm_ms;
        m_led.confirm(now_ms);
    }

    /// The deck has no card reader of its own.
    std::optional<bricks::tet::GuestType> guest() const {
        return std::nullopt;
    }

    std::optional<std::int32_t> reading(std::string_view name) const {
        const auto index = index_of(name);
        return index == buttons.size() ? std::nullopt : std::optional<std::int32_t>(m_held[index]);
    }

    std::uint32_t physical_version() const {
        return m_version;
    }

  private:
#ifdef CONFIG_TET_ROBODECK_FLIP
    static constexpr bool flipped = true;
#else
    static constexpr bool flipped = false;
#endif
    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_confirm_ms = 2000;
    static constexpr std::uint64_t s_phase_ms = 250;
    /// An unchanged picture is sent again this often, should the display board have restarted or lost a frame.
    static constexpr std::uint64_t s_refresh_ms = 1000;
    static constexpr Colour s_red{._red = 255};
    static constexpr Colour s_white{._red = 255, ._green = 255, ._blue = 255};
    static constexpr Colour s_blue{._blue = 255};

    Panel m_panel;
    bricks::tet::BlinkLeds<1> m_led;
    std::array<std::function<void()>, buttons.size()> m_handlers;
    std::array<bool, buttons.size()> m_held{};
    std::uint32_t m_version = 0;
    std::string m_shown = "?";
    std::optional<bricks::tet::Error> m_error;
    Screen m_screen;
    /// Counts changes of `m_screen` and `m_error`, so that a picture is compared without keeping a copy.
    std::uint32_t m_drawn = 0;
    std::optional<std::tuple<std::uint32_t, std::optional<Colour>, bool>> m_sent;
    std::uint64_t m_sent_ms = 0;
    std::uint64_t m_blink_until_ms = 0;
    std::uint64_t m_confirm_until_ms = 0;
    bool m_root = false;

    static constexpr std::size_t index_of(std::string_view name) {
        std::size_t i = 0;

        while (i < buttons.size() && buttons[i] != name)
            ++i;

        return i;
    }

    void show(std::uint64_t now_ms) {
        std::optional<Colour> frame;

        const bool lit = now_ms / s_phase_ms % 2 == 0;

        if (m_error)
            frame = s_red;
        else if (now_ms < m_blink_until_ms && lit)
            frame = s_white;
        else if (now_ms < m_confirm_until_ms && lit)
            frame = s_blue;

        // The root's top row, over the game's picture but under a hard error, a blink and its own flash.
        const bool root_row = m_root && !m_error;
        const auto picture = std::tuple(m_drawn, frame, root_row);

        if (picture == m_sent && now_ms < m_sent_ms + s_refresh_ms)
            return;

        constexpr auto last = Screen::side - 1;

        for (std::size_t y = 0; y < Screen::side; ++y)
            for (std::size_t x = 0; x < Screen::side; ++x) {
                const bool edge = x == 0 || y == 0 || x == last || y == last;
                m_panel.set(x, y, frame && edge      ? *frame
                                  : m_error            ? Colour{}
                                  : root_row && y == 0 ? s_blue
                                                       : m_screen.at(x, y));
            }

        m_sent = picture;
        m_sent_ms = now_ms;
        m_panel.send();
    }
};

} // namespace bricks::tet::robodeck
