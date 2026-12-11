#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace bricks::tet {

/**
 * @brief A traffic class: one kind of radio frame a resident sends and takes, sharing the resident's send budget.
 *
 * Traffic classes keep time on the resident's local clock, never session time: reading session time can throw, and it
 * raises the floor that the next event is stamped at.
 */
class TrafficClass {
  public:
    virtual ~TrafficClass() = default;

    /// Offered every frame that no other user took. Returns whether it was consumed.
    virtual bool receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) = 0;

    /// Writes at most one frame into `output` and returns its size, or nothing to give up the turn.
    virtual std::optional<std::size_t> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) = 0;

    /// Told the original sender of every frame received while a session is open.
    virtual void heard(std::uint64_t, std::uint64_t) {}

    /// Whether its frames go to neighbours only (`send_nearby`) instead of over the network (`send`).
    virtual bool nearby() const {
        return false;
    }
};

} // namespace bricks::tet
