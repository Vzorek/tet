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
    /// The hardware's hand-written render API (`Hardware::bind`), which the session's render is given as `api`.
    std::function<void(RenderApi&)> bind{};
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

    /// Root: step `step` of the game's schedule sends its timeline event (docs/rules.md#schedule), prepared for session
    /// time `at` if not 0; whether it was made.
    virtual bool step(std::size_t, std::uint64_t, std::uint64_t = 0) {
        return false;
    }

    /// The length in ms of game time of a timeline event of `type` with data `args` if its type lasts
    /// (docs/sessions.md#lasting-events); none if it does not.
    virtual std::optional<std::uint32_t> lasting_ms(std::uint8_t, std::span<const std::uint8_t>) const {
        return std::nullopt;
    }

    /// Root: the most timeline bytes the event of step `step` takes (`Device::StepBytes`); 0 if it sends none.
    virtual std::size_t step_bytes(std::size_t) const {
        return 0;
    }

    /// A frame that is neither session control nor cache traffic. Sender is the original transport sender; `rssi` its
    /// signal strength in dBm, if measured on a frame straight from the sender; `to` the devices the mesh's header
    /// names as its targets, none if it is for everyone.
    virtual void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                         std::optional<std::int8_t> rssi, std::span<const DeviceId> to) = 0;

    /// The original sender of a frame `Node` consumed itself (session control, cache), so the session learns who is in reach.
    virtual void heard(std::uint64_t sender, std::uint64_t local_ms) = 0;

    virtual void poll(std::uint64_t local_ms) = 0;

    /**
     * Runs the device adapter's render for `event`, `dt` ms after the last; `guest` is the guest on the reader, if any.
     * Returns the delay in ms until the frame it asks for; nothing to wait for an event, or if this device plays no part.
     */
    virtual std::optional<std::uint32_t> render(std::uint64_t local_ms, const std::optional<Guest>& guest,
                                                const RenderEvent& event, std::uint32_t dt) = 0;

    /// The device's own state as `name=value` pairs at `local_ms`, for the console's `state`; empty if it plays no part.
    virtual std::string state_text(std::uint64_t /*local_ms*/) {
        return {};
    }

    /// One visit of a card to this host (`Node::visit`); a session that hosts no guest class reads nothing.
    virtual bayou::Host::Visit visit(bayou::CardSession&, const std::string&, std::uint64_t) {
        return {};
    }

    /// The hardware reports no guest on the reader: the host's `onLeave` for the guest that entered, if any.
    virtual void left(std::uint64_t) {}

    /// The state the renderer reads, for `Node` to tell when it changed: held state, so it cannot fail.
    virtual std::span<const std::uint8_t> view() const noexcept = 0;

    /// Whether anything the last render read besides that state, as values of the game or neighbors, reads otherwise now.
    virtual bool heard_changed(std::uint64_t /*local_ms*/) {
        return false;
    }

    /// Trades this device started that failed so far: a new one renders as a `"tradeFailed"` event.
    virtual std::uint32_t failures() const noexcept {
        return 0;
    }

    /// The last of them, which the `"tradeFailed"` event names; nothing before the first.
    virtual std::optional<FailedTrade> last_failure() const {
        return std::nullopt;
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
