#pragma once

#include "../inputs.hpp"
#include "../screen.hpp"
#include "buzzer.hpp"
#include "pins.hpp"
#include "strip.hpp"

#include "bricks/buttons/idf.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/render_api.hpp"
#include "driver/gpio.h"
#include "esp_timer.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace bricks::tet::logic {

/**
 * The board's buttons, its two LED strips and its buzzer, and the serial console. Each cross is a bricks
 * `buttons::Group<5>`, whose gestures are the events of `event_names` (inputs.hpp), as is `in <event> [<buttons>]` on
 * the console, a chord with its mask in hex;
 * `reading(<button>)` is 0 released, 1 pressed and 2 held past half a second. A button held as the board starts makes
 * nothing until it is let go. Its render API (`bind`) sets the LEDs of both strips and the buzzer's held tone in the
 * game's `Picture`, plays a cue at `playSound`, and prints `text(s)` as `TET OUTPUT <ms> <text>` when it changes. A hard
 * error turns the status strip red and the 10×10 dark over the game's picture, sounds `hard_error_tones`, and prints
 * `TET ERROR <Name>`; the game's picture is back once it is over. `blink` flashes both strips white for 5 s and sounds `locate_tones`. On the root, the status
 * strip is blue in place of the game's, but for a hard error; `confirm` flashes both strips blue for 2 s as it becomes the
 * root (docs/devices.md#one-of-them-is-the-root).
 */
class LogicHardware {
  public:
    using Events = Inputs;

    LogicHardware()
        : m_display(Pins::display, 100, true), m_status(Pins::status, 5, false), m_buzzer(Pins::buzzer),
          m_pins{bricks::buttons::GpioGroup<cross_size>(cross_pins(0)),
                 bricks::buttons::GpioGroup<cross_size>(cross_pins(1))},
          m_crosses{Cross(m_pins[0].held(), now_ms(), 0), Cross(m_pins[1].held(), now_ms(), 1)} {
        gpio_config_t power{};
        power.pin_bit_mask = 1ULL << Pins::led_power;
        power.mode = GPIO_MODE_OUTPUT;
        ESP_ERROR_CHECK(gpio_config(&power));
        ESP_ERROR_CHECK(gpio_set_level(Pins::led_power, 1));
    }

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        m_handlers[event_of(Event::name)] = [handler = std::move(handler)](bricks::buttons::Mask buttons) {
            if constexpr (ParameterizedEvent<Event>)
                handler(Event{._buttons = buttons});
            else
                handler(Event{});
        };
    }

    /**
     * Posts the event named `name`, a chord with the mask `buttons`; false if the board has none of that name, or
     * the mask is no chord of a cross.
     */
    bool post(std::string_view name, std::uint32_t buttons = 0) {
        const auto index = event_of(name);

        if (index == event_count || !m_handlers[index] ||
            (is_chord(index) && (buttons > Cross::all || std::popcount(buttons) < 2)))
            return false;

        m_handlers[index](static_cast<bricks::buttons::Mask>(buttons));
        return true;
    }

    /// Every pass of the main loop, some 20 ms apart: the crosses' gestures since the last, then the strips.
    void poll(std::uint64_t now_ms) {
        Sender sender{*this};

        for (std::size_t cross = 0; cross < crosses.size(); ++cross) {
            m_crosses[cross].tick(now_ms, m_pins[cross].held(), sender);
            const auto statuses = m_crosses[cross].status();

            if (statuses != m_statuses[cross]) {
                m_statuses[cross] = statuses;
                ++m_version;
            }
        }

        show(now_ms);
    }

    /// Both Logic boards' render API, written out by hand (docs/screens.md#the-logic-boards).
    void bind(RenderApi& api) {
        api.method("text", [this](std::string text) { show_text(text); });
        api.method("playSound", [this](std::string name) {
            if (const auto tones = cue_tones(name); !tones.empty() && !m_error)
                m_buzzer.play(tones);
        });
        api.group("display")
            .method("set", [this](double x, double y, double colour) { m_picture.set_display(x, y, colour); })
            .method("fill", [this](double colour) { m_picture.fill_display(colour); });
        api.group("status")
            .method("set", [this](double index, double colour) { m_picture.set_status(index, colour); })
            .method("fill", [this](double colour) { m_picture.fill_status(colour); });
        api.group("buzzer").method("setTone", [this](double hz, double volume) {
            m_picture.set_tone(hz, volume);
            hold();
        });
    }

    /// A run ends or begins: both strips go dark, the held tone stops, and the text is none.
    void reset() {
        m_picture = Picture{};
        hold();
        show_text("null");
    }

    /// A warning beside the game, such as a setup that is not the root's, on the console; empty when it is over.
    void warning(std::string_view text) {
        printf("TET WARNING %.*s\n", static_cast<int>(text.size()), text.data());
        fflush(stdout);
    }

    void error(std::optional<bricks::tet::Error> error) {
        if (m_error == error)
            return;

        const bool began = !m_error;
        m_error = error;
        hold();

        if (!error)
            return;

        if (began)
            m_buzzer.play(hard_error_tones);

        printf("TET ERROR %s\n", std::string(bricks::tet::name(*error)).c_str());
        fflush(stdout);
    }

    void blink(std::uint64_t now_ms) {
        m_blink_until_ms = now_ms + s_blink_ms;
        m_buzzer.play(locate_tones);
    }

    /// Whether the board is the root, shown until it changes.
    void root(bool is_root) {
        m_root = is_root;
    }

    /// The board has just become the root.
    void confirm(std::uint64_t now_ms) {
        m_confirm_until_ms = now_ms + s_confirm_ms;
    }

    /// The board has no card reader.
    std::optional<bricks::tet::GuestType> guest() const {
        return std::nullopt;
    }

    std::optional<std::int32_t> reading(std::string_view name) const {
        std::size_t index = 0;

        while (index < buttons.size() && buttons[index] != name)
            ++index;

        if (index == buttons.size())
            return std::nullopt;

        return static_cast<std::int32_t>(m_statuses[index / cross_size][index % cross_size]);
    }

    std::uint32_t physical_version() const {
        return m_version;
    }

    /// Both middle buttons, `left_enter` and `right_enter`, held, debounced, also since switching on: they make the
    /// board the root.
    bool enters_held() const {
        return m_crosses[0].held()[cross_size - 1] && m_crosses[1].held()[cross_size - 1];
    }

  private:
    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_confirm_ms = 2000;
    static constexpr std::uint64_t s_phase_ms = 250;
    /// Unchanged colours are sent again this often, should the radio have disturbed a frame.
    static constexpr std::uint64_t s_refresh_ms = 1000;

    Strip m_display;
    Strip m_status;
    Buzzer m_buzzer;
    std::array<bricks::buttons::GpioGroup<cross_size>, 2> m_pins;
    std::array<Cross, 2> m_crosses;
    std::array<bricks::buttons::Statuses, 2> m_statuses{bricks::buttons::Statuses(cross_size),
                                                       bricks::buttons::Statuses(cross_size)};
    std::array<std::function<void(bricks::buttons::Mask)>, event_count> m_handlers;
    std::uint32_t m_version = 0;
    std::string m_shown = "?"; ///< The text last printed.
    std::optional<bricks::tet::Error> m_error;
    Picture m_picture; ///< What the game set.
    std::optional<std::pair<std::array<Colour, 5>, std::array<Colour, Picture::side * Picture::side>>> m_sent;
    std::uint64_t m_sent_ms = 0;
    std::uint64_t m_blink_until_ms = 0;
    std::uint64_t m_confirm_until_ms = 0;
    bool m_root = false;

    /// A receiver of the crosses' events, each its event of the game.
    struct Sender {
        LogicHardware& _hardware;

        template <typename Event>
        void send(const Event& event) {
            if (const auto& handler = _hardware.m_handlers[event_index(event)]) {
                if constexpr (std::is_same_v<Event, bricks::buttons::ChordClicked>)
                    handler(event._buttons);
                else
                    handler(0);
            }
        }
    };

    static std::uint64_t now_ms() {
        return static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
    }

    static std::array<gpio_num_t, cross_size> cross_pins(std::size_t cross) {
        std::array<gpio_num_t, cross_size> pins{};

        for (std::size_t i = 0; i < cross_size; ++i)
            pins[i] = Pins::buttons[cross * cross_size + i];

        return pins;
    }

    static constexpr std::size_t event_of(std::string_view name) {
        std::size_t i = 0;

        while (i < event_count && event_names[i].view() != name)
            ++i;

        return i;
    }

    /// The game's held tone, silent while a hard error lasts.
    void hold() {
        m_buzzer.hold(m_error ? 0 : m_picture._hz, m_picture._volume);
    }

    void show_text(const std::string& text) {
        if (text == m_shown)
            return;

        m_shown = text;
        printf("TET OUTPUT %llu %s\n", static_cast<unsigned long long>(esp_timer_get_time() / 1000), text.c_str());
        fflush(stdout);
    }

    void show(std::uint64_t now_ms) {
        constexpr Colour white{._red = 255, ._green = 255, ._blue = 255};
        constexpr Colour blue{._blue = 255};
        constexpr Colour red{._red = 255};
        Picture screen; // The game's strips, under the board's own indications.
        screen._status = m_picture._status;
        screen._display = m_picture._display;

        if (m_error) {
            screen._status.fill(red);
            screen._display.fill(Colour{});
        } else if (m_root)
            screen._status.fill(blue);

        if (now_ms < m_confirm_until_ms) {
            const bool lit = now_ms / s_phase_ms % 2 == 0;
            screen._status.fill(lit ? blue : Colour{});
            screen._display.fill(lit ? blue : Colour{});
        }

        if (now_ms < m_blink_until_ms) {
            const bool lit = now_ms / s_phase_ms % 2 == 0;
            screen._status.fill(lit ? white : Colour{});
            screen._display.fill(lit ? white : Colour{});
        }

        const auto strips = std::pair(screen._status, screen._display);

        if (strips == m_sent && now_ms < m_sent_ms + s_refresh_ms)
            return;

        m_sent = strips;
        m_sent_ms = now_ms;
        m_status.show(screen._status);
        m_display.show(screen._display);
    }
};

} // namespace bricks::tet::logic
