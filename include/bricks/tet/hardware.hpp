#pragma once

#include "bricks/events/concepts.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/utility/typelist.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bricks::tet {

/**
 * @brief A hard error: it stops the game on this device until a new session. See docs/porting.md.
 */
enum class Error : std::uint8_t {
    StorageFull, ///< The device journal refused a record.
    Journal,     ///< A journaled record is malformed or no longer replays the same.
    Clock,       ///< The session clock passed `UINT32_MAX`.
    Requests,    ///< A request or a write of shared values past the session's last number, 2^32 - 1 (docs/errors.md#limits).
    Setup,       ///< This device's part cannot run in the setup.
    Package,     ///< The package or class cannot be loaded here.
    Memory,      ///< An allocation failed (`std::bad_alloc`): the game outgrew this device's memory.
    Logic,       ///< The game's logic threw or ran past its time limit: every device running it would, alike.
    Internal,    ///< Anything else, ESP-IDF errors included.
};

constexpr std::string_view name(Error error) {
    switch (error) {
    case Error::StorageFull:
        return "StorageFull";
    case Error::Journal:
        return "Journal";
    case Error::Clock:
        return "Clock";
    case Error::Requests:
        return "Requests";
    case Error::Setup:
        return "Setup";
    case Error::Package:
        return "Package";
    case Error::Memory:
        return "Memory";
    case Error::Logic:
        return "Logic";
    case Error::Internal:
        break;
    }

    return "Internal";
}

/**
 * @brief A failure that knows its hard error; `std::bad_alloc` is `Error::Memory`; any other exception that stops a
 * session is `Error::Internal`.
 */
class HardError : public std::runtime_error {
  public:
    HardError(Error code, const std::string& what) : std::runtime_error(what), m_code(code) {}

    Error code() const {
        return m_code;
    }

  private:
    Error m_code;
};

/**
 * @brief A kind of guest, a device without its own radio that visits a host. A union: each new kind adds a member.
 */
enum class GuestType : std::uint8_t {
    Card, ///< An NFC card held to the host's reader.
};

constexpr std::string_view name(GuestType) {
    return "card";
}

/**
 * @brief A guest on this device's reader, as its render learns of it: `game.guest`, and a `"guestDone"` event's guest.
 *
 * Presentation only; game rules never see it. See docs/screens.md.
 */
struct Guest {
    GuestType type = GuestType::Card;
    std::optional<DeviceId> id; ///< The card id, once the host has read the card.
    std::string_view refused;        ///< Why the host refused it, as `Host::Visit::refused`, or empty.

    bool operator==(const Guest&) const = default;
};

/**
 * @brief A trade this device started that failed, changing nothing (docs/rules.md): its transaction type, and why: the
 * other side refused, no answer came in time (settled by `onPart`), or its request's test failed on the answer. The
 * render gets it as a `"tradeFailed"` event (`RenderEvent`); nothing of it is journaled.
 */
struct FailedTrade {
    enum class Why : std::uint8_t { Refused, NoAnswer, Declined };

    std::uint8_t type = 0;
    Why why = Why::Refused;

    bool operator==(const FailedTrade&) const = default;
};

constexpr std::string_view name(FailedTrade::Why why) {
    switch (why) {
    case FailedTrade::Why::NoAnswer:
        return "noAnswer";
    case FailedTrade::Why::Declined:
        return "declined";
    case FailedTrade::Why::Refused:
        break;
    }

    return "refused";
}

/**
 * @brief Why the render runs: one kind per happening, each with its fields. `Frame`: the frame the last render asked for
 * came due; `Changed`: what it reads changed (the run, the pause, provisioning, the guest on the reader, its state, an
 * input, or what its last run read of values of the game or neighbors); `TradeFailed`: a trade this device started failed, `_trade` says which and why; `GuestDone`: a visit to this
 * host finished and the guest, `game.guest`, may leave. See docs/screens.md.
 */
struct RenderEvent {
    enum class Kind : std::uint8_t { Frame, Changed, TradeFailed, GuestDone };

    Kind _kind = Kind::Changed;
    FailedTrade _trade{}; ///< With `TradeFailed` only.

    bool operator==(const RenderEvent&) const = default;
};

constexpr std::string_view name(RenderEvent::Kind kind) {
    switch (kind) {
    case RenderEvent::Kind::Frame:
        return "frame";
    case RenderEvent::Kind::TradeFailed:
        return "tradeFailed";
    case RenderEvent::Kind::GuestDone:
        return "guestDone";
    case RenderEvent::Kind::Changed:
        break;
    }

    return "changed";
}

class RenderApi;

/// A whole number from 0 to `count - 1` that a render gave a board's API, or nothing for anything else, NaN among them.
inline std::optional<std::uint32_t> render_index(double value, std::uint32_t count) {
    if (!(value >= 0) || value >= count || value != static_cast<double>(static_cast<std::uint64_t>(value)))
        return std::nullopt;

    return static_cast<std::uint32_t>(value);
}

/// A colour a render gave a board's API, 0xrrggbb.
struct RenderColour {
    std::uint8_t _red = 0;
    std::uint8_t _green = 0;
    std::uint8_t _blue = 0;
};

/// The colour `value` names, 0xrrggbb; nothing for anything else.
inline std::optional<RenderColour> render_colour(double value) {
    const auto whole = render_index(value, 0x1000000);

    if (!whole)
        return std::nullopt;

    return RenderColour{._red = static_cast<std::uint8_t>(*whole >> 16),
                        ._green = static_cast<std::uint8_t>(*whole >> 8),
                        ._blue = static_cast<std::uint8_t>(*whole)};
}

/**
 * @brief The hardware's physical side as a session reads it: its readings by name, and a version its `update()` raises.
 *
 * The device adapter's poll function reads the readings; the runtime polls again only when the version has changed
 * since its last poll. See docs/rules.md.
 */
class Sensors {
  public:
    virtual ~Sensors() = default;

    /// Raised each time the hardware calls `update()`: something a reading reports may have changed.
    virtual std::uint32_t version() const = 0;

    /// The current reading `name`, or nothing if the hardware has none by that name.
    virtual std::optional<std::int32_t> reading(std::string_view name) const = 0;
};

/**
 * @brief One parameter of a hardware event: its name, as the device type declares it in `ts/analysis/device-types.ts`,
 * and its value. See docs/screens.md.
 */
struct EventParameter {
    std::string_view _name;
    std::uint32_t _value = 0;

    bool operator==(const EventParameter&) const = default;
};

/// A hardware event's parameters, in the order its device type declares them; empty for an event without any.
using EventParameters = std::span<const EventParameter>;

/// A hardware event that has parameters: `parameters()` gives them, as anything an `EventParameters` can view.
template <typename Event>
concept ParameterizedEvent = requires(const Event& event) { EventParameters(event.parameters()); };

namespace detail {

template <typename Event>
struct named_event : std::bool_constant<events::NamedEvent<Event>> {};

} // namespace detail

/**
 * @brief The hardware of one device type, as the runtime sees it: named events in; the render's calls, overlays and hard
 * errors out.
 *
 * `Events` lists the hardware's event types, each named for the device adapter (`static constexpr std::string_view
 * name`); the hardware is their source (`on<Event>(handler)`). An event with parameters gives them by `parameters()`
 * (`ParameterizedEvent`), and the device adapter's handler receives them. `bind` writes out the device type's render API
 * by hand (`RenderApi`): each method a native function that sets a part of what the board shows or plays, kept in the
 * board's own buffer of what the game set. `reset` drops that buffer: no run, or a new one, begins. `error` shows a hard
 * error over the game's picture each render tick while one lasts, and `error(std::nullopt)` once when it is over. `guest`
 * says which kind of guest is on the device's reader, if any; hardware without a reader always says none.
 * `reading(name)` is a current physical reading, for the device adapter's poll function, and `physical_version()` counts
 * the hardware's `update()` calls, each saying that a reading may have changed. See docs/porting.md.
 */
template <class H>
concept Hardware = requires(H& hardware, const H& reader, RenderApi& api, std::optional<Error> error, std::string_view name) {
    typename H::Events;
    requires utility::type_list::all<typename H::Events, detail::named_event>;
    requires events::GeneratesEvents<H, typename H::Events>;
    hardware.bind(api);
    hardware.reset();
    hardware.error(error);
    { reader.guest() } -> std::same_as<std::optional<GuestType>>;
    { reader.reading(name) } -> std::same_as<std::optional<std::int32_t>>;
    { reader.physical_version() } -> std::same_as<std::uint32_t>;
};

/// A `Hardware`'s physical side as `Sensors`, for the session that polls it.
template <Hardware H> class HardwareSensors final : public Sensors {
  public:
    explicit HardwareSensors(const H& hardware) : m_hardware(hardware) {}

    std::uint32_t version() const override {
        return m_hardware.physical_version();
    }

    std::optional<std::int32_t> reading(std::string_view name) const override {
        return m_hardware.reading(name);
    }

  private:
    const H& m_hardware;
};

} // namespace bricks::tet
