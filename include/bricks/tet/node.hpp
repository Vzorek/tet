#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/linking.hpp"
#include "bricks/tet/partial/partial_session.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/replicator.hpp"
#include "bricks/tet/session.hpp"
#include "bricks/tet/setup_validation.hpp"

#include <algorithm>
#include <cstdint>
#include <concepts>
#include <new>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace bricks::tet {

static_assert(RegisterPacket::max_bytes <= bayou::link_datagram_bytes,
              "the register with a full timeline must fit one datagram");

/**
 * @brief Storage of a device: its one journal (session control, the clock save and the session's records) and the files of
 * the object library.
 */
template <chronicler::Journal Log> struct BasicNodeStorage {
    typename Log::Partition journal; ///< A root's own journal where the device has one, else the device's.
    FileStore* library = nullptr;
    /// A root with a journal of its own: the device's journal, left as it was, from which it learns the last command
    /// it knew of as a device (`Device::floor`).
    std::optional<typename Log::Partition> device_journal{};
};

using NodeStorage = BasicNodeStorage<chronicler::Chronicler>;

/**
 * @brief Everything a device runs: session control, the object library and its replication, and the loaded session, on one
 * kind of `Hardware`.
 *
 * Fetches the setup and game that session control names, from the root in its reach, chooses its class
 * (docs/sessions.md) and plays it through a `partial::PartialSession`, telling the root its class meanwhile. A device
 * without a class reports itself unassigned without waiting for the game. The
 * hardware's events reach the session's device adapter by name; a render tick (`tick`) runs the render, which calls the
 * hardware's render API (`Hardware::bind`), when what it reads changed, a visit finished, a trade failed or the frame it
 * asked for came due, or, while a hard error stops the game, shows the error. The device journal is a `Log`
 * (`chronicler::Journal`). See docs/architecture.md.
 */
template <Hardware H, chronicler::Journal Log = chronicler::Chronicler>
class Node {
  public:
    using Device = BasicDevice<Log>;
    using PartialSession = partial::BasicPartialSession<Log>;

    /**
     * @brief What this device does with the current session.
     */
    enum class Status {
        Idle,       ///< No session is loaded.
        Waiting,    ///< A needed object is not stored yet, or the register does not list this device yet (joining).
        Unassigned, ///< This device has no class in this game and waits for the organizer to link one.
        Invalid,    ///< This device cannot join with its class (`Error::Setup`); kept until the session changes.
        Failed,     ///< A hard error stopped the session, loading included; kept until the session changes.
        Loaded,     ///< Playing this device's part, or controlling the session on the root.
    };

    using Storage = BasicNodeStorage<Log>;

    /// Hands a frame to the network (`disnet::mesh::Network::send`), with its kind, TTL and priority; may be empty.
    std::function<disnet::mesh::SendResult(const disnet::mesh::SendOptions&, std::span<const std::uint8_t>)> send;
    /// Whether the network takes the next frame of this network priority (`disnet::mesh::Mesh::writable`); empty:
    /// always.
    std::function<bool(std::uint8_t priority)> writable;
    /// What the radio heard so far, every copy counted (`disnet::mesh::RadioLink::heard`), to judge whether the channel
    /// is quiet (`FloodTtl`); empty: each message delivered counts once, which in a crowd is a fraction of the air.
    std::function<AirHeard()> air;

    /// Told when a hard error stops a session, with the session and why, e.g. to keep it in the `FailureLog`; may be empty.
    std::function<void(Error, std::uint64_t session, std::string_view problem)> on_failure;

    /// Told the class the organizer stored on this device, to keep it also at the next boot (`set_stored_class`); or an
    /// empty one when taken away, to forget it. May be empty.
    std::function<void(const std::string& class_name)> on_link;

    /// Told to show the organizer which device this is, for a few seconds; may be empty.
    std::function<void()> on_blink;

    std::size_t _load_attempts = 0; ///< Load evaluations since boot, for diagnostics and tests.
    std::size_t _events = 0;        ///< Hardware inputs that became events since boot, for diagnostics.
    std::size_t _renders = 0;       ///< Renders run since boot, for diagnostics and tests.

    /**
     * @param hardware The device's hardware: its events are bound here, and it is handed every render tick's result.
     * @param mac Identity of this device.
     * @param device_type Device type, which selects the device adapter.
     * @param class_name The class this device declares; empty: none. It plays the class the organizer stored on it
     * (`set_stored_class`), else its row's in the setup, else this one.
     * @param limit Largest packet the transport can carry, at least `bayou::link_datagram_bytes`; the same on all
     * residents.
     * @param random Source of random numbers.
     * @param root_capability Local hardware capability; affects only root commands, never peer admission.
     */
    Node(H& hardware, Storage storage, std::uint64_t mac, std::string device_type, std::string class_name,
         std::size_t limit, bool is_root, std::function<std::uint64_t()> random,
         RootType root_capability = RootType::Partial)
        : m_hardware(hardware), m_sensors(hardware), m_mac(mac), m_is_root(is_root), m_root_capability(root_capability),
          m_device_type(std::move(device_type)), m_class_name(std::move(class_name)), m_random(std::move(random)),
          m_library(*storage.library),
          m_replicator(m_library, m_device_type, limit, is_root, m_random),
          m_device(storage.journal, mac, limit, is_root, m_random,
                   [this](const Register& control) { authorize_root_session(control); }),
          m_airtime(limit, AirtimeConfig{.flat_transfer = is_root}) {
        if (limit < bayou::link_datagram_bytes)
            throw std::runtime_error("transport cannot carry one tet datagram");

        m_airtime.send = [this](const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
            return send ? send(options, bytes) : disnet::mesh::SendResult::Queued;
        };
        m_airtime.writable = [this](std::uint8_t priority) { return !writable || writable(priority); };
        m_airtime.attach(m_device.commands(), Airtime::Priority::Command);
        m_airtime.attach(m_device.neighbours(), Airtime::Priority::Register);
        m_airtime.attach(m_replicator, Airtime::Priority::Transfer);
        m_airtime.attach(m_is_root ? static_cast<Airtime::Source&>(m_link_sender) : m_joiner,
                         Airtime::Priority::Requests);

        if (!m_is_root)
            m_airtime.attach(m_guest_sender, Airtime::Priority::Requests);

        if (m_is_root && storage.device_journal)
            m_device.raise_floor(Device(*storage.device_journal, mac, limit, false, m_random, {}).state().seq);

        bind(static_cast<const typename H::Events*>(nullptr));
    }

    bool is_root() const {
        return m_is_root;
    }

    /// Whether another root advertised itself at or after `since_ms` (docs/devices.md).
    bool heard_root(std::uint64_t since_ms) const {
        return m_replicator.heard_root(since_ms);
    }

    ~Node() {
        unload();
    }

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    /**
     * @brief Recovery, at the organizer's request, of session-control storage written by older firmware, which Node refuses
     * to load.
     *
     * Erases the device journal, which holds session control; the library is kept. Never called implicitly.
     * @throws std::runtime_error If session control is in the current format: erasing it could reuse event identities;
     *         or on a root: its command counter numbers sessions, so clearing it could reuse session numbers.
     */
    static void clear_legacy_session_control(Storage storage, bool is_root) {
        if (is_root)
            throw std::runtime_error("a root's session control is never cleared: new sessions could reuse its session ids");

        Device::clear_legacy_storage(storage.journal);
    }

    /**
     * @brief Begins a root's own journal anew, as a device becomes the root (docs/devices.md#one-of-them-is-the-root):
     * the sessions of its earlier time as the root are gone. Formats it, which takes as long for any size.
     */
    static void clear_root_journal(typename Log::Partition journal) {
        Log::create(journal, 0, false);
    }

    /**
     * @brief Sets this device's persistent name, by which a setup row may match it (docs/sessions.md). Its
     * MAC stays its identity on the network and in journals.
     */
    void set_identifier(std::string identifier) {
        m_replicator.set_identifier(std::move(identifier));
    }

    /**
     * @brief Sets this device's own colour and marking, by which a setup row may match it after its MAC and its name
     * (docs/devices.md#colour-and-marking); colour 0 and marking 0 unless set.
     */
    void set_marker(const Marker& marker) {
        m_replicator.set_marker(marker);
    }

    /**
     * @brief The class the organizer stored on this device, which it plays in a game that has it, before its row's
     * and the one it declares (docs/sessions.md); empty: none. The firmware keeps it across boots (`on_link`).
     */
    void set_stored_class(std::string class_name) {
        m_stored = std::move(class_name);
    }

    /**
     * @brief Root: a new session of setup `setup` with the newest version of its game, paused, in place of the loaded
     * one, which cannot be loaded again.
     * @return The session's number.
     * @throws std::runtime_error If the setup or its game is not stored, or the setup is invalid for the game.
     */
    std::uint32_t create_session(std::uint16_t setup, std::uint64_t local_ms) {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (!m_library.contains(setup_id(setup)))
            throw std::runtime_error("setup " + std::to_string(setup) + " is not in the library");

        const auto stored = decode_setup(m_library.read(setup_id(setup)));
        const auto game = m_library.newest_game(stored.game);

        if (!game)
            throw std::runtime_error("game " + stored.game + " is not in the library");

        const auto index = decode_package_index(m_library.package_source(*game));

        if (!can_host(index))
            throw std::runtime_error("game requires a full root");

        require_none(root_problems(index, stored));

        // Storing what follows does not drop the session's own game to make room. `follow_register` pins anew.
        m_library.keep(*game);
        m_followed.reset();

        const auto played = own_class(index, stored);
        std::optional<Admission> self;

        if (!played.empty())
            self = Admission{.id = m_mac,
                             .class_index = static_cast<std::uint8_t>(*index.find_class(played)),
                             .row = own_row_index(stored).value_or(Admission::no_row)};

        const auto number = m_device.begin_session(*game, setup, m_library.content_hash(setup_id(setup)),
                                                   m_root_capability, local_ms, self);
        follow_register();
        push(local_ms);
        return number;
    }

    /**
     * @brief Root: every problem of the stored setup `setup` with the newest version of its game, for offering setups.
     * @throws std::runtime_error If the setup or its game is not stored, or the game must be rebuilt.
     */
    std::vector<SetupProblem> check_setup(std::uint16_t setup) const {
        return check_setup(decode_setup(m_library.read(setup_id(setup))));
    }

    /// The same of a setup that is not stored.
    std::vector<SetupProblem> check_setup(const Setup& setup) const {
        const auto game = m_library.newest_game(setup.game);

        if (!game)
            throw std::runtime_error("game " + setup.game + " is not in the library");

        return root_problems(decode_package_index(m_library.package_source(*game)), setup);
    }

    /// Root: whether the loaded session was ever started.
    bool started() const {
        require_session();
        return m_device.state().timeline.boundaries() != 0;
    }

    /// The loaded session if it was first started or is in provisioning, else 0: cards are initialized from then on.
    std::uint32_t started_session() const {
        const auto& control = m_device.state();
        const auto begun = control.timeline.boundaries() != 0 || m_device.provisioning();
        return status() == Status::Loaded && begun ? control.session : 0;
    }

    /// Grows each time the organizer has new values for the card on the reader, in provisioning: the hardware then
    /// reads the card that lies there once more.
    std::uint32_t revisits() const {
        return m_partial ? m_partial->revisits() : 0;
    }

    /// Whether the organizer prepares the game (docs/sessions.md).
    bool provisioning() const {
        return m_device.provisioning();
    }

    /// Root: the number of the loaded session's setup.
    std::uint16_t current_setup() const {
        require_session();
        return m_device.state().setup;
    }

    /// Root: the classes of the loaded game an organizer may store on a device of that type (none: of any).
    std::vector<std::string> linkable_classes(const std::optional<std::string>& device_type) const {
        const auto& index = current().index;
        std::vector<std::string> out;

        for (const auto& type : index.classes) {
            if (linkable(index, type.name, device_type))
                out.push_back(type.name);
        }

        return out;
    }

    /**
     * @brief Root: the devices it knows of, by MAC: those it admitted, those waiting for a class and those its notes
     * of the setup name (docs/sessions.md).
     * @throws std::runtime_error If no session is loaded or this device is not the root.
     */
    std::vector<ListedDevice> listed_devices() const {
        using State = ListedDevice::State;
        const auto& [number, version, setup, notes, index] = current();
        const auto& control = m_device.state();
        std::set<DeviceId> ids;

        for (const auto& admission : control.admitted)
            ids.insert(admission.id);

        for (const auto& [id, heard] : m_heard) {
            if (heard.waiting_session == control.session)
                ids.insert(id);
        }

        for (const auto& device : notes.devices)
            ids.insert(device.id);

        std::vector<ListedDevice> out;

        for (const auto id : ids) {
            const auto [type, name, heard_ms, marker] = known(id);
            ListedDevice device{.id = id, .type = type, .heard_ms = heard_ms, .name = name, .marker = marker};
            const auto* said = notes.device(id);
            const auto* admission = control.admission(id);
            const auto heard = m_heard.find(id);

            if (said) {
                device.place = said->place;
                device.nickname = said->nickname;
            }

            const auto link = said && said->link && !said->link->empty() ? &*said->link : nullptr;
            const auto admitted = admission ? index.classes.at(admission->class_index).name : std::string{};

            const auto waits = heard != m_heard.end() && heard->second.waiting_session == control.session;

            if (link && (!admission || *link != admitted) && id != m_mac) {
                device.state = State::Linked;
                device.class_name = *link;
            } else if (waits) {
                device.state = State::Waiting;
            } else if (admission) {
                device.state = State::Joined;
                device.class_name = admitted;
            }

            const auto guest = m_guests.find(id);

            if (guest != m_guests.end() && guest->second.frame.session == control.session &&
                m_now < guest->second.at_ms + GuestSender::forgotten_ms) {
                const auto& frame = guest->second.frame;
                device.guest = ListedDevice::Guest{
                    .id = frame.card,
                    .class_name = frame.class_index < index.classes.size() ? index.classes[frame.class_index].name : "",
                    .label = frame.label,
                    .heard_ms = guest->second.at_ms};
            }

            out.push_back(std::move(device));
        }

        return out;
    }

    /**
     * @brief Root: stores a class on devices, or takes it away with an empty one, at any time, also while the game
     * runs: in the root's notes of the setup and, once each device in the root's reach hears it, on the device, which
     * starts that class over (docs/sessions.md).
     * @throws std::runtime_error If the class or a device does not allow it; nothing is changed then.
     */
    void link(std::span<const DeviceId> devices, const std::string& class_name, std::uint64_t local_ms) {
        require_session();
        m_now = local_ms;
        auto [number, version, setup, notes, index] = current();
        const auto before = notes;

        if (!class_name.empty() && !linkable(index, class_name))
            throw std::runtime_error("class " + class_name + " cannot be linked");

        const auto listed = listed_devices();

        for (const auto id : devices) {
            if (id == m_mac)
                throw std::runtime_error("the root has its own class");

            const auto known = std::ranges::find(listed, id, &ListedDevice::id);

            if (known == listed.end())
                throw std::runtime_error("device " + detail::hex_number(id, 12) + " is not known");

            if (!class_name.empty()) {
                const auto row = setup.linked_row(id, known->name, known->marker, class_name);

                for (const auto& problem : join_problems(index, m_mac, id, row ? setup.row(*row) : nullptr, known->type,
                                                         class_name)) {
                    // A device whose type was not heard yet checks that itself.
                    if (problem.code != SetupProblem::Code::NoAdapter || !known->type.empty())
                        throw std::runtime_error(problem.describe());
                }
            }

            notes.at(id).link = class_name.empty() ? std::nullopt : std::optional(class_name);
        }

        notes.tidy();

        if (notes != before)
            m_library.put(encode(notes));

        for (const auto id : devices)
            tell(id, class_name);
    }

    /// Root: devices show themselves to the organizer, those of other sessions too; nothing in the game changes.
    void blink(std::span<const DeviceId> devices) {
        require_session();

        for (const auto id : devices)
            m_link_sender.send({.id = id, .what = LinkFrame::What::Blink});
    }

    /**
     * @brief Root: start the session.
     * @throws std::runtime_error If no session is loaded, this device does not command it, or the timeline has no
     * room for it beside a root restart's (docs/sessions.md).
     */
    void start(std::uint64_t local_ms) {
        m_device.start(local_ms);
        push(local_ms);
    }

    /**
     * @brief Root: pause the session.
     * @throws std::runtime_error If no session is loaded, this device does not command it, or the timeline has no
     * room for it beside a root restart's (docs/sessions.md). Every game may be paused.
     */
    void pause(std::uint64_t local_ms) {
        m_device.pause(local_ms);
        push(local_ms);
    }

    /**
     * @brief Root: a start or a pause at session time `at`, later than now (`Device::schedule`). Returns its index in the
     * timeline. A schedule of several, each resolved to a session time, is a call for each. See docs/sessions.md.
     * @throws std::runtime_error If no session is loaded, it is in provisioning, `at` has passed, or the timeline has no
     * room.
     */
    std::size_t schedule(bool start, std::uint64_t at, std::uint64_t local_ms) {
        const auto index = m_device.schedule(start, at, local_ms);
        push(local_ms);
        return index;
    }

    /**
     * @brief Root: cancels the scheduled start or pause at index `target` of the timeline, before it takes effect
     * (`Device::cancel`). See docs/sessions.md.
     * @throws std::runtime_error If there is no such entry, it took effect or was cancelled already, or the timeline has
     * no room.
     */
    void cancel(std::size_t target, std::uint64_t local_ms) {
        m_device.cancel(target, local_ms);
        push(local_ms);
    }

    /// The length in ms of a timeline event of `type` with `args` if it lasts, by the game playing here; none if not.
    std::optional<std::uint32_t> lasting_ms(std::uint8_t type, std::span<const std::uint8_t> args) const {
        return m_session ? m_session->lasting_ms(type, args) : std::nullopt;
    }

    /// How the organizer changes a lasting event's end (`end`): now, to a length, or later by some seconds.
    struct EndChange {
        enum class How : std::uint8_t { Now, Length, Extend };

        How how = How::Now;
        std::uint32_t seconds = 0;
    };

    /**
     * @brief Root: the lasting timeline event at index `target` of the timeline ends now, lasts `seconds` from its start
     * (0: as if it never lasted), or ends `seconds` later than it would (`Device::change_end`; docs/sessions.md#lasting-events).
     * Every device applies the new end by its own clock. Returns the new length in ms of game time.
     * @throws std::runtime_error If no session plays here, there is no such timeline event, it does not last, it has
     * ended, it is in provisioning, or the timeline has no room.
     */
    std::uint32_t end(std::size_t target, EndChange change, std::uint64_t local_ms) {
        const auto& timeline = m_device.state().timeline;

        if (!m_session)
            throw std::runtime_error("no game plays here");

        if (target >= timeline._entries.size() || !timeline._entries[target].game())
            throw std::runtime_error("no timeline event has that number");

        const auto& entry = timeline._entries[target];
        const auto length = m_session->lasting_ms(entry.type, entry.args);

        if (!length)
            throw std::runtime_error("that timeline event does not last");

        if (timeline.cancelled()[target])
            throw std::runtime_error("that timeline event is cancelled");

        const std::uint64_t start = timeline.elapsed(entry.effective());
        const std::uint64_t ends = timeline.lasting_end(target, *length);
        const std::uint64_t now = m_device.game_time(local_ms);

        if (ends <= now)
            throw std::runtime_error("that timeline event has ended");

        std::uint64_t next = change.how == EndChange::How::Now      ? (now > start ? now - start : 0)
                             : change.how == EndChange::How::Length ? std::uint64_t{change.seconds} * 1000
                                                                    : ends - start + std::uint64_t{change.seconds} * 1000;
        next = std::min<std::uint64_t>(next, std::numeric_limits<std::uint32_t>::max());
        m_device.change_end(target, static_cast<std::uint32_t>(next), local_ms);
        push(local_ms);
        return static_cast<std::uint32_t>(next);
    }

    /**
     * @brief Root: the next prepared step of the game's schedule now, its scheduled entry cancelled (`Device::expedite`).
     * Returns the step. See docs/rules.md#schedule.
     * @throws std::runtime_error If no prepared step waits, or the timeline has no room.
     */
    std::size_t expedite(std::uint64_t local_ms) {
        const auto step = m_device.expedite(local_ms, [&](std::size_t step) { send_step(step, local_ms); }, step_bytes());
        push(local_ms);
        return step;
    }

    /**
     * @brief Root: skips step `step` of the game's schedule (`Device::skip`). See docs/rules.md#schedule.
     * @throws std::runtime_error If there is no such step, it was done, or the timeline has no room.
     */
    void skip(std::size_t step, std::uint64_t local_ms) {
        m_device.skip(step, local_ms);
        push(local_ms);
    }

    /**
     * @brief Root: into provisioning, from a pause, or out of it back to the pause. See docs/sessions.md.
     * @throws std::runtime_error If no session is loaded, or it runs.
     */
    void provision(bool on, std::uint64_t local_ms) {
        m_device.provision(on, local_ms);
        push(local_ms);
    }

    /**
     * @brief Root: the organizer's correction of device `device`, absolute values (`PartialSession::correct`): under a
     * full root while paused, under either root in provisioning. In provisioning `device` may also be a card on a
     * host's reader. Returns its number. See docs/full-root.md and docs/sessions.md.
     * @throws std::invalid_argument If no session is loaded, it is not the time, or the correction is refused.
     */
    std::uint32_t correct(DeviceId device, std::span<const partial::Correction::Write> writes, std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_partial)
            throw std::invalid_argument("no game of the partial-root runtime is loaded");

        const auto& control = m_device.state();
        std::optional<std::uint8_t> card;

        for (const auto& [host, guest] : m_guests) {
            if (guest.frame.card == device && guest.frame.session == control.session &&
                guest.frame.class_index != GuestFrame::no_class && local_ms < guest.at_ms + GuestSender::forgotten_ms)
                card = guest.frame.class_index;
        }

        return m_partial->correct(device, writes, card);
    }

    /**
     * @brief Root of a game with a full root: the organizer's change of shared values (`PartialSession::change`), at any
     * time; returns its number. See docs/full-root.md.
     * @throws std::invalid_argument If no session is loaded or the change is refused.
     */
    std::uint32_t change(std::span<const shared::Part> parts, std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_partial)
            throw std::invalid_argument("no game with a full root is loaded");

        return m_partial->change(parts, local_ms);
    }

    /// A runtime param of the loaded game as the organizer sees it.
    struct Param {
        std::string name;
        std::uint32_t value = 0;
        bayou::FieldBounds bounds{};
    };

    /**
     * @brief Root: the loaded game's runtime params and their values (docs/rules.md).
     * @throws std::runtime_error If no session is loaded or this device is not the root.
     */
    std::vector<Param> params(std::uint64_t local_ms) {
        std::vector<Param> out;

        for (const auto& param : runtime_params(local_ms))
            out.push_back({.name = param.name, .value = param_value(param), .bounds = param.bounds});

        return out;
    }

    /// Bytes of the timeline that the organizer's changes of params leave to the game's own events: a quarter.
    static constexpr std::size_t param_reserve = Timeline::capacity / 4;

    /**
     * @brief Root: the organizer's change of the runtime param named `name`, at any time of the session. Its own
     * value again costs nothing.
     * @throws std::runtime_error If no session is loaded, the game has no such param, `value` is out of its range, or
     * the timeline or the journal is full. Nothing is changed then.
     */
    void change(const std::string& name, std::uint32_t value, std::uint64_t local_ms) {
        for (const auto& param : runtime_params(local_ms)) {
            if (param.name != name)
                continue;

            if (value < param.bounds.min || value > param.bounds.max)
                throw std::runtime_error(name + " is from " + std::to_string(param.bounds.min) + " through " +
                                         std::to_string(param.bounds.max));

            if (value == param_value(param))
                return;

            const std::array<std::uint8_t, 4> widest{};
            const std::span args(widest.data(), bayou::value_width(param.bounds.max));

            if (!m_device.fits(param.type, args, param_reserve) || !m_session->change(param, value, local_ms))
                throw std::runtime_error("the session's timeline or the root's journal is full");

            return;
        }

        throw std::runtime_error("the game has no runtime param " + name);
    }

    /**
     * @brief Root of a game with a full root: the organizer's decision about a conflict (`PartialSession::decide`). See
     * docs/full-root.md.
     * @throws std::invalid_argument If no session is loaded or there is no such conflict.
     */
    void decide(DeviceId device, std::uint32_t when, shared::Decision decision, std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_partial)
            throw std::invalid_argument("no game with a full root is loaded");

        m_partial->decide(device, when, decision);
    }

    /// The game invariants that would not hold after that change; a warning, as those of a correction.
    std::vector<partial::Invariants::Violation> preview(std::span<const shared::Part> parts, std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        return m_partial ? m_partial->preview(parts) : std::vector<partial::Invariants::Violation>{};
    }

    /**
     * @brief Root: the game invariants that would not hold were device `device` corrected with `writes`
     * (`PartialSession::preview`); none under a partial root or for a card. The organizer is warned; the correction may
     * be issued all the same. See docs/full-root.md.
     * @throws std::invalid_argument If no session is loaded.
     * @throws std::runtime_error If the check itself fails: out of memory or time.
     */
    std::vector<partial::Invariants::Violation> preview(DeviceId device,
                                                        std::span<const partial::Correction::Write> writes,
                                                        std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_partial)
            throw std::invalid_argument("no game of the partial-root runtime is loaded");

        return m_partial->preview(device, writes);
    }

    /**
     * @brief A hardware event, by the name the device adapter knows it by, with its parameters; whether it became an
     * event. The hardware's own events arrive here through the handlers bound at construction.
     */
    bool input(const std::string& hardware_event, std::uint64_t local_ms, EventParameters parameters = {}) {
        m_now = local_ms;
        load();

        if (!m_session)
            return false;

        see_off(local_ms);
        bool applied = false;
        guard([&] { applied = m_session->input(hardware_event, local_ms, parameters); });
        // An input may change what the render reads outside the state: its `ctx`, which the handlers are given too.
        m_shown.reset();

        if (applied)
            ++_events;

        return applied;
    }

    /**
     * A message the network received, at its arrival time on the local clock. Its sender is the mesh's origin and the
     * devices it is for are the mesh's targets (none: everyone): frames carry neither (docs/radio.md). One that names
     * targets and not this device is not its; a gateway's mesh, which also delivers what is for the root on the
     * computer, hands this device such messages too.
     */
    void receive(const disnet::mesh::Received& message) {
        const auto id = [](const std::uint8_t* bytes) {
            DeviceId out = 0;

            for (const auto byte : std::span(bytes, device_id_bytes))
                out = out << 8 | byte;

            return out;
        };

        std::array<DeviceId, disnet::mesh::max_targets> targets{};
        const auto count = std::min(message.targets.size(), targets.size());

        for (std::size_t i = 0; i < count; ++i)
            targets[i] = id(message.targets.bytes.data() + i * disnet::mesh::target_bytes);

        const auto to = std::span<const DeviceId>(targets).first(count);

        if (!to.empty() && std::ranges::find(to, m_mac) == to.end())
            return;

        receive(id(message.id.origin.data()), message.payload, message.received_at_ms, message.rssi, to);
    }

    /**
     * Sender is the original transport sender, not the last relay hop. `rssi` is the frame's signal strength in dBm
     * when the radio measured it and the frame came straight from its sender; it tells how far a neighbor is. `to` are
     * the devices it is for, this one among them, or none for everyone.
     */
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                 std::optional<std::int8_t> rssi = std::nullopt, std::span<const DeviceId> to = {}) {
        m_now = local_ms;
        m_device.heard(local_ms);
        if (!air)
            m_airtime.flood().heard(local_ms, bytes.size());
        heard(sender, local_ms);

        if (!bytes.empty() && Replicator::handles(bytes[0])) {
            // A neighbour not heard for a while compares registers with this device soon, not at the next Trickle
            // turn, which may be 2 s away.
            if (bytes[0] == Replicator::advertise_magic) {
                const auto peer = m_replicator._peers.find(sender);

                if (peer == m_replicator._peers.end() || local_ms >= peer->second.heard_ms + met_after_ms)
                    m_device.met(local_ms);
            }

            m_replicator.receive(sender, bytes, local_ms);
            return;
        }

        if (!bytes.empty() && bytes[0] == JoinFrame::tag) {
            if (const auto frame = JoinFrame::read(bytes))
                join(sender, *frame, local_ms);

            return;
        }

        if (!bytes.empty() && bytes[0] == LinkFrame::tag) {
            if (const auto frame = LinkFrame::read(bytes); frame && frame->concerns(m_mac))
                linked(sender, *frame);

            return;
        }

        if (!bytes.empty() && bytes[0] == GuestFrame::tag) {
            if (const auto frame = GuestFrame::read(bytes); frame && m_is_root && m_device.state().admission(sender)) {
                if (frame->card == 0) {
                    m_guests.erase(sender);
                } else {
                    // A card lies on one reader: the last to say so.
                    std::erase_if(m_guests, [&](const auto& guest) { return guest.second.frame.card == frame->card; });
                    m_guests[sender] = {.frame = *frame, .at_ms = local_ms};
                    load();

                    if (m_partial)
                        guard([&] { m_partial->prepared(frame->card, frame->corrected); });
                }
            }

            return;
        }

        if (!bytes.empty() && (bytes[0] == detail::register_magic || bytes[0] == RegisterSummary::tag)) {
            m_device.receive(bytes, local_ms, sender);
            return;
        }

        if (!bytes.empty() && bytes[0] == UplinkFrame::tag)
            answer_stale(bytes, local_ms);

        load();

        if (m_session)
            guard([&] { m_session->receive(sender, bytes, local_ms, rssi, to); });
    }

    /// Does what is due, then sends what the airtime budget allows.
    void poll(std::uint64_t local_ms) {
        m_now = local_ms;

        // The journal keeps the class stored on it, should a power cut have come before the firmware stored it too.
        if (const auto& relinked = m_device.relinked(); !m_is_root && relinked && *relinked != m_stored)
            store_class(*relinked);

        rehash(local_ms);
        follow_register();
        tell_again(local_ms);
        m_replicator.update(local_ms);

        // A library with no room for the setup or the game the register names: this device cannot play the session.
        if (const auto& full = m_replicator.full(); !full.empty() && !m_error)
            fail(Error::StorageFull, "library full: " + full);

        m_device.poll(local_ms);
        load();
        follow_schedule(local_ms);

        if (m_device.full() && !m_error && m_session)
            fail(Error::StorageFull, m_device._error);

        if (m_joining && m_joiner.unanswered())
            m_problem = "waiting for the root";

        see_off(local_ms);

        if (m_session)
            guard([&] { m_session->poll(local_ms); });

        if (!m_hardware.guest())
            m_card = {};

        m_card.session = static_cast<std::uint32_t>(m_device.state().session);
        m_card.corrected = m_partial && m_card.card ? m_partial->prepared(m_card.card) : 0;
        m_guest_sender.now(m_card, local_ms);

        // The root answers everyone it admitted, so its budget grows with them (docs/radio.md).
        if (m_is_root)
            m_airtime.serve(m_device.state().admitted.size());

        hear_air(local_ms);
        m_airtime.poll(local_ms);
    }

    /// A neighbour whose advertisement comes after this long without one is met anew (`Device::met`).
    static constexpr std::uint64_t met_after_ms = 10'000;

    /// The shortest delay a render may ask for until its next frame: the firmware's loop, which runs `tick`.
    static constexpr std::uint32_t frame_floor_ms = 20;

    /**
     * @brief One render tick: the render if it is due (`due`), or, while a hard error stops the game, the error instead,
     * and once when it is over, none. The render does not run during one: for several hard errors it cannot.
     */
    void tick(std::uint64_t local_ms) {
        // A hardware that can show a warning beside the game is given each new one, and an empty one when it is over.
        if constexpr (requires(H& hardware, std::string_view text) { hardware.warning(text); }) {
            if (auto now = warning(); now != m_warned) {
                m_warned = std::move(now);
                m_hardware.warning(m_warned);
            }
        }

        if (const auto failed = error()) {
            m_hardware.error(failed);
            m_erred = true;
            m_shown.reset();
            m_done = false;
            return;
        }

        if (std::exchange(m_erred, false))
            m_hardware.error(std::nullopt);

        if (const auto event = due(local_ms))
            render(local_ms, *event);
    }

    /**
     * @brief Run one visit of a card to this host: the card's class executes `input` against the card's state.
     *
     * While paused no event runs; from the session's first start on a card is still provisioned. In labelling mode the
     * card's persistent page is written instead, and no game runs. Both kinds of session host guests (`Session::visit`). See docs/cards.md.
     */
    bayou::Host::Visit visit(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) {
        const auto id = bayou::CardStore::id(card).value_or(0);

        // For the organizer, which card is here; its persistent page is read once.
        if (m_card.card != id) {
            m_card = {.session = m_card.session, .card = id};
            bayou::CardStore::read_label(card, m_card.label);
        }

        auto result = m_label ? write_label(card) : bayou::Host::Visit{};

        if (!m_label) {
            load();

            if (m_session)
                guard([&] { result = m_session->visit(card, input, local_ms); });
        }

        using Outcome = bayou::Host::Visit::Outcome;

        if (result.class_id != 0 && result.outcome != Outcome::Rejected)
            m_card.class_index = static_cast<std::uint8_t>(result.class_id - 1);

        // Visits between two renders are one to the renderer, refused only if all of them were.
        const auto applied = result.outcome == Outcome::NoEvent && m_done && m_visited && m_visited->id == result.id() &&
                             m_visited->refused.empty();
        m_visited = Guest{.type = GuestType::Card,
                          .id = result.id(),
                          .refused = applied ? std::string_view{} : result.refused()};

        m_done = result.outcome != Outcome::NotCommitted && result.outcome != Outcome::Ambiguous;
        return result;
    }

    /**
     * @brief Labelling mode: each card a visit reads gets `next` on its persistent page, its marking one more than the
     * last card's; none ends the mode. Needs no session. See docs/storage.md.
     */
    void label(std::optional<bayou::CardLabel> next) {
        m_label = next;
    }

    /// The loaded session of a game with a partial root, or null: its plays, timeline events and carrier, for diagnostics
    /// and tests.
    const PartialSession* partial() const {
        return m_partial;
    }

    /// This device's own class, whose layouts read its records; nothing before a session loads.
    const bayou::SessionGame* game() const {
        return m_partial ? m_partial->game() : nullptr;
    }

    /// Other devices' frames this resident carries in a full-root session; see docs/radio.md.
    const bayou::Relay& relay() const {
        static const bayou::Relay closed;
        const auto* relay = m_partial ? m_partial->relay() : nullptr;
        return relay ? *relay : closed;
    }

    /// Publications of this session: tables and counters; see docs/full-root.md.
    const bayou::PublicationTraffic& publications() const {
        static const bayou::PublicationTraffic closed;
        return m_partial ? m_partial->publications() : closed;
    }

    /**
     * @brief Runs the render now for `event`, as `tick` does when it is due; tests and tools call it directly. Returns
     * the delay until the frame it asked for, which `tick` then runs; nothing if it waits for an event or no session
     * runs here.
     *
     * The render reads the guest the hardware says is on its reader, as the last `visit` read it, and is told the ms
     * since its last render in this run. See docs/screens.md.
     */
    std::optional<std::uint32_t> render(std::uint64_t local_ms, RenderEvent event = {}) {
        m_now = local_ms;
        const auto shown = guest();
        const auto dt = m_rendered_at && local_ms >= *m_rendered_at ? local_ms - *m_rendered_at : 0;
        std::optional<std::uint32_t> delay;

        if (m_session) {
            ++_renders;
            guard([&] {
                delay = m_session->render(local_ms, shown, event,
                                          static_cast<std::uint32_t>(std::min<std::uint64_t>(dt, UINT32_MAX)));
            });
        }

        m_rendered_at = local_ms;
        m_frame_at = delay ? std::optional(local_ms + std::max(*delay, frame_floor_ms)) : std::nullopt;
        return m_session ? delay : std::nullopt;
    }

    /// The device's own state as `name=value` pairs, for the console's `state`; empty if it plays no part.
    std::string state_text() {
        std::string out;

        if (m_session)
            guard([&] { out = m_session->state_text(m_now); });

        return out;
    }

    Status status() const {
        const auto& control = m_device.state();
        if (!control.seq)
            return Status::Idle;

        return control.session == m_loaded_session && control.root == m_loaded_root ? m_status : Status::Waiting;
    }

    /**
     * Stops the loaded session with a hard error found outside it, e.g. a failed allocation on another task that the
     * firmware's allocation-failure callback saw. Nothing if no session is loaded or one already stopped.
     */
    void stop(Error error, std::string problem) {
        if (m_session && !m_error)
            fail(error, std::move(problem));
    }

    /**
     * @brief The hard error that stops the game on this device until a new session, if any; `problem` says why.
     */
    std::optional<Error> error() const {
        if (m_device.full())
            return Error::StorageFull;

        return m_error;
    }

    /**
     * @brief Why no part is played here, or empty: the text of a hard error, or a state that is none (waiting for
     * an object, unassigned).
     */
    std::string problem() const {
        // A full journal first: it stops input whatever else is wrong.
        if (!m_device._error.empty())
            return m_device._error;

        if (!m_problem.empty())
            return m_problem;

        return m_session ? m_session->problem() : std::string{};
    }

    /**
     * @brief What the organizer should know while the game goes on, or empty: not a hard error, the session renders and
     * takes input as before. On a device, that its copy of the setup is not the root's, or that the root's session is of
     * another format version; on the root, its own warnings, such as refused timeline events (docs/sessions.md).
     */
    std::string warning() const {
        const auto& control = m_device.state();
        std::string out;

        if (!m_is_root && m_loaded_setup && control.setup_hash && *m_loaded_setup != control.setup_hash)
            out = "setup " + std::to_string(control.setup) + " differs from the root's: bring the device to the root";

        if (const auto session = m_session ? m_session->warning() : std::string{}; !session.empty())
            out += (out.empty() ? "" : "; ") + session;

        if (const auto& foreign = m_device.foreign(); !foreign.empty())
            out += (out.empty() ? "" : "; ") + foreign;

        return out;
    }

    /// Use when offering games on this root. Peers may still cache and play games with a full root.
    bool can_host(std::uint64_t game_id) const {
        if (!m_library.contains(game_id))
            return false;

        return can_host(decode_package_index(m_library.package_source(game_id)));
    }

    Library& library() {
        return m_library;
    }

    const Replicator& replicator() const {
        return m_replicator;
    }

    Device& device() {
        return m_device;
    }

    /// Every frame this resident sends, counted per source.
    const Airtime& airtime() const {
        return m_airtime;
    }

    /// The same, to configure its flood TTL (`Airtime::flood`).
    Airtime& airtime() {
        return m_airtime;
    }

  private:
    /**
     * A device's join, toward the root until the root answers it. The first goes within `spread_ms`, at random, so that
     * a hundred devices that hear of a session at once do not join at once. Each later one waits twice as long as the
     * one before, from `period_ms` up to `slow_ms`, and up to half as long again, at random. Each join sent again is a
     * failed delivery for the flood TTL, which adapts while the device joins, as an uplink's retries are. A device
     * without a class says by the same frame that it waits for one, ever less often, as nothing answers that until the
     * organizer links it.
     */
    class Joiner final : public Airtime::Source {
      public:
        static constexpr std::uint64_t period_ms = 2000;
        static constexpr std::uint64_t slow_ms = 60'000;
        static constexpr std::uint64_t first_wait_ms = 10'000;
        static constexpr std::uint64_t longest_wait_ms = 60'000;
        static constexpr std::uint64_t spread_ms = 4000;

        explicit Joiner(Node& node) : m_node(node) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            if (m_node.status() == Status::Unassigned) {
                // Those that begin to wait at once, for a new session, speak one after another.
                if (std::exchange(m_begins, false))
                    m_waits_next = local_ms + m_node.m_random() % spread_ms;

                if (local_ms < m_waits_next)
                    return std::nullopt;

                m_waits_next = local_ms + m_wait_ms + m_node.m_random() % spread_ms;
                m_wait_ms = std::min(2 * m_wait_ms, longest_wait_ms);
                return frame(JoinFrame::no_class, Admission::no_row, output);
            }

            if (!m_node.m_joining || m_node.m_admitted)
                return std::nullopt;

            if (!m_next) {
                m_next = local_ms + m_node.m_random() % spread_ms;
                m_join_wait_ms = period_ms;
            }

            if (local_ms < *m_next)
                return std::nullopt;

            // Slow tries are too rare to raise the TTL again, so each starts it over.
            if (unanswered())
                m_node.m_airtime.flood().adapt(true);
            else if (m_tries)
                m_node.m_airtime.flood().missed(local_ms);

            ++m_tries;
            m_next = local_ms + m_join_wait_ms + m_node.m_random() % (m_join_wait_ms / 2);
            m_join_wait_ms = std::min(2 * m_join_wait_ms, slow_ms);

            return frame(m_own.class_index, m_own.row, output);
        }

        /// Joins as `own` from now on, as a new session's first try.
        void start(const Admission& own) {
            m_own = own;
            m_next.reset();
            m_tries = 0;
        }

        /// Asks again within `spread_ms`, and then as often as at first.
        void again() {
            m_next.reset();
        }

        /// Waits for a class from now on.
        void wait() {
            m_begins = true;
            m_wait_ms = first_wait_ms;
        }

        /// The waits have grown to `slow_ms`: the root is off or too far.
        bool unanswered() const {
            return m_tries && m_join_wait_ms >= slow_ms;
        }

        /// The class it joins with.
        const Admission& own() const {
            return m_own;
        }

      private:
        Node& m_node;
        Admission m_own{};
        std::optional<std::uint64_t> m_next; ///< Empty until the first try of a session is scheduled.
        std::uint64_t m_waits_next = 0;           ///< When it next says that it waits for a class.
        std::size_t m_tries = 0;
        std::uint64_t m_join_wait_ms = period_ms; ///< The wait after the next try.
        bool m_begins = false; ///< It has not said yet that it waits.
        std::uint64_t m_wait_ms = first_wait_ms;

        Airtime::Frame frame(std::uint8_t class_index, std::uint8_t row, std::span<std::uint8_t> output) const {
            const auto bytes = JoinFrame{.session = static_cast<std::uint32_t>(m_node.m_device.state().session),
                                         .class_index = class_index,
                                         .row = row,
                                         .stored = !m_node.stored().empty(),
                                         .fresh = m_node.fresh(),
                                         .type = m_node.m_device_type,
                                         .name = m_node.m_replicator.identifier(),
                                         .marker = m_node.m_replicator.marker()}
                                   .encode();
            std::copy(bytes.begin(), bytes.end(), output.begin());
            return {.bytes = bytes.size(), .nearby = false};
        }
    };

    /// Root: the loaded session's setup, the root's notes of it, and its game.
    struct Current {
        std::uint32_t session = 0;
        std::uint64_t version = 0; ///< The library's.
        Setup setup;
        Notes notes;
        PackageIndex index;
    };

    /// What the root heard from a device that joined or waits.
    struct Heard {
        std::string type;
        std::string name;
        std::uint64_t at_ms = 0;
        std::uint64_t waiting_session = 0; ///< The session it last waited in, or 0.
        bool stored = false;               ///< Its last join said that it has a class stored on it.
        Marker marker{};
    };

    /// The card on a device's reader as the root heard.
    struct HeardGuest {
        GuestFrame frame;
        std::uint64_t at_ms = 0;
    };

    H& m_hardware;
    HardwareSensors<H> m_sensors; ///< The hardware's physical side, which a partial-root session polls.
    std::uint64_t m_mac;
    bool m_is_root;
    RootType m_root_capability;
    std::string m_device_type;
    std::string m_class_name; ///< The class it declares.
    std::string m_stored;     ///< The class the organizer stored on it, or empty.
    std::function<std::uint64_t()> m_random;
    std::uint32_t m_loaded_session = 0; ///< The session that m_status describes, with its root.
    std::uint64_t m_loaded_root = 0;
    Status m_status = Status::Idle;
    /// Library version of the last attempt that waited, and whether the root had answered this device then.
    std::optional<std::pair<std::uint64_t, bool>> m_attempted;
    bool m_joining = false;    ///< This device passed its own checks and tells the root its class.
    bool m_admitted = false;   ///< The root answered its join with its class.
    bool m_changed_class = false; ///< Its class changed since it booted: it joins again whatever it kept.
    std::uint32_t m_owner = 0; ///< Its owner number from the root's answer.
    std::optional<Admission> m_own; ///< The class and row it plays in the loaded session, once it knows them.
    std::optional<std::uint64_t> m_loaded_setup; ///< The hash of the setup copy the loaded session read.
    std::string m_warned; ///< The warning the hardware was last given.
    std::string m_played;      ///< The class it plays in the loaded session, once it has begun to.
    std::string m_problem;
    std::optional<Error> m_error; ///< The hard error that stopped the session `m_loaded_session`.
    std::uint64_t m_now = 0;      ///< The latest local time this device was given, for hardware events.
    AirHeard m_air{};             ///< What the radio had heard at the last poll (`air`).
    std::optional<Guest> m_visited; ///< What the last `visit` read of the guest on the reader, until it leaves.
    bool m_done = false;            ///< A visit finished since the last render: the next is a `"guestDone"` event.
    bool m_erred = false;           ///< The hardware shows a hard error.
    std::optional<std::uint64_t> m_rendered_at; ///< When the render last ran in this run.
    std::optional<std::uint64_t> m_frame_at;    ///< When the frame the render asked for is due.

    /// What the render read when it last ran, for `due`; none before the first, after an input, a hard error or a new
    /// session.
    struct Shown {
        bool paused = false;
        bool provisioning = false;
        std::optional<Guest> guest;
        std::vector<std::uint8_t> view;
        std::uint32_t failures = 0; ///< The session's failed trades shown.
    };

    std::optional<Shown> m_shown;
    std::optional<bayou::CardLabel> m_label; ///< Labelling mode: what the next card's persistent page gets.
    std::optional<std::tuple<std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t>> m_followed; ///< Session, root, setup hash and library version last pinned.
    Library m_library;
    Replicator m_replicator;
    Device m_device;
    Airtime m_airtime;
    Joiner m_joiner{*this};
    LinkSender m_link_sender;
    GuestSender m_guest_sender;
    GuestFrame m_card{}; ///< The card on this device's reader, as visits read it.
    std::map<DeviceId, HeardGuest> m_guests; ///< Root: by host, of admitted devices only.
    std::map<DeviceId, Heard> m_heard;
    std::uint64_t m_tell_again_at = 0; ///< Root: when `tell_again` looks next.
    std::map<DeviceId, std::uint64_t> m_answered_at; ///< Root: when `answer_stale` last answered each device.
    mutable std::optional<Current> m_current;
    // Declared last so it is destroyed first: the session borrows the library, the device, its journal and the airtime.
    std::unique_ptr<Session> m_session;
    PartialSession* m_partial = nullptr; ///< m_session, for what only `PartialSession` offers.

    /// A guest has left once the reader reports none: it is no neighbor, and its host's `onLeave` runs (docs/cards.md).
    void see_off(std::uint64_t local_ms) {
        if (m_session && !m_hardware.guest())
            guard([&] { m_session->left(local_ms); });
    }

    /// The guest on the reader as the renderer learns of it: what the last visit read of it, once one did.
    std::optional<Guest> guest() {
        const auto present = m_hardware.guest();

        // What the last visit read belongs to the guest on the reader; once none is, it is forgotten.
        if (!present || (m_visited && m_visited->type != *present))
            m_visited.reset();

        if (!present)
            return std::nullopt;

        return m_visited.value_or(Guest{.type = *present, .id = std::nullopt, .refused = {}});
    }

    /**
     * Why the render runs at `local_ms`, if it does: a visit finished, a trade this device started failed, what it reads
     * changed (the session, the pause, provisioning, the guest, the state, an input since, or what it read of values of the
     * game or neighbors it heard), or the frame it asked for
     * came due. What it reads is compared, never what it drew. A failed trade renders at the next call after a visit's
     * end; of several between two calls, the last.
     */
    std::optional<RenderEvent> due(std::uint64_t local_ms) {
        const auto view = m_session ? m_session->view() : std::span<const std::uint8_t>{};

        const auto paused = !m_device.active();
        const auto provisioning = m_device.provisioning();
        const auto guest = this->guest();
        const auto changed = !m_shown || m_shown->paused != paused || m_shown->provisioning != provisioning ||
                             m_shown->guest != guest || !std::ranges::equal(m_shown->view, view) ||
                             heard_changed(local_ms);
        const auto done = std::exchange(m_done, false);
        const auto failures = m_session ? m_session->failures() : 0;
        const auto failed = m_shown && failures > m_shown->failures;
        const auto frame = m_frame_at && local_ms >= *m_frame_at;

        if (!done && !failed && !changed && !frame)
            return std::nullopt;

        const auto shown = done && m_shown ? m_shown->failures : failures;
        m_shown = Shown{.paused = paused, .provisioning = provisioning, .guest = guest, .view = {view.begin(), view.end()},
                        .failures = shown};
        using Kind = RenderEvent::Kind;

        if (done)
            return RenderEvent{._kind = Kind::GuestDone};

        if (failed) {
            const auto trade = m_session ? m_session->last_failure() : std::nullopt;
            return RenderEvent{._kind = Kind::TradeFailed, ._trade = trade.value_or(FailedTrade{})};
        }

        return RenderEvent{._kind = changed ? Kind::Changed : Kind::Frame};
    }

    /// Whether anything else the last render read changed: values of the game or neighbors it heard (`Session::heard_changed`).
    bool heard_changed(std::uint64_t local_ms) {
        bool out = false;

        if (m_session)
            guard([&] { out = m_session->heard_changed(local_ms); });

        return out;
    }

    /// Before every command naming a session.
    void authorize_root_session(const Register& control) const {
        require_objects(control);
        const auto index = decode_package_index(m_library.package_source(control.game));
        check_root_session(control, index, decode_setup(m_library.read(setup_id(control.setup))));
    }

    void check_root_session(const Register& control, const PackageIndex& index, const Setup& setup) const {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (control.root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        if (!supports_root(m_root_capability, control.root_type))
            throw std::runtime_error("session requires a full root");

        if (!can_host(index))
            throw std::runtime_error("game requires a full root");

        require_none(validate_setup(index, setup));
    }

    bool can_host(const PackageIndex& index) const {
        return m_is_root && supports_root(m_root_capability, index.required_root);
    }

    /// Root: the loaded session is this device's to command.
    void require_session() const {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (!m_device.state().seq || m_device.state().root != m_mac)
            throw std::runtime_error("no session is loaded");
    }

    /// Root: the last change of a param, or its start value.
    std::uint32_t param_value(const bayou::RuntimeParam& param) const {
        auto out = param.start;

        for (const auto& entry : m_device.state().timeline._entries) {
            if (entry.type == param.type)
                out = static_cast<std::uint32_t>(bayou::load_value(
                    entry.args, {.width = static_cast<std::uint8_t>(std::min<std::size_t>(entry.args.size(), 4))}));
        }

        return out;
    }

    /// Root: the loaded session's.
    std::span<const bayou::RuntimeParam> runtime_params(std::uint64_t local_ms) {
        require_session();
        m_now = local_ms;
        load();

        if (!m_session)
            throw std::runtime_error("the game does not run here" + (m_problem.empty() ? "" : ": " + m_problem));

        return m_session->runtime_params();
    }

    /// Whether the library holds the setup and the game of `control`'s session.
    bool has_objects(const Register& control) const {
        return m_library.contains(setup_id(control.setup)) && m_library.contains(control.game);
    }

    /// @throws std::runtime_error Naming the setup or the game of `control`'s session that the library lacks, as after
    /// `wipelib` on a root with a session.
    void require_objects(const Register& control) const {
        if (!m_library.contains(setup_id(control.setup)))
            throw std::runtime_error("setup " + std::to_string(control.setup) + " is not in the library");

        if (!m_library.contains(control.game))
            throw std::runtime_error("game " + detail::hex_number(control.game, 16) + " is not in the library");
    }

    /// Root: worked out once, until the session or the library changes, as the organizer's list asks at every line.
    const Current& current() const {
        require_session();
        const auto& control = m_device.state();

        if (m_current && m_current->session == control.session && m_current->version == m_library._version)
            return *m_current;

        m_current.reset();
        require_objects(control);
        Current out{.session = control.session,
                    .version = m_library._version,
                    .setup = decode_setup(m_library.read(setup_id(control.setup))),
                    .notes = {.setup = control.setup},
                    .index = decode_package_index(m_library.package_source(control.game))};

        if (m_library.contains(notes_id(control.setup)))
            out.notes = decode_notes(m_library.read(notes_id(control.setup)));

        return m_current.emplace(std::move(out));
    }

    /**
     * Root: a device's type, persistent name, when it was heard, and its colour and marking, from its joins, else from
     * its advertisements.
     */
    std::tuple<std::string, std::string, std::optional<std::uint64_t>, Marker> known(DeviceId id) const {
        if (const auto heard = m_heard.find(id); heard != m_heard.end())
            return {heard->second.type, heard->second.name, heard->second.at_ms, heard->second.marker};

        if (const auto peer = m_replicator._peers.find(id); peer != m_replicator._peers.end())
            return {peer->second.device_type, peer->second.identifier, peer->second.heard_ms, peer->second.marker};

        return {};
    }

    /// Root: tells a device in its reach its class, or that it has none any more.
    void tell(DeviceId id, const std::string& class_name) {
        m_link_sender.send({.session = m_device.state().session,
                            .id = id,
                            .what = class_name.empty() ? LinkFrame::What::Unlink : LinkFrame::What::Link,
                            .class_name = class_name});
    }

    /// Root: the session's setup was stored anew under its number; the register names the new copy from now on.
    void rehash(std::uint64_t local_ms) {
        const auto& control = m_device.state();
        const auto id = setup_id(control.setup);

        if (!m_is_root || !control.seq || control.root != m_mac || !m_library.contains(id) ||
            m_library.content_hash(id) == control.setup_hash)
            return;

        if (m_device.rehash(m_library.content_hash(id), local_ms))
            push(local_ms);
    }

    static constexpr std::uint64_t tell_again_ms = 6000;   ///< How often the root tells again what was not heard.
    static constexpr std::uint64_t heard_lately_ms = 120'000; ///< Only to a device heard since.

    /**
     * Root: tells again, until it hears that each arrived, the class it stored on a device in its reach that is not
     * admitted with it, and that a device has none any more which last joined with one stored on it. Only a join says
     * that a device heard: a device that is told what it has already joins again.
     */
    void tell_again(std::uint64_t local_ms) {
        const auto& control = m_device.state();

        // Without its session's setup and game, it knows no classes to tell; it waits for them (`attempt`).
        if (!m_is_root || !control.seq || control.root != m_mac || local_ms < m_tell_again_at || !has_objects(control))
            return;

        m_tell_again_at = local_ms + tell_again_ms;
        const auto& [number, version, setup, notes, index] = current();
        const auto lately = [&](std::optional<std::uint64_t> heard) {
            return heard && *heard <= local_ms && local_ms - *heard < heard_lately_ms;
        };

        for (const auto& said : notes.devices) {
            if (!said.link || said.link->empty() || !lately(std::get<2>(known(said.id))))
                continue;

            const auto* admission = control.admission(said.id);

            if (!admission || admission->class_index >= index.classes.size() ||
                index.classes[admission->class_index].name != *said.link)
                tell(said.id, *said.link);
        }

        for (const auto& [id, heard] : m_heard) {
            const auto* said = notes.device(id);

            if (heard.stored && lately(heard.at_ms) && !(said && said->link && !said->link->empty()))
                tell(id, {});
        }
    }

    /// Root: answers a device's join: it admitted the device with that class, as that owner.
    void answer(DeviceId id, std::uint8_t class_index) {
        const auto& control = m_device.state();
        m_link_sender.send({.session = control.session,
                            .what = LinkFrame::What::Joined,
                            .joined = {{.id = id, .class_index = class_index, .owner = control.owner(id)}}});
    }

    /**
     * Root: a device's uplink frame that names an older owner number than its latest admission's comes from a device
     * that missed the answer to its latest join, or kept an older one: it is answered again, once in a while.
     */
    void answer_stale(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        const auto& control = m_device.state();

        if (!m_is_root || !control.seq || control.root != m_mac)
            return;

        const auto frame = UplinkFrame::read(bytes);
        const auto* admission = frame && frame->session == control.session ? control.admission(frame->owner) : nullptr;

        if (!admission || frame->epoch == 0 || frame->epoch >= admission->owner)
            return;

        auto& at = m_answered_at[frame->owner];

        if (at && local_ms < at + tell_again_ms)
            return;

        at = local_ms;
        answer(frame->owner, admission->class_index);
    }

    /// A device: the root's word for it.
    void linked(std::uint64_t sender, const LinkFrame& frame) {
        if (frame.what == LinkFrame::What::Blink) {
            if (on_blink)
                on_blink();

            return;
        }

        const auto& control = m_device.state();

        if (m_is_root || !control.seq || frame.session != control.session || sender != control.root)
            return;

        load();

        if (frame.what == LinkFrame::What::Joined) {
            // Its first answer while it joins; later, only a newer owner number for the same class: the root admitted
            // it again, and an older answer still on its way says nothing.
            const auto* answer = frame.answer(m_mac);

            if (!answer || !m_own || answer->class_index != m_own->class_index ||
                (m_admitted ? answer->owner <= m_owner : !m_joining))
                return;

            m_admitted = true;
            m_owner = answer->owner;
            // Kept with the register, so that after a reboot it plays without asking again.
            auto own = *m_own;
            own.owner = answer->owner;
            m_device.admit(own);
            stop_joining();
            m_attempted.reset();

            if (m_status == Status::Loaded)
                m_problem.clear();

            if (m_session)
                m_session->admitted(answer->owner);

            load();
            return;
        }

        // Told again after its class did not fit, it tries again. Told what it has already, it joins again, which
        // tells the root that it heard; told again while the root has not answered, it is near the root now, and asks
        // it again soon.
        if (stored() == frame.class_name && m_error != Error::Setup) {
            const auto unanswered = m_joining && !m_admitted;
            rejoin();

            if (unanswered)
                m_joiner.again();

            return;
        }

        const auto again = m_played.empty() || m_played != played_with(frame.class_name);

        // The journal first, then the firmware's storage: after a power cut between the two, the journal's word counts.
        if (again ? !begin_again(frame.class_name) : !m_device.relink(frame.class_name))
            return fail(Error::StorageFull, m_device._error);

        store_class(frame.class_name);

        if (!again)
            rejoin();
    }

    /// The class the organizer stored on this device, or empty: what its journal says, if its class changed in this
    /// session, else what the firmware keeps.
    const std::string& stored() const {
        const auto& relinked = m_device.relinked();
        return !m_is_root && relinked ? *relinked : m_stored;
    }

    /// Its journal started over in this session and the root has not admitted it since: it needs a new owner number.
    bool fresh() const {
        return !m_is_root && m_device.relinked() && !m_device.state().admission(m_mac);
    }

    /// The class it would play in the loaded session with `stored` stored on it; empty if it does not know yet.
    std::string played_with(const std::string& stored) const {
        const auto& control = m_device.state();

        if (!m_library.contains(setup_id(control.setup)) || !m_library.contains(control.game))
            return {};

        const auto index = decode_package_index(m_library.package_source(control.game));

        if (!stored.empty() && index.find_class(stored))
            return stored;

        // Its row depends on the class stored on it too: not the one it has now.
        const auto setup = decode_setup(m_library.read(setup_id(control.setup)));
        const auto row = setup.linked_row(m_mac, m_replicator.identifier(), m_replicator.marker(), stored);
        return played_class(row ? setup.row(*row) : nullptr, m_class_name);
    }

    /// A device that plays: it joins again with its class, and the root answers with the admission it has.
    void rejoin() {
        if (m_is_root || !m_own || m_status != Status::Loaded)
            return;

        m_admitted = false;

        if (!std::exchange(m_joining, true)) {
            m_joiner.start(*m_own);
            m_airtime.flood().adapt(true);
        }
    }

    /// The class the organizer stored on this device is its own from now on, also after a reboot; none when taken away.
    void store_class(const std::string& class_name) {
        m_stored = class_name;

        if (on_link)
            on_link(class_name);
    }

    /**
     * Its class is settled anew, also after one it could not join with: what it played of the session so far is
     * dropped, and its journal starts over, so that it plays its class from the start (docs/sessions.md). `stored` is
     * the class the organizer stored on it now, which the journal keeps. False if the journal refused it.
     */
    bool begin_again(const std::string& stored) {
        const auto had = !m_played.empty();
        m_changed_class = true;
        unload();
        m_played.clear();
        stop_joining();
        m_attempted.reset();
        m_admitted = false;
        m_owner = 0;
        m_own.reset();
        m_card.class_index = GuestFrame::no_class;

        // Shared values are the game's, whatever the class: its writes and the root's last answer go on with it, so
        // that it numbers its writes on and still sends those not counted. So are its requests to a partial root, which
        // the root numbers by device: the ones not acknowledged, or else the newest, go on, so that it numbers its
        // requests on and still sends those not applied. The newest, sent again, is a repeat the root acknowledges.
        std::vector<std::vector<std::uint8_t>> carried;
        std::vector<std::vector<std::uint8_t>> requests;
        std::vector<std::uint8_t> answer;
        const auto unsynced = m_device.journal().log().get_unsynced();

        if (had)
            m_device.journal().records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t index) {
                if (bytes[0] == partial::LocalRecords::write_kind)
                    carried.emplace_back(bytes.begin(), bytes.end());
                else if (bytes[0] == partial::LocalRecords::answer_kind)
                    answer.assign(bytes.begin(), bytes.end());
                else if (bytes[0] == partial::LocalRecords::request_kind &&
                         partial::LocalRecords::request<partial::Outbox::Request>(bytes).type != partial::Report::type) {
                    if (requests.empty() || !unsynced || index < *unsynced)
                        requests.clear();

                    requests.emplace_back(bytes.begin(), bytes.end());
                }

                return true;
            });

        if (!answer.empty())
            carried.insert(carried.begin(), std::move(answer));

        if (had ? !m_device.begin_again(stored) : !m_device.relink(stored))
            return false;

        for (const auto& record : carried) {
            if (!m_device.journal().append(record))
                return false;
        }

        for (const auto& record : requests) {
            if (!m_device.journal().append(record, true))
                return false;
        }

        if (m_error == Error::Setup || m_status == Status::Invalid) {
            m_error.reset();
            m_status = Status::Waiting;
        }

        if (!m_error)
            settle(Status::Waiting, "");

        return true;
    }

    /// The class this device plays in this game: the root plays the game itself; a device the class the organizer
    /// stored on it if the game has it, else its row's, else the one it declares.
    std::string own_class(const PackageIndex& index, const Setup& setup) const {
        const auto game = std::ranges::find(index.classes, true, &PackageIndex::Class::root);

        if (m_is_root && game != index.classes.end())
            return game->name;

        if (!m_is_root && !stored().empty() && index.find_class(stored()))
            return stored();

        return played_class(own_row(setup), m_class_name);
    }

    /// The class this device plays by this setup, before it has the game: one stored on it, else its row's, else its own.
    std::string own_class(const Setup& setup) const {
        if (!m_is_root && !stored().empty())
            return stored();

        return played_class(own_row(setup), m_class_name);
    }

    /// Binds each of the hardware's events, so that it reaches the device adapter by its name.
    template <typename... Events>
    void bind(const utility::type_list::type<Events...>*) {
        (bind_event<Events>(), ...);
    }

    template <typename Event>
    void bind_event() {
        auto handler = [this](const Event& event) {
            if constexpr (ParameterizedEvent<Event>) {
                const auto parameters = event.parameters();
                input(std::string(events::event_name<Event>()), m_now, EventParameters(parameters));
            } else {
                input(std::string(events::event_name<Event>()), m_now);
            }
        };

        if constexpr (requires { m_hardware.template on<Event>(handler); })
            m_hardware.template on<Event>(handler);
        else
            m_hardware.template registerHandler<Event>(handler);
    }

    /**
     * Runs a step of the loaded session. Whatever it throws stops the session as a hard error: its own code if it knows one,
     * `Error::Memory` for a failed allocation, else `Error::Internal`; so does a session that reports one.
     */
    template <typename Step>
    void guard(Step&& step) {
        try {
            step();
        } catch (const HardError& failure) {
            fail(failure.code(), failure.what());
            return;
        } catch (const std::bad_alloc& failure) {
            fail(Error::Memory, failure.what());
            return;
        } catch (const std::exception& failure) {
            fail(Error::Internal, failure.what());
            return;
        }

        if (m_session) {
            if (const auto failed = m_session->error())
                fail(*failed, m_session->problem());
        }
    }

    /// Stops the game on this device until a new session: the session is unloaded, so nothing is input, sent or acknowledged.
    void fail(Error error, std::string problem) {
        m_error = error;

        if (on_failure)
            on_failure(error, m_loaded_session, problem);

        unload();
        settle(error == Error::Setup ? Status::Invalid : Status::Failed, std::move(problem));
    }

    /**
     * @throws std::runtime_error Listing every problem of the setup.
     */
    static void require_none(const std::vector<SetupProblem>& problems) {
        std::string errors;

        for (const auto& problem : problems) {
            errors += errors.empty() ? "invalid setup: " : "; ";
            errors += problem.describe();
        }

        if (!errors.empty())
            throw std::runtime_error(errors);
    }

    /// The setup's problems for this root, its own class's included.
    std::vector<SetupProblem> root_problems(const PackageIndex& index, const Setup& setup) const {
        const auto played = own_class(index, setup);
        auto out = validate_setup(index, setup);

        if (!played.empty())
            std::ranges::move(join_problems(index, m_mac, m_mac, own_row(setup), m_device_type, played),
                              std::back_inserter(out));

        return out;
    }

    /// Fetch and keep everything reachable from the register: its setup and game, which only the root serves.
    void follow_register() {
        const auto& control = m_device.state();
        const std::tuple state{control.session, control.root, control.setup_hash, m_library._version};

        if (control.seq == 0 || m_followed == state)
            return;

        m_followed = state;
        m_library.pin({setup_id(control.setup), control.game});
        // A register that names no hash (0) takes any copy under the number.
        const auto hash = control.setup_hash ? std::optional(control.setup_hash) : std::nullopt;
        m_replicator.require({{.id = setup_id(control.setup), .hash = hash}, {.id = control.game}});
    }

    /// Label the card on the reader, `NoEvent` once it holds the label; the next card gets the next marking.
    bayou::Host::Visit write_label(bayou::CardSession& card) {
        using Outcome = bayou::Host::Visit::Outcome;
        const auto status = bayou::CardStore::write_label(card, *m_label);

        if (status != bayou::CardStore::Status::Ok)
            return {.outcome = Outcome::Rejected, .card = status};

        ++m_label->marking;
        return {.outcome = Outcome::NoEvent, .card_id = *bayou::CardStore::id(card)};
    }

    void load() {
        const auto& control = m_device.state();
        if (!control.seq)
            return;

        if (control.session != m_loaded_session || control.root != m_loaded_root)
            switch_session(control);

        if (m_loaded_setup && *m_loaded_setup != control.setup_hash && control.setup_hash &&
            m_library.contains(setup_id(control.setup), control.setup_hash) && !m_error)
            reload();

        // Only a missing object, or the root's answer, is worth another attempt.
        const std::pair attempt_key{m_library._version, m_admitted};

        if (m_status != Status::Waiting || m_attempted == attempt_key)
            return;

        m_attempted = attempt_key;
        ++_load_attempts;

        // A load that fails for no reason it names is the package's: it cannot be loaded here.
        try {
            attempt(control);
        } catch (const HardError& failure) {
            fail(failure.code(), failure.what());
        } catch (const std::bad_alloc& failure) {
            fail(Error::Memory, failure.what());
        } catch (const std::exception& failure) {
            fail(Error::Package, failure.what());
        }
    }

    /**
     * The register's copy of the setup arrived in place of the one the session loaded: it loads again from its journal,
     * as after a reboot. A device whose class the new copy changes starts that class over.
     */
    void reload() {
        if (!m_is_root && !m_played.empty() && played_with(stored()) != m_played) {
            if (!begin_again(stored()))
                fail(Error::StorageFull, m_device._error);

            return;
        }

        unload();
        m_loaded_setup.reset();
        m_attempted.reset();
        m_admitted = false;
        m_owner = 0;
        m_own.reset();
        m_played.clear();
        stop_joining();
        settle(Status::Waiting, "");
    }

    /// The old session's play goes first; they wrote to the journal's previous session, which a new session released.
    void switch_session(const Register& control) {
        m_card.class_index = GuestFrame::no_class;
        unload();
        m_loaded_session = control.session;
        m_loaded_root = control.root;
        m_attempted.reset();
        m_admitted = false;
        m_owner = 0;
        m_own.reset();
        m_loaded_setup.reset();
        m_played.clear();
        m_status = Status::Waiting;
        m_problem.clear();
        m_error.reset();
        stop_joining();
    }

    /// A session that plays keeps the Flood TTL it adapts.
    void stop_joining() {
        if (std::exchange(m_joining, false) && !m_session)
            m_airtime.flood().adapt(false);
    }

    /// The session goes, and with it the run's picture on the hardware, its render's frames and its `ctx`.
    void unload() {
        m_partial = nullptr;

        if (m_session)
            m_hardware.reset();

        m_session.reset();
        m_shown.reset();
        m_rendered_at.reset();
        m_frame_at.reset();
    }

    /// A command goes out at once, if a token is free; nothing else is sent outside `poll`.
    void push(std::uint64_t local_ms) {
        m_airtime.poll(local_ms, Airtime::Priority::Command);
    }

    /// Root: follows the game's schedule (`Device::follow_schedule`), once its session plays here.
    void follow_schedule(std::uint64_t local_ms) {
        if (!m_is_root || !m_session || m_error)
            return;

        // A prepared step's timeline event goes through the session as an on-demand one's does, with its time.
        const auto prepare = [&](std::size_t step, std::uint64_t at) {
            bool made = false;
            guard([&] { made = m_session->step(step, local_ms, at); });
            return made;
        };

        if (m_device.follow_schedule(local_ms, [&](std::size_t step) { send_step(step, local_ms); }, step_bytes(), prepare))
            push(local_ms);
    }

    /// Root: what a step's timeline event takes of the timeline at most (`Device::StepBytes`).
    typename Device::StepBytes step_bytes() const {
        return [this](std::size_t step) { return m_session ? m_session->step_bytes(step) : std::size_t{0}; };
    }

    /// Root: a step's timeline event, as a rule of the root sends one.
    void send_step(std::size_t step, std::uint64_t local_ms) {
        guard([&] { m_session->step(step, local_ms); });
    }

    /// The game's schedule with each time resolved to ms from its seconds: a literal, or a setup key's game-wide value,
    /// also seconds; a step whose key the setup lacks is left out.
    static std::vector<ScheduleStep> schedule_steps(const PackageIndex& index, const Setup& setup) {
        std::vector<ScheduleStep> out;

        for (const auto& step : index.schedule) {
            std::uint64_t seconds = step.time;

            if (step.keyed) {
                const auto found = std::ranges::find(setup.info, step.time, &Setup::Value::key);

                if (found == setup.info.end())
                    continue;

                seconds = found->value;
            }

            out.push_back({.action = static_cast<ScheduleStep::Action>(step.action),
                           .clock = static_cast<ScheduleStep::Clock>(step.clock),
                           .ms = seconds * 1000,
                           .prepared = step.prepared});
        }

        return out;
    }

    /// What the radio heard since the last poll, for the flood TTL to judge the channel. A count that went back is a
    /// new link's, and starts over.
    void hear_air(std::uint64_t local_ms) {
        if (!air)
            return;

        const auto now = air();

        if (now.frames >= m_air.frames && now.bytes >= m_air.bytes)
            m_airtime.flood().heard(local_ms, now.frames - m_air.frames, now.bytes - m_air.bytes);

        m_air = now;
    }

    /// Tells the session the original sender of a frame, whatever it is.
    void heard(std::uint64_t sender, std::uint64_t local_ms) {
        if (m_session)
            m_session->heard(sender, local_ms);
    }

    void settle(Status status, std::string problem) {
        m_status = status;
        m_problem = std::move(problem);
    }

    /// Whether an object needed now is stored; otherwise records what is awaited, which only the root gives.
    bool available(std::uint64_t id, const std::string& what) {
        if (m_library.contains(id))
            return true;

        m_problem = "waiting for " + what;
        return false;
    }

    /**
     * The index of this device's setup row: the one that matches it by its MAC, name or colour and marking, or the
     * manual row of the class the organizer linked to it (`Setup::linked_row`); or none.
     */
    std::optional<std::uint8_t> own_row_index(const Setup& setup) const {
        return setup.linked_row(m_mac, m_replicator.identifier(), m_replicator.marker(), m_is_root ? "" : stored());
    }

    /// This device's setup row (`own_row_index`), or none.
    const Setup::Row* own_row(const Setup& setup) const {
        const auto index = own_row_index(setup);
        return index ? setup.row(*index) : nullptr;
    }

    /// This device's class and setup row, as it tells the root.
    Admission own_admission(const PackageIndex& index, const Setup& setup) const {
        const auto row = own_row_index(setup);
        return {.id = m_mac,
                .class_index = static_cast<std::uint8_t>(*index.find_class(own_class(index, setup))),
                .row = row.value_or(Admission::no_row)};
    }

    /// Why this device cannot join with its class, or empty. Whole-setup problems are the root's to report.
    std::string own_problems(const PackageIndex& index, const Setup& setup, std::uint64_t root) const {
        std::string out;

        for (const auto& problem :
             join_problems(index, root, m_mac, own_row(setup), m_device_type, own_class(index, setup))) {
            out += out.empty() ? "" : "; ";
            out += problem.text;
        }

        return out;
    }

    /**
     * Root: admits a device whose join names this session with a class another device may play: a resident class,
     * not the game, and a row of the setup or none. Devices are trusted to have checked the rest themselves. A refused
     * device is not admitted. One whose class is not the one the organizer stored on it is told its class instead.
     * The root's answer tells the device that it was admitted.
     */
    void join(DeviceId device, const JoinFrame& frame, std::uint64_t local_ms) {
        const auto& control = m_device.state();

        if (!m_is_root || control.seq == 0 || control.root != m_mac || frame.session != control.session ||
            !has_objects(control))
            return;

        const auto waits = frame.class_index == JoinFrame::no_class ? control.session : 0;
        m_heard[device] = {
            .type = frame.type, .name = frame.name, .at_ms = local_ms, .waiting_session = waits, .stored = frame.stored,
            .marker = frame.marker};

        const auto& [number, version, setup, notes, index] = current();
        const auto* said = notes.device(device);
        const auto* link = said && said->link ? &*said->link : nullptr;
        const auto its_class =
            frame.class_index < index.classes.size() ? index.classes[frame.class_index].name : std::string{};

        if (link && *link != its_class) {
            tell(device, *link);
            return;
        }

        // A class stored on it that these notes do not hold is of another setup, or was taken away: it goes.
        if (!link && frame.stored) {
            tell(device, {});
            return;
        }

        const auto row = frame.row == Admission::no_row || frame.row < setup.rows.size();

        if (frame.class_index >= index.classes.size() || index.classes[frame.class_index].guest ||
            index.classes[frame.class_index].root || !row)
            return;

        // A device admitted with this class and row already missed the answer, unless it started over since: its records
        // begin again at 1, under a new owner number.
        const Admission admission{.id = device, .class_index = frame.class_index, .row = frame.row};
        const auto* known = control.admission(device);

        if ((known && known->same(admission) && !frame.fresh) || m_device.admit(admission, frame.fresh))
            answer(device, frame.class_index);
    }

    /// A device without a class in this game waits for the organizer to store one on it, and meanwhile relays and
    /// passes publications on for the others in a full-root session.
    void wait_for_class(const Register& control, const Setup& setup, std::string problem = "unassigned") {
        open_session(control, setup, nullptr);
        m_joiner.wait();
        settle(Status::Unassigned, std::move(problem));
    }

    /**
     * The setup, then the game: a device that has no class stops before it needs the game. A device that has both
     * plays at once and tells the root its class meanwhile.
     */
    void attempt(const Register& control) {
        if (!available(setup_id(control.setup), "setup " + std::to_string(control.setup)))
            return;

        const auto setup = decode_setup(m_library.read(setup_id(control.setup)));
        m_loaded_setup = m_library.content_hash(setup_id(control.setup));

        if (!m_is_root && own_class(setup).empty()) {
            wait_for_class(control, setup);
            return;
        }

        if (!available(control.game, "game " + detail::hex_number(control.game, 16)))
            return;

        // Only the index is read here; class code is read range by range as it is loaded.
        const auto index = decode_package_index(m_library.package_source(control.game));

        // A setup of another game under this number is none: the root's copy is on its way.
        if (setup.game != index.name) {
            m_loaded_setup.reset();
            m_problem = "waiting for setup " + std::to_string(control.setup) + " of game " + index.name;
            return;
        }

        // Partial root distributes packages and session control, without replay or archival.
        if (!supports_root(control.root_type, index.required_root))
            throw std::runtime_error("session root does not support this game");

        // Loading never depends on what the root has heard; commands check device adapters against that.
        if (m_is_root)
            check_root_session(control, index, setup);

        std::optional<Admission> own = control.admission(m_mac) ? std::optional(*control.admission(m_mac)) : std::nullopt;

        if (!m_is_root) {
            // A class of another game is none here.
            if (!index.find_class(own_class(index, setup))) {
                wait_for_class(control, setup);
                return;
            }

            if (const auto problem = own_problems(index, setup, control.root); !problem.empty()) {
                const auto* row = own_row(setup);

                // One that nobody gave it here it only has of another game, or of another time.
                if (!stored().empty() || (row && !row->class_name.empty()))
                    fail(Error::Setup, problem);
                else
                    wait_for_class(control, setup, problem);

                return;
            }

            own = own_admission(index, setup);
            m_own = own;

            // Admitted so before a reboot, it has its owner number already. Once its class changed, only the root knows
            // which admission is its latest.
            if (const auto* kept = control.admission(m_mac); !m_admitted && !m_changed_class && kept && kept->same(*own)) {
                m_admitted = true;
                m_owner = kept->owner;
            }

            if (!m_admitted && !std::exchange(m_joining, true)) {
                m_joiner.start(*own);
                m_airtime.flood().adapt(true);
            }
        }

        open_session(control, setup, &index, own);

        if (own)
            m_played = index.classes.at(own->class_index).name;

        m_library.touch(control.game);
        settle(Status::Loaded, "");
    }

    /**
     * The session: its routing and, unless this device plays no part (`index` null), its play. A device without a class
     * in the game does not need it: in a full-root session it relays for the others, in a partial-root session it plays
     * nothing. `own` is the class this device plays and its row.
     */
    void open_session(const Register& control, const Setup& setup, const PackageIndex* index,
                      std::optional<Admission> own = std::nullopt) {
        // The old session goes first: it detaches its sources and resets the flood TTL, which the new one then sets.
        unload();
        SessionResident resident{.mac = m_mac,
                                 .is_root = m_is_root,
                                 .device_type = m_device_type,
                                 .random = m_random,
                                 .own = own,
                                 .owner = m_is_root ? 0 : m_owner,
                                 .bind = [this](RenderApi& api) { m_hardware.bind(api); }};
        m_device.schedule_steps(index ? schedule_steps(*index, setup) : std::vector<ScheduleStep>{});
        auto session = std::make_unique<PartialSession>(std::move(resident), m_device, m_airtime, m_library, control,
                                                        setup, index, m_sensors);
        m_partial = session.get();
        m_session = std::move(session);
    }
};

} // namespace bricks::tet
