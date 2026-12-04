#pragma once

#include "bricks/events/concepts.hpp"
#include "bricks/utility/typelist.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace bricks::tet {

/**
 * @brief A hard error: it stops the game on this device until a new run. See tet/docs/runtime.md#hardware.
 */
enum class Error : std::uint8_t {
    StorageFull, ///< The device journal refused a record.
    Journal,     ///< A journaled record is malformed or no longer replays the same.
    Clock,       ///< The session clock passed `UINT32_MAX`.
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
 * `error` takes the hard error instead while one lasts. See tet/docs/runtime.md#hardware.
 */
template <class H>
concept Hardware = requires(H& hardware, typename H::State state, Error error) {
    typename H::Events;
    typename H::State;
    requires utility::type_list::all<typename H::Events, detail::named_event>;
    requires events::GeneratesEvents<H, typename H::Events>;
    hardware.apply(state);
    hardware.error(error);
};

} // namespace bricks::tet
