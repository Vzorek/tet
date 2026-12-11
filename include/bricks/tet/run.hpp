#pragma once

#include "bricks/tet/guests/host.hpp"
#include "bricks/tet/hardware.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace bricks::tet {

/// The resident a run is played on; it outlives the run.
struct RunResident {
    std::uint64_t mac;
    bool is_root;
    std::string device_type; ///< Device type, which selects the device adapter.
    std::function<std::uint64_t()> random;
};

/**
 * @brief What a device does with one loaded run, behind `Node`'s loading, status and dispatch.
 *
 * `Node` creates one when a run's routing opens and destroys it when the run changes, fails to load or stops on a hard
 * error. `Node` keeps run control and the object cache, and passes a run every other frame. See
 * tet/docs/runtime.md#class-split.
 */
class Run {
  public:
    virtual ~Run() = default;

    /// A hardware input; whether it became an event. Whether input is taken while paused is the run's to decide.
    virtual bool input(const std::string& hardware_event, std::uint64_t local_ms) = 0;

    /// Root: the game's runtime params.
    virtual std::span<const bayou::RuntimeParam> runtime_params() const {
        return {};
    }

    /// Root: the organizer's change of one; whether the timeline and the journal took it.
    virtual bool change(const bayou::RuntimeParam&, std::uint32_t, std::uint64_t) {
        return false;
    }

    /// A frame that is neither run control nor cache traffic. Sender is the original transport sender; `rssi` its
    /// signal strength in dBm, if measured on a frame straight from the sender.
    virtual void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                         std::optional<std::int8_t> rssi) = 0;

    /// The original sender of a frame `Node` consumed itself (run control, cache), so the run learns who is in reach.
    virtual void heard(std::uint64_t sender, std::uint64_t local_ms) = 0;

    virtual void poll(std::uint64_t local_ms) = 0;

    /// Current hardware output, or nothing if this device plays no part. `guest` is the guest on the reader, if any.
    virtual std::optional<std::string> render(std::uint64_t local_ms, const std::optional<Guest>& guest,
                                              RenderReason reason) = 0;

    /// One visit of a card to this host (`Node::visit`); a run that hosts no guest class reads nothing.
    virtual bayou::Host::Visit visit(bayou::CardSession&, const std::string&, std::uint64_t) {
        return {};
    }

    /// The hardware reports no guest on the reader: the host's `onLeave` for the guest that entered, if any.
    virtual void left(std::uint64_t) {}

    /// The state the renderer reads, for `Node` to tell when it changed: held state, so it cannot fail.
    virtual std::span<const std::uint8_t> view() const noexcept = 0;

    /// The hard error that stops this run, if any; `problem` says why.
    virtual std::optional<Error> error() const = 0;

    /// Why the run cannot proceed, or empty.
    virtual std::string problem() const = 0;

    /// What the organizer should know while the run goes on, such as timeline events the timeline refused; or empty.
    virtual std::string warning() const {
        return {};
    }
};

} // namespace bricks::tet
