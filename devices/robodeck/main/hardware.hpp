#pragma once

#include "../../common/blink_leds.hpp"
#include "../inputs.hpp"
#include "../screen.hpp"
#include "panel.hpp"

#include "bricks/tet/render_api.hpp"

#include "bricks/buttons/idf.hpp"
#include "bricks/tet/hardware.hpp"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace bricks::tet::robodeck {

/// Saturn v1.1.0 (RoboticsBrno/Saturn: saturn.kicad_pcb; HARDWARE.md).
struct Pins {
    /// Each button to ground when pressed. BOOT has a 10k pull-up on the board, the D-pad module a 10k pull-up each
    /// (RB00-pmod-gadgets pmod/DPad).
    static constexpr gpio_num_t boot = GPIO_NUM_0;
    /// In the order of `dpad_buttons` (inputs.hpp). The D-pad sits in PMOD 2, as on the tested deck: its pins 1 to 4 are
    /// GPIO 2, 10, 42, 40, none of them a strapping pin. Which of its switches is which direction is the pin order of
    /// RoboCamp 2026's lesson 4.5, unchecked on a module.
    static constexpr std::array<gpio_num_t, dpad_size> dpad{GPIO_NUM_2, GPIO_NUM_10, GPIO_NUM_42, GPIO_NUM_40};
    /// The board's own WS2812B (SaturnPins.ILED).
    static constexpr gpio_num_t led = GPIO_NUM_48;
};

/**
 * The deck's buttons, its 64×64 panel and its RGB LED, and the serial console. A press of BOOT is `boot`, and
 * `reading("boot")` 1 while it is held. The D-pad, unless configured away (Kconfig.projbuild), is a bricks
 * `buttons::Group<4>`, whose gestures and chord are the events of `event_names` (inputs.hpp), and `reading(<button>)` 0
 * released, 1 pressed and 2 held past half a second; a button held as the deck starts makes nothing until it is let go.
 * `in <event> [<buttons>]` on the console posts any event, the chord with its mask in hex. Its render API (`bind`) sets
 * the panel's pixels in the game's `Picture`, and prints `text(s)` as `TET OUTPUT <ms> <text>` when it changes. A hard
 * error darkens the panel but for a red frame, and prints `TET ERROR <Name>`; the game's picture is back once it is over. `blink` flashes a white frame on the panel, and the RGB LED, for 5 s. On
 * the root, the panel's top row is blue over the game's picture and the RGB LED glows dim blue; `confirm` flashes a blue
 * frame and the LED for 2 s as it becomes the root (docs/devices.md#one-of-them-is-the-root).
 */
class RoboDeckHardware {
  public:
    using Events = Inputs;

    RoboDeckHardware() : m_panel(flipped), m_led(Pins::led), m_dpad(dpad_held(), now_ms()) {
        gpio_config_t boot{};
        boot.pin_bit_mask = 1ULL << Pins::boot;
        boot.mode = GPIO_MODE_INPUT;
        boot.pull_up_en = GPIO_PULLUP_ENABLE;
        ESP_ERROR_CHECK(gpio_config(&boot));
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

    /// Posts the event named `name`, the chord with the mask `buttons`; false if the deck has none of that name, or the
    /// mask is no chord of the D-pad.
    bool post(std::string_view name, std::uint32_t buttons = 0) {
        const auto index = event_of(name);

        if (index == event_count || !m_handlers[index] ||
            (index == chord_event && (buttons > DPad::all || std::popcount(buttons) < 2)))
            return false;

        m_handlers[index](static_cast<bricks::buttons::Mask>(buttons));
        return true;
    }

    /// Every pass of the main loop, some 20 ms apart, which is enough to ignore BOOT's bounce: BOOT, then the D-pad's
    /// gestures since the last.
    void poll(std::uint64_t now_ms) {
        const bool boot = gpio_get_level(Pins::boot) == 0;

        if (boot != m_boot) {
            m_boot = boot;
            ++m_version;

            if (boot && m_handlers[boot_event])
                m_handlers[boot_event](0);
        }

        Sender sender{*this};
        m_dpad.tick(now_ms, dpad_held(), sender);
        const auto statuses = m_dpad.status();

        if (statuses != m_statuses) {
            m_statuses = statuses;
            ++m_version;
        }

        m_led.poll(now_ms);
        show(now_ms);
    }

    /// The RoboDeck's render API, written out by hand (docs/screens.md#the-robodeck).
    void bind(RenderApi& api) {
        api.method("text", [this](std::string text) { show_text(text); });
        api.group("panel")
            .method("set", [this](double x, double y, double colour) { m_picture.set(x, y, colour); })
            .method("rect", [this](double x, double y, double w, double h, double colour) {
                m_picture.rect(x, y, w, h, colour);
            })
            .method("fill", [this](double colour) { m_picture.fill(colour); });
    }

    /// A run ends or begins: the panel goes black, and the text is none.
    void reset() {
        m_picture.clear();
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

        m_error = error;
        ++m_drawn;

        if (error) {
            printf("TET ERROR %s\n", std::string(bricks::tet::name(*error)).c_str());
            fflush(stdout);
        }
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
        if (name == buttons[0])
            return m_boot;

        for (std::size_t i = 0; i < dpad_size; ++i)
            if (dpad_buttons[i] == name)
                return static_cast<std::int32_t>(m_statuses[i]);

        return std::nullopt;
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
#ifdef CONFIG_TET_ROBODECK_DPAD
    bricks::buttons::GpioGroup<dpad_size> m_dpad_pins{Pins::dpad};
#endif
    DPad m_dpad;
    bricks::buttons::Statuses m_statuses{bricks::buttons::Statuses(dpad_size)};
    bool m_boot = false;
    /// By the event's index; the chord's is given its mask.
    std::array<std::function<void(bricks::buttons::Mask)>, event_count> m_handlers;
    std::uint32_t m_version = 0;
    std::string m_shown = "?"; ///< The text last printed.
    std::optional<bricks::tet::Error> m_error;
    Picture m_picture; ///< What the game set.
    /// Counts changes of `m_error`, so that a picture is compared, with the game's version, without keeping a copy.
    std::uint32_t m_drawn = 0;
    std::optional<std::tuple<std::uint32_t, std::uint32_t, std::optional<Colour>, bool>> m_sent;
    std::uint64_t m_sent_ms = 0;
    std::uint64_t m_blink_until_ms = 0;
    std::uint64_t m_confirm_until_ms = 0;
    bool m_root = false;

    /// A receiver of the D-pad's events, each its event of the game.
    struct Sender {
        RoboDeckHardware& _hardware;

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

    /// Whether each D-pad button is held now; none without the D-pad.
    std::array<bool, dpad_size> dpad_held() const {
#ifdef CONFIG_TET_ROBODECK_DPAD
        return m_dpad_pins.held();
#else
        return {};
#endif
    }

    static constexpr std::size_t event_of(std::string_view name) {
        std::size_t i = 0;

        while (i < event_count && event_names[i].view() != name)
            ++i;

        return i;
    }

    void show_text(const std::string& text) {
        if (text == m_shown)
            return;

        m_shown = text;
        printf("TET OUTPUT %llu %s\n", static_cast<unsigned long long>(esp_timer_get_time() / 1000), text.c_str());
        fflush(stdout);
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
        const auto picture = std::tuple(m_drawn, m_picture.version(), frame, root_row);

        if (picture == m_sent && now_ms < m_sent_ms + s_refresh_ms)
            return;

        constexpr auto last = Screen::side - 1;

        for (std::size_t y = 0; y < Screen::side; ++y)
            for (std::size_t x = 0; x < Screen::side; ++x) {
                const bool edge = x == 0 || y == 0 || x == last || y == last;
                m_panel.set(x, y, frame && edge      ? *frame
                                  : m_error            ? Colour{}
                                  : root_row && y == 0 ? s_blue
                                                       : m_picture.screen().at(x, y));
            }

        m_sent = picture;
        m_sent_ms = now_ms;
        m_panel.send();
    }
};

} // namespace bricks::tet::robodeck
