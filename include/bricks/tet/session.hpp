#pragma once

#include "bricks/tet/guests/host.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/session_control.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace bricks::tet {

/// The resident a session is played on; it outlives the session.
struct SessionResident {
    std::uint64_t mac;
    bool is_root;
    std::string device_type; ///< Device type, which selects the device adapter.
    std::function<std::uint64_t()> random;
    std::optional<Admission> own{}; ///< The class it plays and its setup row; none if it plays none.
    std::uint32_t owner = 0;        ///< On a device: its owner number from the root's answer, 0 before one.
};

/**
 * @brief What a device does with one loaded session, behind `Node`'s loading, status and dispatch.
 *
 * `Node` creates one when a session's routing opens and destroys it when the session changes, fails to load or stops on a hard
 * error. `Node` keeps session control and the object cache, and passes a session every other frame. See
 * docs/architecture.md.
 */
class Session {
  public:
    virtual ~Session() = default;

    /// A hardware input with its parameters; whether it became an event. Whether input is taken while paused is the
    /// session's to decide.
    virtual bool input(const std::string& hardware_event, std::uint64_t local_ms, EventParameters parameters) = 0;

    /// Root: the game's runtime params.
    virtual std::span<const bayou::RuntimeParam> runtime_params() const {
        return {};
    }

    /// Root: the organizer's change of one; whether the timeline and the journal took it.
    virtual bool change(const bayou::RuntimeParam&, std::uint32_t, std::uint64_t) {
        return false;
    }

    /// Root: step `step` of the game's schedule sends its timeline event (docs/rules.md#schedule); whether it was made.
    virtual bool step(std::size_t, std::uint64_t) {
        return false;
    }

    /// Root: the most timeline bytes the event of step `step` takes (`Device::StepBytes`); 0 if it sends none.
    virtual std::size_t step_bytes(std::size_t) const {
        return 0;
    }

    /// A frame that is neither session control nor cache traffic. Sender is the original transport sender; `rssi` its
    /// signal strength in dBm, if measured on a frame straight from the sender.
    virtual void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                         std::optional<std::int8_t> rssi) = 0;

    /// The original sender of a frame `Node` consumed itself (session control, cache), so the session learns who is in reach.
    virtual void heard(std::uint64_t sender, std::uint64_t local_ms) = 0;

    virtual void poll(std::uint64_t local_ms) = 0;

    /// Current hardware output, or nothing if this device plays no part. `guest` is the guest on the reader, if any.
    virtual std::optional<std::string> render(std::uint64_t local_ms, const std::optional<Guest>& guest,
                                              RenderReason reason) = 0;

    /// One visit of a card to this host (`Node::visit`); a session that hosts no guest class reads nothing.
    virtual bayou::Host::Visit visit(bayou::CardSession&, const std::string&, std::uint64_t) {
        return {};
    }

    /// The hardware reports no guest on the reader: the host's `onLeave` for the guest that entered, if any.
    virtual void left(std::uint64_t) {}

    /// The state the renderer reads, for `Node` to tell when it changed: held state, so it cannot fail.
    virtual std::span<const std::uint8_t> view() const noexcept = 0;

    /// Trades this device started that failed so far: a new one renders with `RenderReason::TradeFailed`.
    virtual std::uint32_t failures() const noexcept {
        return 0;
    }

    /// The hard error that stops this session, if any; `problem` says why.
    virtual std::optional<Error> error() const = 0;

    /// Why the session cannot proceed, or empty.
    virtual std::string problem() const = 0;

    /// What the organizer should know while the session goes on, such as timeline events the timeline refused; or empty.
    virtual std::string warning() const {
        return {};
    }

    /// The root answered this device's join with owner number `owner`, higher than any before in this session.
    virtual void admitted(std::uint32_t) {}
};

} // namespace bricks::tet
