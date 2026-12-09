#pragma once

#include "bricks/events/concepts.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/utility/typelist.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bricks::tet {

/**
 * @brief A hard error: it stops the game on this device until a new run. See tet/docs/runtime.md#hardware.
 */
enum class Error : std::uint8_t {
    StorageFull, ///< The device journal refused a record.
    Journal,     ///< A journaled record is malformed or no longer replays the same.
    Clock,       ///< The session clock passed `UINT32_MAX`.
    Requests,    ///< A game with a partial root needed a request past the run's 65,535 (`max_request_sequence`).
    Setup,       ///< This device's part cannot run in the setup.
    Package,     ///< The package or class cannot be loaded here.
    Memory,      ///< An allocation failed (`std::bad_alloc`): the game outgrew this device's memory.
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
    case Error::Internal:
        break;
    }

    return "Internal";
}

/**
 * @brief A failure that knows its hard error; `std::bad_alloc` is `Error::Memory`; any other exception that stops a
 * run is `Error::Internal`.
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
 * @brief A guest on this device's reader, as its renderer learns of it: plain arguments after `paused`, `now` and the
 * reason.
 *
 * Presentation only; game rules never see it. See tet/docs/guests.md#rendering-a-visit.
 */
struct Guest {
    GuestType type = GuestType::Card;
    std::optional<DeviceId> id; ///< The card id, once the host has read the card.
    std::string_view refused;        ///< Why the host refused it, as `name(CardStore::Status)`, or empty.
    std::uint32_t class_index = 0;   ///< The card's class index, once the host has read the card.
    std::vector<std::uint32_t> state{}; ///< The card's scalar fields after its visit, by index; empty if unread.

    bool operator==(const Guest&) const = default;
};

/**
 * @brief Why the renderer runs: what it reads changed, its period passed, or a visit to this host finished and the
 * guest may leave. See tet/docs/runtime.md#presentation.
 */
enum class RenderReason : std::uint8_t { Changed, Periodic, GuestDone };

constexpr std::string_view name(RenderReason reason) {
    switch (reason) {
    case RenderReason::Periodic:
        return "periodic";
    case RenderReason::GuestDone:
        return "guestDone";
    case RenderReason::Changed:
        break;
    }

    return "changed";
}

/**
 * @brief The hardware's physical side as a run reads it: its readings by name, and a version its `update()` raises.
 *
 * The device adapter's poll function reads the readings; the runtime polls again only when the version has changed
 * since its last poll. See tet/docs/neighborhood-interactions.md#physical-state-polled-signalled-by-update.
 */
class Sensors {
  public:
    virtual ~Sensors() = default;

    /// Raised each time the hardware calls `update()`: something a reading reports may have changed.
    virtual std::uint32_t version() const = 0;

    /// The current reading `name`, or nothing if the hardware has none by that name.
    virtual std::optional<std::int32_t> reading(std::string_view name) const = 0;
};

namespace detail {

template <typename Event>
struct named_event : std::bool_constant<events::NamedEvent<Event>> {};

} // namespace detail

/**
 * @brief The hardware of one device type, as the runtime sees it: named events in, the renderer's result and hard
 * errors out.
 *
 * `Events` lists the hardware's event types, each named for the device adapter (`static constexpr std::string_view
 * name`); the hardware is their source (`on<Event>(handler)`). `apply` takes the renderer's result each render tick,
 * `error` takes the hard error instead while one lasts. `guest` says which kind of guest is on the device's reader, if
 * any; hardware without a reader always says none. `reading(name)` is a current physical reading, for the device
 * adapter's poll function, and `physical_version()` counts the hardware's `update()` calls, each saying that a reading may
 * have changed. See tet/docs/runtime.md#hardware.
 */
template <class H>
concept Hardware = requires(H& hardware, const H& reader, typename H::State state, Error error, std::string_view name) {
    typename H::Events;
    typename H::State;
    requires utility::type_list::all<typename H::Events, detail::named_event>;
    requires events::GeneratesEvents<H, typename H::Events>;
    hardware.apply(state);
    hardware.error(error);
    { reader.guest() } -> std::same_as<std::optional<GuestType>>;
    { reader.reading(name) } -> std::same_as<std::optional<std::int32_t>>;
    { reader.physical_version() } -> std::same_as<std::uint32_t>;
};

/// A `Hardware`'s physical side as `Sensors`, for the run that polls it.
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
