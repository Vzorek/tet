#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace bricks::tet {

/**
 * @brief What a board does with one loaded run, behind `Node`'s loading, status and dispatch.
 *
 * `Node` creates one when a run's routing opens and destroys it when the run changes or fails to load. `Node` keeps
 * run control and the object cache, and passes a run every other frame. See tet/docs/runtime.md#class-split.
 */
class Run {
  public:
    virtual ~Run() = default;

    /// A hardware input while the run is active here; whether it became an event.
    virtual bool input(const std::string& hardware_event, std::uint64_t local_ms) = 0;

    /// A frame that is neither run control nor cache traffic. Sender is the original transport sender.
    virtual void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) = 0;

    /// The original sender of a frame `Node` consumed itself (run control, cache), so the run learns who is in reach.
    virtual void heard(std::uint64_t sender, std::uint64_t local_ms) = 0;

    virtual void poll(std::uint64_t local_ms) = 0;

    /// Current hardware output, or nothing if this board plays no part.
    virtual std::optional<std::string> render(std::uint64_t local_ms) = 0;

    /// Why the run cannot proceed, or empty.
    virtual std::string problem() const = 0;
};

} // namespace bricks::tet
