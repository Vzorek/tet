#pragma once

#include "bricks/tet/node.hpp"
#include "bricks/tet/render_api.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// A `Hardware` for host tests and Schwi: it posts named events on request, holds the physical readings a test sets (0
// until set), and records what each render told its API. See docs/porting.md.
namespace bricks::tet::test {

/// Generic host hardware's buttons, by the names the test packages' `generic` device adapters know.
struct Discover {
    static constexpr std::string_view name = "discover";
};

struct Pick {
    static constexpr std::string_view name = "pick";
};

struct Score {
    static constexpr std::string_view name = "score";
};

struct Claim {
    static constexpr std::string_view name = "claim";
};

/// A chord of buttons pressed together: a hardware event with a parameter, the mask of its buttons (docs/screens.md).
struct Chord {
    static constexpr std::string_view name = "chord";

    std::uint32_t _buttons = 0;

    std::array<EventParameter, 1> parameters() const {
        return {EventParameter{._name = "buttons", ._value = _buttons}};
    }
};

/// The same kind of hardware event under another name, whose handler passes nothing on.
struct Strum {
    static constexpr std::string_view name = "strum";

    std::uint32_t _buttons = 0;

    std::array<EventParameter, 1> parameters() const {
        return {EventParameter{._name = "buttons", ._value = _buttons}};
    }
};

/**
 * The fake board of host tests and the simulator: it binds every device type's render API (docs/screens.md), keeps the
 * text the render set (`text`) as `_shown`, and records every other call it was told, as `group.method(arguments)`.
 * A call out of range, which a board ignores, it ignores too, and keeps as a warning (`_render_warnings`). It keeps
 * what the lights show (`_lit`), as a player near the board sees them.
 */
template <typename... Posted>
class RecordingHardware {
  public:
    using Events = utility::type_list::type<Posted...>;
    using State = std::optional<std::string>;

    /// The most calls `_told` keeps, the newest last: a simulation runs for hours.
    static constexpr std::size_t told_limit = 256;

    State _shown;                      ///< The text the render set, nothing before the first in this run.
    std::optional<Error> _error;       ///< The hard error shown, until it is over.
    std::vector<State> _states;        ///< Every text the render set that differed from the one before.
    std::vector<Error> _errors;        ///< Every hard error indicated that differed from the tick before.
    std::vector<std::string> _told;    ///< Every other call of the render API, as `group.method(arguments)`.
    std::size_t _resets = 0;           ///< Runs whose picture was dropped (`reset`).
    std::string _warning;              ///< The warning shown beside the game; empty: none.
    /// The render's calls out of range, each once, the first `told_limit`: the board ignores them, and Studio's
    /// simulator and `tet test` report them as warnings (docs/screens.md#what-a-device-can-do).
    std::vector<std::string> _render_warnings;
    /// What the board's lights show, as the render last set them, by the group (`leds`, `status`, `display`), each
    /// light's colour 0xrrggbb, dark until set: what a player near it sees. Empty before the run's first such call.
    std::map<std::string, std::vector<std::uint32_t>> _lit;
    std::optional<GuestType> _guest;   ///< The guest a test puts on the reader.

    template <typename Event>
    void on(std::function<void(const Event&)> handler) {
        std::get<std::function<void(const Event&)>>(m_handlers) = std::move(handler);
    }

    /// The hardware sees `Event` happen, with its parameters if it has any: its handler runs at once.
    template <typename Event>
    void post(const Event& event = {}) {
        if (const auto& handler = std::get<std::function<void(const Event&)>>(m_handlers))
            handler(event);
    }

    /// The device type whose render API `bind` writes out, as its board does; every type's at once, so that an adapter
    /// of any type runs here, for one it does not know, `generic` among them.
    std::string _device_type;

    void bind(RenderApi& api) {
        const auto any = !is_board(_device_type);
        const auto logic = _device_type.starts_with("logic");
        api.method("text", [this](std::string text) { show(std::move(text)); });

        if (any || logic || _device_type == "rg_box")
            api.method("playSound", [this](std::string name) {
                if (known(name, {"accept", "beep", "drop", "error", "points"}, "playSound", "no such sound"))
                    tell("playSound(" + name + ")");
            });

        auto strip = [this](RenderApi group, const std::string& name, int size) {
            group
                .method("set",
                        [this, name, size](double i, double colour) {
                            if (shows(name + ".set", {i, colour}, {i}, size, colour)) {
                                tell(name + ".set", {i, colour});
                                light(name, size, i) = static_cast<std::uint32_t>(colour);
                            }
                        })
                .method("fill", [this, name, size](double colour) {
                    if (shows(name + ".fill", {colour}, {}, 0, colour)) {
                        tell(name + ".fill", {colour});
                        light(name, size, 0);
                        std::ranges::fill(_lit[name], static_cast<std::uint32_t>(colour));
                    }
                });
        };

        if (any || _device_type == "semaphore")
            strip(api.group("leds"), "leds", 12);

        if (any || logic) {
            strip(api.group("status"), "status", 5);
            api.group("display")
                .method("set",
                        [this](double x, double y, double colour) {
                            if (shows("display.set", {x, y, colour}, {x, y}, 10, colour)) {
                                tell("display.set", {x, y, colour});
                                light("display", 100, y * 10 + x) = static_cast<std::uint32_t>(colour);
                            }
                        })
                .method("fill", [this](double colour) {
                    if (shows("display.fill", {colour}, {}, 0, colour)) {
                        tell("display.fill", {colour});
                        light("display", 100, 0);
                        std::ranges::fill(_lit["display"], static_cast<std::uint32_t>(colour));
                    }
                });
            api.group("buzzer").method("setTone", [this](double hz, double volume) { tell("buzzer.setTone", {hz, volume}); });
        }

        if (any || _device_type == "robodeck") {
            api.group("panel")
                .method("set",
                        [this](double x, double y, double colour) {
                            if (shows("panel.set", {x, y, colour}, {x, y}, 64, colour))
                                tell("panel.set", {x, y, colour});
                        })
                .method("rect",
                        [this](double x, double y, double w, double h, double colour) {
                            // The panel cuts a rectangle to its edges; one with nothing left on it is ignored.
                            const auto on = std::max(x, 0.0) < std::min(x + w, 64.0) && std::max(y, 0.0) < std::min(y + h, 64.0);

                            if (!on)
                                warn(call("panel.rect", {x, y, w, h, colour}) + ": off the board, which is 0 to 63");
                            else if (shows("panel.rect", {x, y, w, h, colour}, {}, 0, colour))
                                tell("panel.rect", {x, y, w, h, colour});
                        })
                .method("fill", [this](double colour) {
                    if (shows("panel.fill", {colour}, {}, 0, colour))
                        tell("panel.fill", {colour});
                });
        }

        if (any || _device_type == "rg_box") {
            auto button = [this](const std::string& name) {
                return [this, name](std::string slot, std::string label, double enabled) {
                    if (known(slot, {"primary", "secondary", "back"}, name, "no such button"))
                        tell(name + "(" + slot + "," + label + "," + (enabled == 0 ? "0" : "1") + ")");
                };
            };
            api.group("screen")
                .method("title", [this](std::string text) { tell("screen.title(" + text + ")"); })
                .method("body", [this](std::string text) { tell("screen.body(" + text + ")"); })
                .method("button", button("screen.button"))
                .method("popup", [this](std::string title, std::string body) {
                    tell("screen.popup(" + title + "," + body + ")");
                })
                .method("popupButton", button("screen.popupButton"))
                .method("closePopup", [this] { tell("screen.closePopup()"); })
                .method("status", [this](std::string label, double seconds) {
                    tell("screen.status(" + label +
                         (seconds == seconds ? "," + std::to_string(static_cast<long long>(seconds)) : "") + ")");
                })
                .method("clear", [this] { tell("screen.clear()"); });
        }
    }

    /// No run, or a new one: what the last run set is dropped.
    void reset() {
        ++_resets;
        _shown.reset();
        _told.clear();
        _lit.clear();
    }

    /// The last call of the render API named `call` (`group.method`), as `_told` keeps it; empty if none.
    std::string told(std::string_view call) const {
        for (auto it = _told.rbegin(); it != _told.rend(); ++it)
            if (it->starts_with(call) && it->size() > call.size() && (*it)[call.size()] == '(')
                return *it;

        return {};
    }

    std::optional<GuestType> guest() const {
        return _guest;
    }

    /// A physical reading changes, as a sensor would report it; `update` says so unless `quiet`, as hardware that
    /// failed to timeline event would.
    void set(const std::string& name, std::int32_t value, bool quiet = false) {
        m_readings[name] = value;

        if (!quiet)
            update();
    }

    /// Something a reading reports may have changed.
    void update() {
        ++m_version;
    }

    /// The reading `name`; one never set is at rest, 0, as a real board's released button reads before anyone touches
    /// it, so that a poll can read a button nobody pressed yet.
    std::optional<std::int32_t> reading(std::string_view name) const {
        const auto found = m_readings.find(std::string(name));
        return found == m_readings.end() ? 0 : found->second;
    }

    std::uint32_t physical_version() const {
        return m_version;
    }

    void warning(std::string_view text) {
        _warning = text;
    }

    void error(std::optional<Error> error) {
        if (error && _error != error)
            _errors.push_back(*error);

        _error = error;
    }

  private:
    std::tuple<std::function<void(const Posted&)>...> m_handlers;

    void show(std::string text) {
        if (_states.empty() || _shown != text)
            _states.emplace_back(text);

        _shown = std::move(text);
    }

    void tell(std::string call) {
        if (_told.size() == told_limit)
            _told.erase(_told.begin());

        _told.push_back(std::move(call));
    }

    /// `name(arguments)`, the numbers in decimal, a whole one without a point, those the render left out dropped.
    static std::string call(const std::string& name, std::initializer_list<double> arguments) {
        std::string out = name + "(";
        bool first = true;

        for (const auto argument : arguments) {
            if (argument != argument)
                continue;

            const auto whole = argument > -1e15 && argument < 1e15 &&
                               argument == static_cast<double>(static_cast<long long>(argument));
            char number[32];
            std::snprintf(number, sizeof number, "%g", argument);
            out += (first ? "" : ",") + (whole ? std::to_string(static_cast<long long>(argument)) : std::string(number));
            first = false;
        }

        return out + ")";
    }

    void tell(const std::string& name, std::initializer_list<double> arguments) {
        tell(call(name, arguments));
    }

    /// Whether a board shows the call: each of `coordinates` a whole number from 0 to `size - 1`, and `colour` 0xrrggbb, as
    /// `render_index` and `render_colour` take them; if not, the call is a warning.
    bool shows(const std::string& name, std::initializer_list<double> arguments, std::initializer_list<double> coordinates,
               std::uint32_t size, double colour) {
        // NaN, a coordinate left out, is off the board too.
        const auto on = std::ranges::all_of(coordinates, [size](double at) { return render_index(at, size).has_value(); });

        if (!on)
            warn(call(name, arguments) + ": off the board, which is 0 to " + std::to_string(size - 1));
        else if (!render_colour(colour))
            warn(call(name, arguments) + ": not a colour, 0xrrggbb");

        return on && render_colour(colour);
    }

    /// Whether `value` is one of `names`; if not, the call is a warning.
    bool known(const std::string& value, std::initializer_list<std::string_view> names, const std::string& name,
               std::string_view why) {
        const auto found = std::ranges::find(names, value) != names.end();

        if (!found)
            warn(name + "(" + value + "): " + std::string(why));

        return found;
    }

    /// Light `i` of group `name`, of `size` lights; the group starts dark.
    std::uint32_t& light(const std::string& name, std::uint32_t size, double i) {
        auto& lights = _lit[name];
        lights.resize(size);
        return lights[static_cast<std::size_t>(i)];
    }

    void warn(std::string warning) {
        if (_render_warnings.size() < told_limit && std::ranges::find(_render_warnings, warning) == _render_warnings.end())
            _render_warnings.push_back(std::move(warning));
    }

    /// A board's type, whose API is its own (docs/screens.md#what-a-device-can-do).
    static bool is_board(std::string_view type) {
        return type == "rg_box" || type == "semaphore" || type == "s3-root" || type == "robodeck" ||
               type.starts_with("logic");
    }

    std::map<std::string, std::int32_t> m_readings;
    std::uint32_t m_version = 0;
};

using GenericHardware = RecordingHardware<Discover, Pick, Score, Claim, Chord, Strum>;

/// A node's own hardware, constructed before the node that borrows it.
struct NodeHardware {
    GenericHardware _hardware;
};

/**
 * @brief A `tet::Node` on its own recording hardware: constructed with the arguments of `tet::Node` after the hardware.
 */
template <chronicler::Journal Log = chronicler::Chronicler>
class BasicNode : private NodeHardware, public tet::Node<GenericHardware, Log> {
  public:
    template <typename... Arguments>
    explicit BasicNode(Arguments&&... arguments)
        : tet::Node<GenericHardware, Log>(_hardware, std::forward<Arguments>(arguments)...) {}

    GenericHardware& hardware() {
        return _hardware;
    }
};

using Node = BasicNode<>;

/// Device `mac`'s owner number under a full root, from the root's register `control`: its admission's place plus two.
inline std::uint32_t owner_of(const tet::Register& control, std::uint64_t mac) {
    return control.owner(mac);
}

/// Sends every frame `node` sends, by Flood or to neighbours alike, to `out`: for tests whose links are explicit, where
/// the TTL plays no part.
template <typename N, typename Out> void wire(N& node, Out out) {
    node.send = [out](const bricks::disnet::mesh::SendOptions&, std::span<const std::uint8_t> payload) {
        const std::vector<std::uint8_t> bytes(payload.begin(), payload.end());
        out(bytes);
        return bricks::disnet::mesh::SendResult::Queued;
    };
}

} // namespace bricks::tet::test
