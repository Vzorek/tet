#pragma once

#include "bricks/tet/node.hpp"

#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// A `Hardware` for host tests and Schwi: it posts named events on request, holds the physical readings a test sets (0
// until set), and records what each render handed it. See docs/porting.md.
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

template <typename... Posted>
class RecordingHardware {
  public:
    using Events = utility::type_list::type<Posted...>;
    using State = std::optional<std::string>;

    std::size_t _renders = 0;          ///< Renderer results handed to this hardware.
    State _shown;                      ///< The last state applied.
    std::optional<Error> _error;       ///< The hard error of the last tick, if it was one.
    std::vector<State> _states;        ///< Every state applied that differed from the one before.
    std::vector<Error> _errors;        ///< Every hard error indicated that differed from the tick before.
    std::string _warning;              ///< The warning shown beside the game; empty: none.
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

    void apply(const State& state) {
        ++_renders;

        if (_error || _states.empty() || state != _shown)
            _states.push_back(state);

        _shown = state;
        _error.reset();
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

    void error(Error error) {
        if (_error != error)
            _errors.push_back(error);

        _error = error;
    }

  private:
    std::tuple<std::function<void(const Posted&)>...> m_handlers;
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
