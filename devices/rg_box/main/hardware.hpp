#pragma once

#include "display.hpp"
#include "audio.hpp"
#include "card_reader.hpp"
#include "settings.hpp"
#include "bricks/tet/hardware.hpp"
#include <cstdio>
#include <functional>
#include <string_view>
#include <tuple>

namespace bricks::tet::rg_box {

struct Tap {
    static constexpr std::string_view name = "tap";
};

struct Light {
    static constexpr std::string_view name = "light";
};

/**
 * Display, touch and the diagnostic serial console as the box hardware. `in <event>` posts a named event; each render tick's result is printed
 * as `TET OUTPUT <ms> <output>` when it changes, and a hard error as `TET ERROR <Name>` when it starts or changes,
 * instead of the output. Card presence and DAC playback are physical readings;
 * the original project supplies no battery ADC or physical button driver.
 */
struct Primary { static constexpr std::string_view name = "primary"; };
struct Secondary { static constexpr std::string_view name = "secondary"; };
struct Back { static constexpr std::string_view name = "back"; };
struct Tick { static constexpr std::string_view name = "tick"; };

class BoxHardware {
  public:
    using Events = bricks::utility::type_list::type<Tap, Light, Primary, Secondary, Back, Tick>;
    using State = std::optional<std::string>;

    BoxHardware() {
        m_identifier = Settings::load_identifier();
        m_display.init();
        m_display.identifier(m_identifier);

        m_cards.init();
        m_audio.init();
    }

    void poll() {
        m_display.service();
        if (const auto value = m_display.take_identifier()) {
            try {
                set_identifier(*value);
                m_display.settings_saved(m_identifier);
            } catch (const std::exception& error) {
                m_display.settings_error(error.what());
            }
        }
        if (const auto input = m_display.next()) {
            m_audio.play("beep");
            post(*input);
        }
        const auto now = now_ms();
        if (now >= m_next_tick) {
            m_next_tick = now + 1000;
            post("tick");
        }
    }

    const std::string& identifier() const { return m_identifier; }

    /// Whether a finger is on the screen now.
    bool touched() { return m_display.touched(); }
    void set_identifier(const std::string& value) {
        Settings::store_identifier(value);
        m_identifier = value;
        m_display.identifier(value);
    }

    void update_shell(ShellState state, std::uint64_t now) { m_display.update_shell(std::move(state), now); }

    /// The card on the reader, if any, is visited again.
    void card_again() { m_cards.again(); }

    template <class Visit> void poll_cards(Visit&& visit) {
        // Snapshot: render callbacks during a visit may replace the visible screen.
        const auto plan = m_display.settings_open() ? CardPlan{} : m_display.screen().card;
        const auto outcome = m_cards.poll(plan, [&](auto& card, const std::string& input) {
            const auto result = visit(card, input);
            m_display.service(); // Touches queue only; do not dispatch them inside a card workflow.
            return result;
        });
        // What a finished visit did, a delivery, a crash or a refusal, is the game's: its renderer asks for the cue
        // once the visit is done (docs/screens.md). A workflow the card left mid-way is the firmware's to cue.
        if (outcome && !plan.empty() && outcome->stopped)
            m_audio.play("drop");
        if (m_audio.failed())
            throw std::runtime_error("DAC audio playback failed");
        const bool present = m_cards.present();
        const bool playing = m_audio.busy();
        if (present != m_card_present || playing != m_audio_playing) {
            m_card_present = present;
            m_audio_playing = playing;
            ++m_version;
        }
    }

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        std::get<std::function<void(const Event&)>>(m_handlers) = std::move(handler);
    }

    /// Posts the event named `name`; false if the console has none of that name.
    bool post(std::string_view name) {
        return post<Tap>(name) || post<Light>(name) || post<Primary>(name) || post<Secondary>(name) || post<Back>(name) || post<Tick>(name);
    }

    void apply(const State& state) {
        const auto output = state.value_or("null");

        if (!m_error && m_applied && state == m_shown)
            return;

        m_display.apply(state);
        const auto& sound = m_display.screen().sound;
        if (sound != m_last_sound && !sound.cue.empty())
            m_audio.play(sound.cue);
        m_last_sound = sound;
        m_error.reset();
        m_shown = state;
        m_applied = true;
        printf("TET OUTPUT %llu %s\n", now_ms(), output.c_str());
        fflush(stdout);
    }

    std::optional<bricks::tet::GuestType> guest() const {
        return m_cards.present() ? std::optional(bricks::tet::GuestType::Card) : std::nullopt;
    }

    // No synthetic battery or GPIO button readings: the original box has neither driver.
    bool set(std::string_view, std::int32_t) { return false; }

    std::optional<std::int32_t> reading(std::string_view name) const {
        if (name == "card") return m_cards.present();
        if (name == "audio") return m_audio.busy();
        return std::nullopt;
    }

    std::uint32_t physical_version() const {
        return m_version;
    }

    /// A warning beside the game, such as a setup that is not the root's; empty when it is over.
    void warning(std::string_view text) {
        printf("TET WARNING %.*s\n", static_cast<int>(text.size()), text.data());
        fflush(stdout);
    }

    void error(bricks::tet::Error error) {
        if (m_error == error)
            return;

        m_error = error;
        m_display.show({.title = "Game stopped", .body = std::string(bricks::tet::name(error)), .card = {}, .status = m_display.screen().status});
        m_audio.play("error");
        m_last_sound = {};
        printf("TET ERROR %s\n", std::string(bricks::tet::name(error)).c_str());
        fflush(stdout);
    }

  private:
    static std::uint64_t now_ms() { return static_cast<std::uint64_t>(esp_timer_get_time() / 1000); }

    std::tuple<std::function<void(const Tap&)>, std::function<void(const Light&)>, std::function<void(const Primary&)>,
               std::function<void(const Secondary&)>, std::function<void(const Back&)>,
               std::function<void(const Tick&)>> m_handlers;
    Display m_display;
    std::string m_identifier;
    std::uint64_t m_next_tick = 0;
    State m_shown;
    bool m_applied = false;
    std::optional<bricks::tet::Error> m_error;
    Audio m_audio;
    CardReader m_cards;
    Sound m_last_sound;
    bool m_card_present = false;
    bool m_audio_playing = false;
    std::uint32_t m_version = 0;

    template <typename Event>
    bool post(std::string_view name) {
        const auto& handler = std::get<std::function<void(const Event&)>>(m_handlers);

        if (name != Event::name || !handler)
            return false;

        handler(Event{});
        return true;
    }
};

static_assert(bricks::tet::Hardware<BoxHardware>);

} // namespace bricks::tet::rg_box
