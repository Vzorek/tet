#pragma once

#include "display.hpp"
#include "audio.hpp"
#include "card_reader.hpp"
#include "settings.hpp"
#include "../../common/marker_console.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/render_api.hpp"
#include <algorithm>
#include <utility>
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
 * Display, touch and the diagnostic serial console as the box hardware. `in <event>` posts a named event. Its render
 * API (`bind`) sets the game's screen (`Picture`) and plays the box's own sounds; `text(s)` is the screen's body, also
 * printed as `TET OUTPUT <ms> <text>` when it changes. A hard error shows "Game stopped" over the game's screen, and is
 * printed as `TET ERROR <Name>` when it starts or changes; the game's screen is back once it is over. Card presence and
 * DAC playback are physical readings; the original project supplies no battery ADC or physical button driver.
 */
struct Primary { static constexpr std::string_view name = "primary"; };
struct Secondary { static constexpr std::string_view name = "secondary"; };
struct Back { static constexpr std::string_view name = "back"; };
struct Tick { static constexpr std::string_view name = "tick"; };

class BoxHardware {
  public:
    using Events = bricks::utility::type_list::type<Tap, Light, Primary, Secondary, Back, Tick>;

    BoxHardware() {
        m_identifier = Settings::load_identifier();
        m_marker = marker_console::load();
        m_display.init();
        m_display.settings(entered());

        m_cards.init();
        m_audio.init();
    }

    void poll() {
        flush();
        m_display.service();
        // The screen sets the name, the colour and the marking together; an empty colour or marking is 0, the default.
        if (const auto value = m_display.take_settings()) {
            try {
                const auto marker = marker_console::parse(value->colour.empty() ? "0" : value->colour,
                                                          value->marking.empty() ? "0" : value->marking);
                set_identifier(value->identifier);
                marker_console::store(marker);
                m_marker = marker;
                m_display.settings_saved(entered());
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
    /// Its own colour and marking, as the screen or the console (`marker`) last set them.
    const bricks::tet::Marker& marker() const { return m_marker; }
    void reload_marker() {
        m_marker = marker_console::load();
        m_display.settings(entered());
    }

    /// Whether a finger is on the screen now.
    bool touched() { return m_display.touched(); }
    void set_identifier(const std::string& value) {
        Settings::store_identifier(value);
        m_identifier = value;
        m_display.settings(entered());
    }

    void update_shell(ShellState state, std::uint64_t now) { m_display.update_shell(std::move(state), now); }

    /// The card on the reader, if any, is visited again.
    void card_again() { m_cards.again(); }

    template <class Visit> void poll_cards(Visit&& visit) {
        flush();
        // A card on the reader is always a visit, a popup or not, except while the device's settings are open and
        // while a hard error stops the game: then its presence is only noted.
        const bool enabled = !m_display.settings_open() && !m_error;
        const auto stopped = m_cards.poll(enabled, [&](auto& card) {
            const auto result = visit(card);
            m_display.service(); // Touches queue only; do not dispatch them inside a visit.
            return result;
        });
        // What a finished visit did, a delivery, a crash or a refusal, is the game's: its render shows it once the
        // visit is done (docs/screens.md). A visit the card left mid-way is the firmware's to cue.
        if (stopped && *stopped)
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

    /// The RG box's render API, written out by hand (docs/screens.md#the-rg-box).
    void bind(bricks::tet::RenderApi& api) {
        api.method("text", [this](std::string text) {
            print(text);
            change([&] { m_picture.body(std::move(text)); });
        });
        api.method("playSound", [this](std::string name) {
            if (!m_error && std::ranges::find(cues, name) != cues.end())
                m_audio.play(name);
        });
        api.group("screen")
            .method("title", [this](std::string text) { change([&] { m_picture.title(std::move(text)); }); })
            .method("body", [this](std::string text) { change([&] { m_picture.body(std::move(text)); }); })
            .method("button", [this](std::string slot, std::string label, double enabled) {
                change([&] { m_picture.button(slot, std::move(label), enabled); });
            })
            .method("popup", [this](std::string title, std::string body) {
                change([&] { m_picture.popup(std::move(title), std::move(body)); });
            })
            .method("popupButton", [this](std::string slot, std::string label, double enabled) {
                change([&] { m_picture.popup_button(slot, std::move(label), enabled); });
            })
            .method("closePopup", [this] { change([&] { m_picture.close_popup(); }); })
            .method("status", [this](std::string label, double seconds) {
                change([&] { m_picture.status(std::move(label), seconds); });
            })
            .method("clear", [this] { change([&] { m_picture.clear(); }); });
    }

    /// A run ends or begins: the box waits for a game.
    void reset() {
        change([&] { m_picture.reset(); });
        print("null");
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

    void error(std::optional<bricks::tet::Error> error) {
        if (m_error == error)
            return;

        const bool began = !m_error;
        m_error = error;

        if (!error) {
            m_dirty = true;
            flush();
            return;
        }

        m_display.show({.title = "Game stopped", .body = std::string(bricks::tet::name(*error)), .status = m_picture.screen().status});

        if (began)
            m_audio.play("error");

        printf("TET ERROR %s\n", std::string(bricks::tet::name(*error)).c_str());
        fflush(stdout);
    }

  private:
    static std::uint64_t now_ms() { return static_cast<std::uint64_t>(esp_timer_get_time() / 1000); }

    /// What the settings screen shows: the name, the colour and the marking kept.
    UserInterface::Entered entered() const {
        return {.identifier = m_identifier, .colour = std::to_string(m_marker.colour), .marking = std::to_string(m_marker.marking)};
    }

    std::tuple<std::function<void(const Tap&)>, std::function<void(const Light&)>, std::function<void(const Primary&)>,
               std::function<void(const Secondary&)>, std::function<void(const Back&)>,
               std::function<void(const Tick&)>> m_handlers;
    Display m_display;
    std::string m_identifier;
    bricks::tet::Marker m_marker{};
    std::uint64_t m_next_tick = 0;
    Picture m_picture;         ///< What the game set.
    bool m_dirty = false;      ///< It changed since it was last shown.
    std::string m_shown = "?"; ///< The text last printed.
    std::optional<bricks::tet::Error> m_error;
    Audio m_audio;
    CardReader m_cards;
    bool m_card_present = false;
    bool m_audio_playing = false;
    std::uint32_t m_version = 0;

    /// Changes the game's screen, shown at the next `flush`: a render's calls draw once.
    template <class Change> void change(Change&& apply) {
        apply();
        m_dirty = true;
    }

    /// Shows what the game changed, unless a hard error covers it.
    void flush() {
        if (std::exchange(m_dirty, false) && !m_error)
            m_display.show(m_picture.screen());
    }

    void print(const std::string& text) {
        if (text == m_shown)
            return;

        m_shown = text;
        printf("TET OUTPUT %llu %s\n", now_ms(), text.c_str());
        fflush(stdout);
    }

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
