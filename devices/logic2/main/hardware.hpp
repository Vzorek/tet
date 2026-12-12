#pragma once

#include "../screen.hpp"
#include "buzzer.hpp"
#include "strip.hpp"

#include "bricks/tet/hardware.hpp"
#include "driver/gpio.h"
#include "esp_timer.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace bricks::tet::logic2 {

/// A press of button `Index` of `buttons`.
template <std::size_t Index> struct Press {
    static constexpr std::string_view name = buttons[Index];
};

template <typename> struct PressList;

template <std::size_t... Index> struct PressList<std::index_sequence<Index...>> {
    using type = bricks::utility::type_list::type<Press<Index>...>;
};

/// Logic v2.0 (RoboticsBrno's RB3205-Logic hardware/v2.0 as of 57f25ba, and Logic_library's include/platform/2_0.hpp).
/// The v2.1 drawings keep the strips, their power and the buzzer, but move the buttons (docs/devices.md).
struct Pins {
    /// In the order of `buttons`. To ground when pressed, with no resistor of their own.
    static constexpr std::array<gpio_num_t, 10> buttons{GPIO_NUM_47, GPIO_NUM_7,  GPIO_NUM_1,  GPIO_NUM_6, GPIO_NUM_5,
                                                        GPIO_NUM_8,  GPIO_NUM_14, GPIO_NUM_10, GPIO_NUM_4, GPIO_NUM_9};
    static constexpr gpio_num_t display = GPIO_NUM_45; ///< 100 WS2812B, the 10×10: LED y * 10 + x (Display.cpp).
    static constexpr gpio_num_t status = GPIO_NUM_46;  ///< 5 WS2812C, above the 10×10.
    static constexpr gpio_num_t led_power = GPIO_NUM_0; ///< High: both strips have power.
    /// The piezo BZ1, through an N-MOSFET from 5 V, which `led_power` does not switch. The same pin on v2.0 and v2.1.
    static constexpr gpio_num_t buzzer = GPIO_NUM_21;
};

/**
 * The board's buttons, its two LED strips and its buzzer, and the serial console. A press is the event of its button's
 * name, as is `in <name>` on the console; `reading(<name>)` is 1 while it is held. Each render sets the LEDs of both
 * strips (`decode_screen`), plays its sound once until the sound changes, and is printed as `TET OUTPUT <ms> <output>`
 * when it changes. A hard error turns the status strip red and the 10×10 dark, sounds `hard_error_tones`, and prints
 * `TET ERROR <Name>`. `blink` flashes both strips white for 5 s and sounds `locate_tones`.
 */
class LogicHardware {
  public:
    using Events = PressList<std::make_index_sequence<buttons.size()>>::type;
    using State = std::optional<std::string>;

    LogicHardware() : m_display(Pins::display, 100, true), m_status(Pins::status, 5, false), m_buzzer(Pins::buzzer) {
        gpio_config_t inputs{};

        for (const auto pin : Pins::buttons)
            inputs.pin_bit_mask |= 1ULL << pin;

        inputs.mode = GPIO_MODE_INPUT;
        inputs.pull_up_en = GPIO_PULLUP_ENABLE;
        ESP_ERROR_CHECK(gpio_config(&inputs));

        gpio_config_t power{};
        power.pin_bit_mask = 1ULL << Pins::led_power;
        power.mode = GPIO_MODE_OUTPUT;
        ESP_ERROR_CHECK(gpio_config(&power));
        ESP_ERROR_CHECK(gpio_set_level(Pins::led_power, 1));
    }

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        m_handlers[index_of(Event::name)] = [handler = std::move(handler)] { handler(Event{}); };
    }

    /// Posts the press of the button named `name`; false if the board has none of that name.
    bool post(std::string_view name) {
        const auto index = index_of(name);

        if (index == buttons.size() || !m_handlers[index])
            return false;

        m_handlers[index]();
        return true;
    }

    /// Every pass of the main loop, some 20 ms apart, which is enough to ignore a button's bounce.
    void poll(std::uint64_t now_ms) {
        for (std::size_t i = 0; i < buttons.size(); ++i) {
            const bool held = gpio_get_level(Pins::buttons[i]) == 0;

            if (held == m_held[i])
                continue;

            m_held[i] = held;
            ++m_version;

            if (held && m_handlers[i])
                m_handlers[i]();
        }

        show(now_ms);
    }

    void apply(const State& state) {
        const auto output = state.value_or("null");

        if (!m_error && output == m_shown)
            return;

        m_error.reset();
        m_shown = output;
        m_screen = decode_screen(state ? std::optional<std::string_view>(*state) : std::nullopt).value_or(Screen{});

        // As the rg_box: a sound plays once, until its cue, tones or id change; a render without one rearms it.
        if (m_screen._sound != m_last_sound && !m_screen._sound.empty())
            m_buzzer.play(sound_tones(m_screen._sound));

        m_last_sound = m_screen._sound;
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
        m_screen = Screen{};
        m_screen._status.fill(Colour{._red = 255});
        m_buzzer.play(hard_error_tones);
        m_last_sound = {};
        printf("TET ERROR %s\n", std::string(bricks::tet::name(error)).c_str());
        fflush(stdout);
    }

    void blink(std::uint64_t now_ms) {
        m_blink_until_ms = now_ms + s_blink_ms;
        m_buzzer.play(locate_tones);
    }

    /// The board has no card reader.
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
    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_phase_ms = 250;
    /// Unchanged colours are sent again this often, should the radio have disturbed a frame.
    static constexpr std::uint64_t s_refresh_ms = 1000;

    Strip m_display;
    Strip m_status;
    Buzzer m_buzzer;
    Sound m_last_sound;
    std::array<std::function<void()>, buttons.size()> m_handlers;
    std::array<bool, buttons.size()> m_held{};
    std::uint32_t m_version = 0;
    std::string m_shown = "?";
    std::optional<bricks::tet::Error> m_error;
    Screen m_screen;
    std::optional<Screen> m_sent;
    std::uint64_t m_sent_ms = 0;
    std::uint64_t m_blink_until_ms = 0;

    static constexpr std::size_t index_of(std::string_view name) {
        std::size_t i = 0;

        while (i < buttons.size() && buttons[i] != name)
            ++i;

        return i;
    }

    void show(std::uint64_t now_ms) {
        constexpr Colour white{._red = 255, ._green = 255, ._blue = 255};
        Screen screen; // The strips only: copying the sound every pass would allocate.
        screen._status = m_screen._status;
        screen._display = m_screen._display;

        if (now_ms < m_blink_until_ms) {
            const bool lit = now_ms / s_phase_ms % 2 == 0;
            screen._status.fill(lit ? white : Colour{});
            screen._display.fill(lit ? white : Colour{});
        }

        if (screen == m_sent && now_ms < m_sent_ms + s_refresh_ms)
            return;

        m_sent = screen;
        m_sent_ms = now_ms;
        m_status.show(screen._status);
        m_display.show(screen._display);
    }
};

} // namespace bricks::tet::logic2
