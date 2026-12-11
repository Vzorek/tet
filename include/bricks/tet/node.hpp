#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/full_run.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/linking.hpp"
#include "bricks/tet/partial/partial_run.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/replicator.hpp"
#include "bricks/tet/run.hpp"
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
 * @brief Partitions of a device: its one journal (run control, the clock save and the run's records) and the object
 * library's two.
 */
template <chronicler::Journal Log> struct BasicNodeStorage {
    typename Log::Partition journal;
    chronicler::PartitionHandle first_library;
    chronicler::PartitionHandle second_library;
};

using NodeStorage = BasicNodeStorage<chronicler::Chronicler>;

/**
 * @brief Everything a device runs: run control, the object library and its replication, and the loaded run, on one
 * kind of `Hardware`.
 *
 * Fetches the session that run control names, with its game and setup, joins the run with the class this device
 * declares (docs/runs.md), and once the register lists it plays that class through a `Run`: a
 * `partial::PartialRun` for a package of ABI 2 (a partial root, or a full root in the default mode), a `FullRun` for a
 * game with a full root under `remoteReconciliation: "always"` (ABI 1). A device that declares
 * no class reports itself unassigned without waiting for the game. The
 * hardware's events reach the run's device adapter by name; a render tick (`tick`) runs the renderer when what it
 * reads changed, a visit finished or its period passed, and hands its result to the hardware, or, while a hard error
 * stops the game, the error. The device journal is a `Log`
 * (`chronicler::Journal`); games with a full root need `chronicler::Chronicler`, as their Bayou histories write to it
 * directly. See docs/architecture.md.
 */
template <Hardware H, chronicler::Journal Log = chronicler::Chronicler>
    requires std::constructible_from<typename H::State, std::optional<std::string>>
class Node {
  public:
    using Device = BasicDevice<Log>;
    using PartialRun = partial::BasicPartialRun<Log>;

    /**
     * @brief What this device does with the current run.
     */
    enum class Status {
        Idle,       ///< No session is loaded.
        Waiting,    ///< A needed object is not stored yet, or the register does not list this device yet (joining).
        Unassigned, ///< This device has no class in this game and waits for the organizer to link one.
        Invalid,    ///< This device cannot join with its class (`Error::Setup`); kept until the run changes.
        Failed,     ///< A hard error stopped the run, loading included; kept until the run changes.
        Loaded,     ///< Playing this device's part, or controlling the session on the root.
    };

    using Storage = BasicNodeStorage<Log>;

    using RootServices = RootSessionServices;

    /// Hands a frame to the network (`disnet::mesh::Network::send`), with its kind, TTL and priority; may be empty.
    std::function<disnet::mesh::SendResult(const disnet::mesh::SendOptions&, std::span<const std::uint8_t>)> send;
    /// Whether the network takes the next frame (`disnet::mesh::Network::writable`); empty: always.
    std::function<bool()> writable;

    /// Told when a hard error stops a run, with the run and why, e.g. to keep it in the `FailureLog`; may be empty.
    std::function<void(Error, std::uint64_t run, std::string_view problem)> on_failure;

    /// Told the class the organizer linked to this device, to keep it in place of the one it declares, also at the next
    /// boot; or an empty one when unlinked, to forget it. Returns the class the device is left with. May be empty.
    std::function<std::string(const std::string& class_name)> on_link;

    /// Told to show the organizer which device this is, for a few seconds; may be empty.
    std::function<void()> on_blink;

    std::size_t _load_attempts = 0; ///< Load evaluations since boot, for diagnostics and tests.
    std::size_t _events = 0;        ///< Hardware inputs that became events since boot, for diagnostics.

    /**
     * @param hardware The device's hardware: its events are bound here, and it is handed every render tick's result.
     * @param mac Identity of this device.
     * @param device_type Device type, which selects the device adapter.
     * @param class_name The class this device declares when it joins a run; empty: it plays no part.
     * @param limit Largest packet the transport can carry, at least `bayou::link_datagram_bytes`; the same on all
     * residents.
     * @param random Source of random numbers.
     * @param root_capability Local hardware capability; affects only root commands, never peer admission.
     */
    Node(H& hardware, Storage storage, std::uint64_t mac, std::string device_type, std::string class_name,
         std::size_t limit, bool is_root, std::function<std::uint64_t()> random,
         RootType root_capability = RootType::Partial, RootServices services = {})
        : m_hardware(hardware), m_sensors(hardware), m_mac(mac), m_is_root(is_root), m_root_capability(root_capability),
          m_device_type(std::move(device_type)), m_class_name(std::move(class_name)), m_random(std::move(random)),
          m_services(std::move(services)),
          m_library(storage.first_library, storage.second_library),
          m_replicator(m_library, mac, m_device_type, limit, is_root, m_random),
          m_device(storage.journal, mac, limit, is_root, m_random,
                   [this](std::uint64_t session) { authorize_root_session(session); }),
          m_airtime(limit) {
        if (limit < bayou::link_datagram_bytes)
            throw std::runtime_error("transport cannot carry one tet datagram");

        if (!m_services.commitment.select)
            throw std::runtime_error("commitment policy requires a selector");

        m_airtime.send = [this](const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
            return send ? send(options, bytes) : disnet::mesh::SendResult::Queued;
        };
        m_airtime.writable = [this] { return !writable || writable(); };
        m_airtime.attach(m_device.commands(), Airtime::Priority::Command);
        m_airtime.attach(m_device.neighbours(), Airtime::Priority::Register);
        m_airtime.attach(m_replicator, Airtime::Priority::Transfer);
        m_airtime.attach(m_is_root ? static_cast<Airtime::Source&>(m_link_sender) : m_joiner,
                         Airtime::Priority::Requests);

        if (!m_is_root)
            m_airtime.attach(m_guest_sender, Airtime::Priority::Requests);

        bind(static_cast<const typename H::Events*>(nullptr));
    }

    ~Node() {
        unload();
    }

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    /**
     * @brief Recovery, at the organizer's request, of run-control storage written by older firmware, which Node refuses
     * to load.
     *
     * Erases the device journal, which holds run control; the library is kept. Never called implicitly.
     * @throws std::runtime_error If run control is in the current format: erasing it could reuse event identities;
     *         or on a root: its command counter numbers runs, so clearing it could reuse run ids.
     */
    static void clear_legacy_run_control(Storage storage, bool is_root) {
        if (is_root)
            throw std::runtime_error("a root's run control is never cleared: new runs could reuse its run ids");

        Device::clear_legacy_storage(storage.journal);
    }

    /**
     * @brief Sets this device's persistent name, by which a setup row may match it (docs/runs.md). Its
     * MAC stays its identity on the network and in journals.
     */
    void set_identifier(std::string identifier) {
        m_replicator.set_identifier(std::move(identifier));
    }

    /**
     * @brief Root: create a session of a setup with the newest version of its game, and load it paused.
     * @return The session id.
     * @throws std::runtime_error If the setup or its game is not stored, the setup has a newer revision here, or it is
     * invalid for the game.
     */
    std::uint64_t create_session(std::uint64_t setup_id, std::uint64_t local_ms) {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        const auto setup = decode_setup(m_library.read(setup_id));
        const auto game = m_library.newest_game(setup.game);

        if (!game)
            throw std::runtime_error("game " + setup.game + " is not in the library");

        // Else it would play without the links and places made since.
        if (const auto newest = m_library.newest_setup(setup.name, setup.game); newest && *newest != setup_id)
            throw std::runtime_error("setup " + setup.name + " is not the newest here: revision " +
                                     std::to_string(newest_revision(setup)) + " is " +
                                     detail::hex_number(*newest, 16));

        return make_session(setup_id, setup, *game, local_ms);
    }

    /**
     * @brief Root: every problem of a setup with the newest version of its game, for offering setups.
     * @throws std::runtime_error If the setup or its game is not stored, or the game must be rebuilt.
     */
    std::vector<SetupProblem> check_setup(std::uint64_t setup_id) const {
        return check_setup(decode_setup(m_library.read(setup_id)));
    }

    /// The same of a setup that is not stored.
    std::vector<SetupProblem> check_setup(const Setup& setup) const {
        const auto game = m_library.newest_game(setup.game);

        if (!game)
            throw std::runtime_error("game " + setup.game + " is not in the library");

        return root_problems(decode_package_index(m_library.package_source(*game)), setup);
    }

    /**
     * @brief Root: load a session, paused, with the root listed as a member in the same command if it declares a class
     * and is not listed yet. Reloading the loaded session keeps its run and its members.
     * @throws std::runtime_error If it, its setup or its game is not stored, it is bound to another root, the
     * setup is invalid for the game or the root's class, or reloading would pause a running game that does not allow
     * pausing. Run control is unchanged then.
     */
    void load_session(std::uint64_t id, std::uint64_t local_ms) {
        const auto session = decode_session(m_library.read(id));

        if (session.root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        const auto& control = m_device.state();
        const bool loaded = control.seq != 0 && control.session == id;

        if (loaded && control.timeline.running())
            require_pausable(id);

        const auto run = m_device.state().seq + 1;
        if (!run || run > UINT32_MAX)
            throw std::runtime_error("run identity space exhausted");

        std::optional<Member> self;

        if (!loaded || !control.member(m_mac))
            self = self_member(decode_package_index(m_library.package_source(session.game)),
                               decode_setup(m_library.read(session.setup)));

        m_device.load_session(id, run, local_ms, self);
        follow_register();
        push(local_ms);
    }

    /// Root: whether the loaded run was ever started.
    bool started() const {
        require_run();
        return m_device.state().timeline.boundaries() != 0;
    }

    /// The loaded run if it was first started, else 0: cards are initialized from then on.
    std::uint64_t started_run() const {
        const auto& control = m_device.state();
        return status() == Status::Loaded && control.timeline.boundaries() != 0 ? control.run : 0;
    }

    /// Root: the setup whose devices section the loaded session goes by (`current`).
    std::uint64_t current_setup_id() const {
        return current().id;
    }

    /// Root: the classes of the loaded game an organizer may link to a device of that type (none: of any).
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
     * @brief Root: the devices it knows of, by MAC: the run's members, those waiting for a class and those the setup
     * names (docs/runs.md).
     * @throws std::runtime_error If no session is loaded or this device is not the root.
     */
    std::vector<ListedDevice> listed_devices() const {
        using State = ListedDevice::State;
        const auto& [session, version, setup_id, setup, index] = current();
        std::set<DeviceId> ids;

        for (const auto& member : m_device.state().members)
            ids.insert(member.id);

        for (const auto& [id, heard] : m_heard) {
            if (heard.waiting_run == m_device.state().run)
                ids.insert(id);
        }

        for (const auto& device : setup.devices)
            ids.insert(device.id);

        std::vector<ListedDevice> out;

        for (const auto id : ids) {
            const auto [type, name, heard_ms] = known(id);
            ListedDevice device{.id = id, .type = type, .heard_ms = heard_ms, .name = name};
            const auto* said = setup.device(id);
            const auto* member = m_device.state().member(id);
            const auto heard = m_heard.find(id);

            if (said) {
                device.place = said->place;
                device.nickname = said->nickname;
            }

            if (member) {
                device.state = State::Joined;
                device.class_name = index.classes.at(member->class_index).name;
            } else if (said && said->link && !said->link->empty()) {
                device.state = State::Linked;
                device.class_name = *said->link;
            } else if (heard != m_heard.end() && heard->second.waiting_run == m_device.state().run) {
                device.state = State::Waiting;
            }

            const auto guest = m_guests.find(id);

            if (guest != m_guests.end() && guest->second.frame.run == static_cast<std::uint32_t>(m_device.state().run) &&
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
     * @brief Root: link a class to devices, or unlink them with an empty one: saved in a new revision of the session's
     * setup. A device that has not joined is told and joins; one that has may change only before the first start, by a
     * new session of the new revision, which is loaded (docs/runs.md).
     * @return The new session's id, or 0 if the session stays.
     * @throws std::runtime_error If the class or a device does not allow it; nothing is changed then.
     */
    std::uint64_t link(std::span<const DeviceId> devices, const std::string& class_name, std::uint64_t local_ms) {
        const auto was_started = started();
        auto [session, version, saved, setup, index] = current();
        const auto before = setup.devices;

        if (!class_name.empty() && !linkable(index, class_name))
            throw std::runtime_error("class " + class_name + " cannot be linked");

        const auto listed = listed_devices();
        bool reload = false;

        for (const auto id : devices) {
            if (id == m_mac)
                throw std::runtime_error("the root has its own class");

            const auto known = std::ranges::find(listed, id, &ListedDevice::id);

            if (known == listed.end())
                throw std::runtime_error("device " + detail::hex_number(id, 12) + " is not known");

            const bool joined = known->state == ListedDevice::State::Joined;
            const bool changes = joined && known->class_name != class_name;

            if (changes && was_started)
                throw std::runtime_error("device " + detail::hex_number(id, 12) + " plays already: the game has started");

            if (!class_name.empty()) {
                const auto row = setup.device_row(id, known->name);

                for (const auto& problem : join_problems(index, m_mac, id, row ? setup.row(*row) : nullptr, known->type,
                                                         class_name)) {
                    // A device whose type was not heard yet checks that itself.
                    if (problem.code != SetupProblem::Code::NoAdapter || !known->type.empty())
                        throw std::runtime_error(problem.describe());
                }
            }

            reload = reload || changes;
            auto at = std::ranges::lower_bound(setup.devices, id, {}, &Setup::Device::id);

            if (at == setup.devices.end() || at->id != id)
                at = setup.devices.insert(at, Setup::Device{.id = id});

            at->link = class_name;
        }

        if (setup.devices != before) {
            setup.revision = newest_revision(setup) + 1;

            // What would refuse the new session does so before anything is saved.
            if (reload)
                require_none(root_problems(index, setup));

            saved = m_library.put(encode(setup));
        }

        if (reload) {
            // The organizer's params and shared values count in the new run too.
            m_now = local_ms;
            load();
            const auto kept = m_run ? params(local_ms) : std::vector<Param>{};
            auto* order = m_partial && m_partial->root() ? m_partial->root()->order() : nullptr;
            const auto shares = order ? order->changes() : std::vector<shared::Part>{};
            const auto id = make_session(saved, setup, decode_session(m_library.read(session)).game, local_ms);

            try {
                for (const auto& param : kept)
                    change(param.name, param.value, local_ms);

                for (const auto& part : shares)
                    change(std::span(&part, 1), local_ms);
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string("linked, but not all that you changed is set again: ") + error.what());
            }

            return id;
        }

        for (const auto id : devices) {
            if (!m_device.state().member(id))
                tell(id, class_name);
        }

        return 0;
    }

    /// Root: devices show themselves to the organizer, those of other runs too; nothing in the game changes.
    void blink(std::span<const DeviceId> devices) {
        require_run();

        for (const auto id : devices)
            m_link_sender.send({.id = id, .what = LinkFrame::What::Blink});
    }

    /**
     * @brief Root: start the run.
     * @throws std::runtime_error If no session is loaded, this device does not command it, or the timeline has no
     * room for it beside a root restart's (docs/runs.md).
     */
    void start(std::uint64_t local_ms) {
        m_device.start(local_ms);
        push(local_ms);
    }

    /**
     * @brief Root: pause the run.
     * @throws std::runtime_error If no session is loaded, this device does not command it, its game does not allow
     * pausing (`allowPause`, see docs/runs.md), or the timeline has no
     * room for it beside a root restart's (docs/runs.md).
     */
    void pause(std::uint64_t local_ms) {
        const auto& control = m_device.state();

        if (m_is_root && control.seq != 0 && control.root == m_mac)
            require_pausable(control.session);

        m_device.pause(local_ms);
        push(local_ms);
    }

    /**
     * @brief Root of a game with a full root: the organizer's pause correction of device `device`, absolute values
     * (`PartialRun::correct`); returns its number. See
     * docs/full-root.md.
     * @throws std::invalid_argument If no such run is loaded, the run is not paused, or the correction is refused.
     */
    std::uint32_t correct(DeviceId device, std::span<const partial::Correction::Write> writes, std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_partial)
            throw std::invalid_argument("no game with a full root is loaded");

        return m_partial->correct(device, writes);
    }

    /**
     * @brief Root of a game with a full root: the organizer's change of shared values (`PartialRun::change`), at any
     * time; returns its number. See docs/full-root.md.
     * @throws std::invalid_argument If no such run is loaded or the change is refused.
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
     * @brief Root: the organizer's change of the runtime param named `name`, at any time of the run. Its own
     * value again costs nothing.
     * @throws std::runtime_error If no run is loaded, the game has no such param, `value` is out of its range, or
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

            if (!m_device.fits(param.type, args, param_reserve) || !m_run->change(param, value, local_ms))
                throw std::runtime_error("the run's timeline or the root's journal is full");

            return;
        }

        throw std::runtime_error("the game has no runtime param " + name);
    }

    /**
     * @brief Root of a game with a full root: the organizer's decision about a conflict (`PartialRun::decide`). See
     * docs/full-root.md.
     * @throws std::invalid_argument If no such run is loaded or there is no such conflict.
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
     * @brief Root of a game with a full root: the game invariants that would not hold were device `device` corrected
     * with `writes` (`PartialRun::preview`). The organizer is warned; the correction may be issued all the same. See
     * docs/full-root.md.
     * @throws std::invalid_argument If no such run is loaded or no device of the run has that id.
     * @throws std::runtime_error If the check itself fails: out of memory or time.
     */
    std::vector<partial::Invariants::Violation> preview(DeviceId device,
                                                        std::span<const partial::Correction::Write> writes,
                                                        std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_partial)
            throw std::invalid_argument("no game with a full root is loaded");

        return m_partial->preview(device, writes);
    }

    /**
     * @brief A hardware event, by the name the device adapter knows it by; whether it became an event. The hardware's
     * own events arrive here through the handlers bound at construction.
     */
    bool input(const std::string& hardware_event, std::uint64_t local_ms) {
        m_now = local_ms;
        load();

        if (!m_run)
            return false;

        see_off(local_ms);
        bool applied = false;
        guard([&] { applied = m_run->input(hardware_event, local_ms); });
        // An input may change what the renderer reads outside the state, its adapter module's variables.
        m_shown.reset();

        if (applied)
            ++_events;

        return applied;
    }

    /// A message the network received, at its arrival time on the local clock.
    void receive(const disnet::mesh::Received& message) {
        DeviceId sender = 0;

        for (const auto byte : std::span(message.id.origin.data(), device_id_bytes))
            sender = sender << 8 | byte;

        receive(sender, message.payload, message.received_at_ms, message.rssi);
    }

    /**
     * Sender is the original transport sender, not the last relay hop. `rssi` is the frame's signal strength in dBm
     * when the radio measured it and the frame came straight from its sender; it tells how far a neighbor is.
     */
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                 std::optional<std::int8_t> rssi = std::nullopt) {
        m_now = local_ms;
        m_device.heard(local_ms);
        heard(sender, local_ms);

        if (!bytes.empty() && Replicator::handles(bytes[0])) {
            m_replicator.receive(bytes, local_ms);
            return;
        }

        if (!bytes.empty() && bytes[0] == JoinFrame::tag) {
            if (const auto frame = JoinFrame::read(bytes))
                join(*frame, local_ms);

            return;
        }

        if (!bytes.empty() && bytes[0] == LinkFrame::tag) {
            if (const auto frame = LinkFrame::read(bytes); frame && frame->id == m_mac)
                linked(sender, *frame);

            return;
        }

        if (!bytes.empty() && bytes[0] == GuestFrame::tag) {
            if (const auto frame = GuestFrame::read(bytes); frame && m_is_root && m_device.state().member(sender)) {
                if (frame->card == 0) {
                    m_guests.erase(sender);
                } else {
                    // A card lies on one reader: the last to say so.
                    std::erase_if(m_guests, [&](const auto& guest) { return guest.second.frame.card == frame->card; });
                    m_guests[sender] = {.frame = *frame, .at_ms = local_ms};
                }
            }

            return;
        }

        if (!bytes.empty() && (bytes[0] == detail::register_magic || bytes[0] == MembersPacket::magic)) {
            m_device.receive(bytes, local_ms, sender);
            return;
        }

        load();

        if (m_run)
            guard([&] { m_run->receive(sender, bytes, local_ms, rssi); });
    }

    /// Does what is due, then sends what the airtime budget allows.
    void poll(std::uint64_t local_ms) {
        m_now = local_ms;
        follow_register();
        m_replicator.update(local_ms);
        m_device.poll(local_ms);
        load();

        // Started sessions are the last to be dropped (`Library::needed`). It is no reason to stop the game if the library
        // cannot note it; the next boot tries again.
        if (const auto& control = m_device.state(); control.session != m_started && control.timeline.boundaries() != 0 &&
                                                    m_library.contains(control.session)) {
            m_started = control.session;

            try {
                m_library.touch(control.session);
            } catch (const std::exception&) {
            }
        }

        if (m_device.full() && !m_error && m_run)
            fail(Error::StorageFull, m_device._error);

        if (m_joining && m_joiner.unanswered())
            m_problem = "waiting for the root";

        see_off(local_ms);

        if (m_run)
            guard([&] { m_run->poll(local_ms); });

        if (!m_hardware.guest())
            m_card = {};

        m_card.run = static_cast<std::uint32_t>(m_device.state().run);
        m_guest_sender.now(m_card, local_ms);
        m_airtime.poll(local_ms);
    }

    /// The renderer runs at least this often while nothing it reads changes.
    static constexpr std::uint64_t render_period_ms = 1000;

    /**
     * @brief One render tick: the renderer's result to the hardware if it is due (`due`), or, while a hard error stops
     * the game, the error instead. The renderer does not run then: for several hard errors it cannot.
     */
    void tick(std::uint64_t local_ms) {
        if (const auto failed = error()) {
            m_hardware.error(*failed);
            m_shown.reset();
            m_done = false;
            return;
        }

        if (const auto reason = due(local_ms))
            m_hardware.apply(typename H::State(render(local_ms, *reason)));
    }

    /**
     * @brief Run one visit of a card to this host: the card's class executes `input` against the card's state.
     *
     * While paused no event runs; from the run's first start on a card is still provisioned. In labelling mode the
     * card's persistent page is written instead, and no game runs. Both runs host guests (`Run::visit`). See docs/cards.md.
     */
    bayou::Host::Visit visit(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) {
        const auto id = bayou::CardStore::id(card).value_or(0);

        // For the organizer, which card is here; its persistent page is read once.
        if (m_card.card != id) {
            m_card = {.run = m_card.run, .card = id};
            bayou::CardStore::read_label(card, m_card.label);
        }

        auto result = m_label ? write_label(card) : bayou::Host::Visit{};

        if (!m_label) {
            load();

            if (m_run)
                guard([&] { result = m_run->visit(card, input, local_ms); });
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

    /// The loaded run of a game with a partial root, or null: its plays, timeline events and carrier, for diagnostics
    /// and tests.
    const PartialRun* partial() const {
        return m_partial;
    }

    /// The loaded run of a game with a full root, or null: its root class's play and timeline events, for diagnostics
    /// and tests.
    const FullRun* full() const {
        return m_full;
    }

    /// An event into `owner`'s history; whether the run must be active is `FullRun::submit`'s rule.
    bayou::Result submit(std::uint32_t owner, const bayou::SessionGame::Payload& payload, std::uint64_t local_ms) {
        load();
        if (!m_full)
            return m_device.active() ? bayou::Result::Invalid : bayou::Result::Waiting;

        return m_full->submit(owner, payload, local_ms);
    }

    const bayou::SessionReplica* owner(std::uint32_t id) const {
        return m_full ? m_full->owner(id) : nullptr;
    }

    /// This device's own class, whose layouts read its records; nothing before a run loads.
    const bayou::SessionGame* game() const {
        return m_full ? m_full->game() : m_partial ? m_partial->game() : nullptr;
    }

    /// The logic of owner `id`'s history, which reads its views.
    const bayou::SessionGame* owner_game(std::uint32_t id) const {
        return m_full ? m_full->owner_game(id) : nullptr;
    }

    bool checkpoint() {
        load();
        return !m_full || m_full->checkpoint();
    }

    /// Other devices' frames this resident carries in a full-root session; see docs/radio.md.
    const bayou::Relay& relay() const {
        static const bayou::Relay closed;

        if (m_full)
            return m_full->relay();

        const auto* relay = m_partial ? m_partial->relay() : nullptr;
        return relay ? *relay : closed;
    }

    using Published = FullRun::Published;

    /// The latest value of `owner`'s global field `code` this device has learnt, from any number of hops away.
    std::optional<Published> global(std::uint32_t owner, std::uint32_t code) const {
        return m_full ? m_full->global(owner, code) : std::nullopt;
    }

    /**
     * @brief An environment field's value: the start value the root resolved for the session, joined with every
     * contribution this device has learnt of. Empty on a device that runs no class of the game.
     */
    std::optional<std::uint32_t> environment(std::uint32_t code) const {
        return m_full ? m_full->environment(code) : std::nullopt;
    }

    /// Publications of this run: tables and counters; see docs/full-root.md.
    const bayou::PublicationTraffic& publications() const {
        static const bayou::PublicationTraffic closed;
        return m_full ? m_full->publications() : closed;
    }

    /**
     * @brief Current hardware output, or nothing if no session runs here.
     *
     * The renderer learns whether local input is gated, so the device adapter decides how a paused game looks,
     * the device's time and game time, so it can show clocks and animations, `reason`, why it runs now (`tick` says;
     * a direct call, as the console's `status`, renders as for a change), and the guest the hardware says is on its
     * reader: its type, then its card id and why it was refused once the last `visit` read it. See
     * docs/screens.md.
     */
    std::optional<std::string> render(std::uint64_t local_ms, RenderReason reason = RenderReason::Changed) {
        m_now = local_ms;
        const auto shown = guest();
        std::optional<std::string> out;

        if (m_run)
            guard([&] { out = m_run->render(local_ms, shown, reason); });

        return m_run ? out : std::nullopt;
    }

    Status status() const {
        const auto& control = m_device.state();
        if (!control.seq)
            return Status::Idle;

        return control.run == m_run_id ? m_status : Status::Waiting;
    }

    /**
     * Stops the loaded run with a hard error found outside it, e.g. a failed allocation on another task that the
     * firmware's allocation-failure callback saw. Nothing if no run is loaded or one already stopped.
     */
    void stop(Error error, std::string problem) {
        if (m_run && !m_error)
            fail(error, std::move(problem));
    }

    /**
     * @brief The hard error that stops the game on this device until a new run, if any; `problem` says why.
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

        return m_run ? m_run->problem() : std::string{};
    }

    /**
     * @brief What the organizer should know while the game goes on, or empty: not a hard error, the run renders and
     * takes input as before. Today only the root's refused timeline events (docs/runs.md).
     */
    std::string warning() const {
        return m_run ? m_run->warning() : std::string{};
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
     * A device's join, toward the root while it is joining and the register does not list it: `quick_tries` times every
     * `period_ms`, then every `slow_ms` and up to `slow_spread_ms` more, so that a hundred devices without a root do
     * not fill the air. Each join sent again is a failed delivery for the flood TTL, which adapts while the device
     * joins, as an uplink's retries are. A device without a class says by the same frame that it waits for one, ever
     * less often, as nothing answers that until the organizer links it.
     */
    class Joiner final : public Airtime::Source {
      public:
        static constexpr std::uint64_t period_ms = 2000;
        static constexpr std::size_t quick_tries = 30;
        static constexpr std::uint64_t slow_ms = 60'000;
        static constexpr std::uint64_t slow_spread_ms = 30'000;
        static constexpr std::uint64_t first_wait_ms = 10'000;
        static constexpr std::uint64_t longest_wait_ms = 60'000;
        static constexpr std::uint64_t spread_ms = 4000;

        explicit Joiner(Node& node) : m_node(node) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            const auto& control = m_node.m_device.state();

            if (m_node.status() == Status::Unassigned) {
                // Those that begin to wait at once, for a new session, speak one after another.
                if (std::exchange(m_begins, false))
                    m_next = local_ms + m_node.m_random() % spread_ms;

                if (local_ms < m_next)
                    return std::nullopt;

                m_next = local_ms + m_wait_ms + m_node.m_random() % spread_ms;
                m_wait_ms = std::min(2 * m_wait_ms, longest_wait_ms);
                return frame(JoinFrame::no_class, Member::no_row, output);
            }

            if (!m_node.m_joining || control.member(m_node.m_mac) || local_ms < m_next)
                return std::nullopt;

            // Slow tries are too rare to raise the TTL again, so each starts it over.
            if (unanswered())
                m_node.m_airtime.flood().adapt(true);
            else if (m_tries)
                m_node.m_airtime.flood().missed(local_ms);

            ++m_tries;
            m_next = local_ms + (unanswered() ? slow_ms + m_node.m_random() % slow_spread_ms : period_ms);

            return frame(m_member.class_index, m_member.row, output);
        }

        /// Joins as `member` from now on, as a new run's first try.
        void start(const Member& member) {
            m_member = member;
            m_next = 0;
            m_tries = 0;
        }

        /// Waits for a class from now on.
        void wait() {
            m_begins = true;
            m_wait_ms = first_wait_ms;
        }

        /// The quick tries are spent: the root is off or too far, or lists no more devices.
        bool unanswered() const {
            return m_tries >= quick_tries;
        }

      private:
        Node& m_node;
        Member m_member{};
        std::uint64_t m_next = 0;
        std::size_t m_tries = 0;
        bool m_begins = false; ///< It has not said yet that it waits.
        std::uint64_t m_wait_ms = first_wait_ms;

        Airtime::Frame frame(std::uint8_t class_index, std::uint8_t row, std::span<std::uint8_t> output) const {
            const auto bytes = JoinFrame{.run = static_cast<std::uint32_t>(m_node.m_device.state().run),
                                         .id = m_node.m_mac,
                                         .class_index = class_index,
                                         .row = row,
                                         .type = m_node.m_device_type,
                                         .name = m_node.m_replicator.identifier()}
                                   .encode();
            std::copy(bytes.begin(), bytes.end(), output.begin());
            return {.bytes = bytes.size(), .nearby = false};
        }
    };

    /// The loaded session's setup as it is now: the session's, or its newest revision that differs in nothing but the
    /// devices section, as `link` makes; with the session's game.
    struct Current {
        std::uint64_t session = 0;
        std::uint64_t version = 0; ///< The library's.
        std::uint64_t id = 0;
        Setup setup;
        PackageIndex index;
    };

    /// What the root heard from a device that joined or waits.
    struct Heard {
        std::string type;
        std::string name;
        std::uint64_t at_ms = 0;
        std::uint64_t waiting_run = 0; ///< The run it last waited in, or 0.
    };

    /// The card on a device's reader as the root heard.
    struct HeardGuest {
        GuestFrame frame;
        std::uint64_t at_ms = 0;
    };

    H& m_hardware;
    HardwareSensors<H> m_sensors; ///< The hardware's physical side, which a partial-root run polls.
    std::uint64_t m_mac;
    bool m_is_root;
    RootType m_root_capability;
    std::string m_device_type;
    std::string m_class_name; ///< The class it declares, or the last one linked to it.
    /// The class the root told this device in this run, empty when unlinked: the organizer's latest word.
    std::optional<std::string> m_linked;
    std::function<std::uint64_t()> m_random;
    RootServices m_services;
    std::uint64_t m_run_id = 0; ///< Run that m_status describes.
    Status m_status = Status::Idle;
    /// Library version of the last attempt that waited, and whether the register listed this device then.
    std::optional<std::pair<std::uint64_t, bool>> m_attempted;
    bool m_joining = false; ///< This device passed its own checks and asks the root to list it.
    std::string m_problem;
    std::optional<Error> m_error; ///< The hard error that stopped the run `m_run_id`.
    std::uint64_t m_now = 0;      ///< The latest local time this device was given, for hardware events.
    std::optional<Guest> m_visited; ///< What the last `visit` read of the guest on the reader, until it leaves.
    bool m_done = false;            ///< A visit finished since the last render: the next is `RenderReason::GuestDone`.

    /// What the renderer read when it last ran, for `due`; none before the first, after an input, a hard error or a new
    /// run.
    struct Shown {
        bool paused = false;
        std::optional<Guest> guest;
        std::vector<std::uint8_t> view;
        std::uint64_t at = 0;
    };

    std::optional<Shown> m_shown;
    std::optional<bayou::CardLabel> m_label; ///< Labelling mode: what the next card's persistent page gets.
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_followed; ///< Session and library version last pinned.
    Library m_library;
    Replicator m_replicator;
    Device m_device;
    Airtime m_airtime;
    Joiner m_joiner{*this};
    LinkSender m_link_sender;
    GuestSender m_guest_sender;
    GuestFrame m_card{}; ///< The card on this device's reader, as visits read it.
    std::map<DeviceId, HeardGuest> m_guests; ///< Root: by host, of members only.
    std::map<DeviceId, Heard> m_heard;
    mutable std::optional<Current> m_current;
    std::uint64_t m_started = 0; ///< The session last noted as started in the library.
    // Declared last so it is destroyed first: the run borrows the library, the device, its journal and the airtime.
    std::unique_ptr<Run> m_run;
    FullRun* m_full = nullptr;       ///< m_run, for what only Bayou runs offer.
    PartialRun* m_partial = nullptr; ///< m_run, for what only partial-root runs offer.

    /// A guest has left once the reader reports none: it is no neighbor, and its host's `onLeave` runs (docs/cards.md).
    void see_off(std::uint64_t local_ms) {
        if (m_run && !m_hardware.guest())
            guard([&] { m_run->left(local_ms); });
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
     * Why the renderer runs at `local_ms`, if it does: a visit finished, what it reads changed (the run, the pause, the
     * guest or the state), or its period passed with nothing changed.
     */
    std::optional<RenderReason> due(std::uint64_t local_ms) {
        const auto view = m_run ? m_run->view() : std::span<const std::uint8_t>{};

        const auto paused = !m_device.active();
        const auto guest = this->guest();
        const auto changed = !m_shown || m_shown->paused != paused || m_shown->guest != guest ||
                             !std::ranges::equal(m_shown->view, view);
        const auto done = std::exchange(m_done, false);

        if (!done && !changed && local_ms >= m_shown->at && local_ms - m_shown->at < render_period_ms)
            return std::nullopt;

        m_shown = Shown{.paused = paused, .guest = guest, .view = {view.begin(), view.end()}, .at = local_ms};
        return done ? RenderReason::GuestDone : changed ? RenderReason::Changed : RenderReason::Periodic;
    }

    /// Root: refuse a command that would pause a run of a game that does not allow pausing.
    void require_pausable(std::uint64_t session_id) const {
        const auto session = decode_session(m_library.read(session_id));
        const auto index = decode_package_index(m_library.package_source(session.game));

        // Every game with a partial root may be paused (docs/runs.md).
        if (!index.allow_pause && index.execution != PackageIndex::Execution::Partial)
            throw std::runtime_error("game " + index.name + " does not allow pausing");
    }

    /// Before every command naming a session.
    void authorize_root_session(std::uint64_t session_id) const {
        const auto session = decode_session(m_library.read(session_id));
        const auto index = decode_package_index(m_library.package_source(session.game));
        check_root_session(session, index, decode_setup(m_library.read(session.setup)));
    }

    void check_root_session(const Session& session, const PackageIndex& index, const Setup& setup) const {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (session.root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        if (!supports_root(m_root_capability, session.root_type))
            throw std::runtime_error("session requires a full root");

        if (!can_host(index))
            throw std::runtime_error("game requires a full root");

        require_none(validate_setup(index, setup, own_row(setup), own_class(setup)));
        check_environment(index, session);
    }

    bool can_host(const PackageIndex& index) const {
        return m_is_root && supports_root(m_root_capability, index.required_root);
    }

    /// Root: the loaded run is this device's to command.
    void require_run() const {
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

    /// Root: the loaded run's.
    std::span<const bayou::RuntimeParam> runtime_params(std::uint64_t local_ms) {
        require_run();
        m_now = local_ms;
        load();

        if (!m_run)
            throw std::runtime_error("the game does not run here" + (m_problem.empty() ? "" : ": " + m_problem));

        return m_run->runtime_params();
    }

    /// The newest revision of `setup`'s name and game.
    std::uint32_t newest_revision(const Setup& setup) const {
        const auto id = m_library.newest_setup(setup.name, setup.game);
        return id ? decode_setup(m_library.read(*id)).revision : setup.revision;
    }

    /// Root: creates and loads a session of `setup`, stored as `setup_id`, with `game`.
    std::uint64_t make_session(std::uint64_t setup_id, const Setup& setup, std::uint64_t game, std::uint64_t local_ms) {
        const auto index = decode_package_index(m_library.package_source(game));

        if (!can_host(index))
            throw std::runtime_error("game requires a full root");

        require_none(root_problems(index, setup));

        // Storing the session does not drop its own game to make room. `follow_register` pins anew.
        m_library.keep(game);
        m_followed.reset();

        // Environment start values are resolved once, here, so that every device starts from the same ones.
        const auto nonce = m_random();
        const auto id =
            m_library.put(encode(Session{.nonce = nonce,
                                         .game = game,
                                         .setup = setup_id,
                                         .root = m_mac,
                                         .root_type = m_root_capability,
                                         .environment = resolve_environment(index, own_row(setup), nonce)}));
        load_session(id, local_ms);
        return id;
    }

    /// Root: worked out once, until the session or the library changes, as the organizer's list asks at every line.
    const Current& current() const {
        require_run();
        const auto session_id = m_device.state().session;

        if (m_current && m_current->session == session_id && m_current->version == m_library._version)
            return *m_current;

        m_current.reset();
        const auto session = decode_session(m_library.read(session_id));
        Current out{.session = session_id,
                    .version = m_library._version,
                    .id = session.setup,
                    .setup = decode_setup(m_library.read(session.setup)),
                    .index = decode_package_index(m_library.package_source(session.game))};

        m_library.each_setup([&](std::uint64_t id, Setup& setup) {
            const auto& own = out.setup;

            if (std::pair(setup.revision, id) > std::pair(own.revision, out.id) && setup.name == own.name &&
                setup.game == own.game && setup.info == own.info && setup.rows == own.rows) {
                out.id = id;
                out.setup = std::move(setup);
            }
        });

        return m_current.emplace(std::move(out));
    }

    /// Root: a device's type, persistent name and when it was heard, from its joins, else from its advertisements.
    std::tuple<std::string, std::string, std::optional<std::uint64_t>> known(DeviceId id) const {
        if (const auto heard = m_heard.find(id); heard != m_heard.end())
            return {heard->second.type, heard->second.name, heard->second.at_ms};

        if (const auto peer = m_replicator._peers.find(id); peer != m_replicator._peers.end())
            return {peer->second.device_type, peer->second.identifier, peer->second.heard_ms};

        return {};
    }

    /// Root: tells a device its class, or that it has none any more.
    void tell(DeviceId id, const std::string& class_name) {
        m_link_sender.send({.run = static_cast<std::uint32_t>(m_device.state().run),
                            .id = id,
                            .what = class_name.empty() ? LinkFrame::What::Unlink : LinkFrame::What::Link,
                            .class_name = class_name});
    }

    /// A device: the root's word for it. A class counts while the run does not list the device.
    void linked(std::uint64_t sender, const LinkFrame& frame) {
        if (frame.what == LinkFrame::What::Blink) {
            if (on_blink)
                on_blink();

            return;
        }

        const auto& control = m_device.state();

        if (m_is_root || !control.seq || frame.run != control.run || sender != control.root || control.member(m_mac))
            return;

        load();

        // Told again after its class did not fit, it tries again.
        if (m_linked == frame.class_name && m_error != Error::Setup)
            return;

        m_linked = frame.class_name;
        keep_class(frame.class_name);

        // Its class is settled anew, also after one it could not join with.
        stop_joining();
        m_attempted.reset();

        if (m_error == Error::Setup)
            m_error.reset();

        if (!m_error)
            settle(Status::Waiting, "");
    }

    /// The class linked to this device is its own from now on, also after a reboot; unlinked, the one it declares.
    void keep_class(const std::string& class_name) {
        if (class_name.empty() || m_class_name != class_name)
            m_class_name = on_link ? on_link(class_name) : class_name;
    }

    /// The class this device plays by this setup: the one the root told it in this run, else the one the setup links
    /// to it, else its row's, else its own. The root's is never linked.
    std::string own_class(const Setup& setup) const {
        const auto* said = m_is_root ? nullptr : setup.device(m_mac);

        if (m_linked)
            return *m_linked;

        return said && said->link ? *said->link : played_class(own_row(setup), m_class_name);
    }

    /// Binds each of the hardware's events, so that it reaches the device adapter by its name.
    template <typename... Events>
    void bind(const utility::type_list::type<Events...>*) {
        (bind_event<Events>(), ...);
    }

    template <typename Event>
    void bind_event() {
        auto handler = [this](const Event&) { input(std::string(events::event_name<Event>()), m_now); };

        if constexpr (requires { m_hardware.template on<Event>(handler); })
            m_hardware.template on<Event>(handler);
        else
            m_hardware.template registerHandler<Event>(handler);
    }

    /**
     * Runs a step of the loaded run. Whatever it throws stops the run as a hard error: its own code if it knows one,
     * `Error::Memory` for a failed allocation, else `Error::Internal`; so does a run that reports one.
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

        if (m_run) {
            if (const auto failed = m_run->error())
                fail(*failed, m_run->problem());
        }
    }

    /// Stops the game on this device until a new run: the run is unloaded, so nothing is input, sent or acknowledged.
    void fail(Error error, std::string problem) {
        m_error = error;

        if (on_failure)
            on_failure(error, m_run_id, problem);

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
        const auto* row = own_row(setup);
        const auto played = own_class(setup);
        auto out = validate_setup(index, setup, row, played);

        if (!played.empty())
            std::ranges::move(join_problems(index, m_mac, m_mac, row, m_device_type, played), std::back_inserter(out));

        return out;
    }

    /// The session must carry exactly the environment values the game declares.
    static void check_environment(const PackageIndex& index, const Session& session) {
        const auto matches = std::all_of(index.environment.begin(), index.environment.end(), [&](const auto& init) {
            return std::any_of(session.environment.begin(), session.environment.end(),
                               [&](const auto& value) { return value.code == init.code; });
        });

        if (!matches || session.environment.size() != index.environment.size())
            throw std::runtime_error("session environment does not match the game");
    }

    /// Fetch and keep everything reachable from the register.
    void follow_register() {
        const auto session_id = m_device.state().session;
        const std::pair state{session_id, m_library._version};

        if (m_device.state().seq == 0 || m_followed == state)
            return;

        m_followed = state;
        std::vector<std::uint64_t> ids{session_id};
        const auto* item = m_library.find(session_id);

        if (item && item->kind == ObjectKind::Session) {
            const auto session = decode_session(m_library.read(session_id));
            ids.push_back(session.setup);
            ids.push_back(session.game);
        }

        std::set<std::uint64_t> pinned(ids.begin(), ids.end());

        // The revision the session goes by, which may be neither its own nor the newest. `load` reports a game that this
        // firmware does not read.
        if (m_is_root && m_device.state().root == m_mac &&
            std::ranges::all_of(ids, [&](std::uint64_t id) { return m_library.contains(id); })) {
            try {
                pinned.insert(current().id);
            } catch (const std::runtime_error&) {
            }
        }

        m_library.pin(std::move(pinned));
        m_replicator.require(std::move(ids));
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

        if (control.run != m_run_id)
            switch_run(control.run);

        // The root listed it before it was off, and it boots into an older word: the list counts.
        if (m_status == Status::Unassigned && control.member(m_mac))
            settle(Status::Waiting, "");

        // A stored id never changes content: only a missing object, or this device being listed, is worth another
        // attempt.
        const std::pair attempt_key{m_library._version, control.member(m_mac) != nullptr};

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

    /// The old run's histories go first; they wrote to the journal's previous session, which a new run released.
    void switch_run(std::uint64_t run) {
        m_card.class_index = GuestFrame::no_class;
        unload();
        m_run_id = run;
        m_attempted.reset();
        m_linked.reset();
        m_status = Status::Waiting;
        m_problem.clear();
        m_error.reset();
        stop_joining();
    }

    void stop_joining() {
        if (std::exchange(m_joining, false))
            m_airtime.flood().adapt(false);
    }

    void unload() {
        m_full = nullptr;
        m_partial = nullptr;
        m_run.reset();
        m_shown.reset();
    }

    /// A command goes out at once, if a token is free; nothing else is sent outside `poll`.
    void push(std::uint64_t local_ms) {
        m_airtime.poll(local_ms, Airtime::Priority::Command);
    }

    /// Tells the run the original sender of a frame, whatever it is.
    void heard(std::uint64_t sender, std::uint64_t local_ms) {
        if (m_run)
            m_run->heard(sender, local_ms);
    }

    void settle(Status status, std::string problem) {
        m_status = status;
        m_problem = std::move(problem);
    }

    /// Whether an object needed now is stored; otherwise records what is awaited.
    bool available(std::uint64_t id, const char* kind) {
        if (m_library.contains(id))
            return true;

        m_problem = std::string("waiting for ") + kind + " " + detail::hex_number(id, 16);
        return false;
    }

    /// The setup row that matches this device by its MAC or its persistent name, or none.
    const Setup::Row* own_row(const Setup& setup) const {
        const auto index = setup.device_row(m_mac, m_replicator.identifier());
        return index ? setup.row(*index) : nullptr;
    }

    /// This device's membership with the class it plays (`own_class`).
    Member own_member(const PackageIndex& index, const Setup& setup) const {
        const auto row = setup.device_row(m_mac, m_replicator.identifier());
        return {.id = m_mac,
                .class_index = static_cast<std::uint8_t>(*index.find_class(own_class(setup))),
                .row = row.value_or(Member::no_row)};
    }

    /// Why this device cannot join with its class, or empty. Whole-setup problems are the root's to report.
    std::string own_problems(const PackageIndex& index, const Setup& setup, std::uint64_t root) const {
        std::string out;

        for (const auto& problem :
             join_problems(index, root, m_mac, own_row(setup), m_device_type, own_class(setup))) {
            out += out.empty() ? "" : "; ";
            out += problem.text;
        }

        return out;
    }

    /// Root: its own membership, once its class passes the checks every device runs on itself; none without a class.
    std::optional<Member> self_member(const PackageIndex& index, const Setup& setup) const {
        const auto played = own_class(setup);

        if (played.empty())
            return std::nullopt;

        require_none(join_problems(index, m_mac, m_mac, own_row(setup), m_device_type, played));
        return own_member(index, setup);
    }

    /**
     * Root: lists a device whose join names this run, a class another device may play: a resident class, not the
     * singleton, and a row of the setup or none. Devices are trusted to have checked the rest themselves. A refused
     * device is not listed. One whose class is not the one the organizer linked
     * to it, or that waits for one, is told its class instead. The members' push is the device's acknowledgement,
     * pushed again to a listed device.
     */
    void join(const JoinFrame& frame, std::uint64_t local_ms) {
        const auto& control = m_device.state();

        if (!m_is_root || control.seq == 0 || control.root != m_mac || frame.run != control.run)
            return;

        if (m_heard.size() < MembersPacket::max_members || m_heard.contains(frame.id)) {
            const auto waits = frame.class_index == JoinFrame::no_class ? control.run : 0;
            m_heard[frame.id] = {.type = frame.type, .name = frame.name, .at_ms = local_ms, .waiting_run = waits};
        }

        const auto& [session, version, setup_id, setup, index] = current();

        if (!control.member(frame.id)) {
            const auto* said = setup.device(frame.id);
            const auto* link = said && said->link ? &*said->link : nullptr;
            const auto its_class =
                frame.class_index < index.classes.size() ? index.classes[frame.class_index].name : std::string{};

            if (link && *link != its_class) {
                tell(frame.id, *link);
                return;
            }
        }

        const auto row = frame.row == Member::no_row || frame.row < setup.rows.size();

        if (frame.class_index >= index.classes.size() || index.classes[frame.class_index].guest ||
            index.classes[frame.class_index].singleton || !row)
            return;

        if (m_device.join({.id = frame.id, .class_index = frame.class_index, .row = frame.row}, local_ms))
            push(local_ms);
    }

    /// A device without a class in this game waits for the organizer to link one, and meanwhile relays and passes
    /// publications on for the others in a full-root session.
    void wait_for_class(const Register& control, const Session& session, const Setup& setup,
                        std::string problem = "unassigned") {
        open_run(control, session, setup, nullptr);
        m_joiner.wait();
        settle(Status::Unassigned, std::move(problem));
    }

    /// Session, then setup, then game: a device that has no class stops before it needs the game.
    void attempt(const Register& control) {
        if (!available(control.session, "session"))
            return;

        const auto session = decode_session(m_library.read(control.session));

        if (session.root != control.root)
            throw std::runtime_error("session root does not match run control");

        if (!available(session.setup, "setup"))
            return;

        const auto setup = decode_setup(m_library.read(session.setup));
        const bool listed = control.member(m_mac) != nullptr;

        if (!m_is_root && !listed) {
            const auto* said = setup.device(m_mac);

            // The setup wins over what the device kept of an earlier link.
            if (!m_linked && said && said->link)
                keep_class(*said->link);

            if (own_class(setup).empty()) {
                wait_for_class(control, session, setup);
                return;
            }
        }

        if (!available(session.game, "game"))
            return;

        // Only the index is read here; class code is read range by range as it is loaded.
        const auto index = decode_package_index(m_library.package_source(session.game));

        // Partial root distributes packages and run control, without replay or archival.
        if (!supports_root(session.root_type, index.required_root))
            throw std::runtime_error("session root does not support this game");

        // A game with a partial root built before the partial-root runtime (ABI 1) asked devices to commit their own
        // Bayou histories.
        if (index.required_root == RootType::Partial && index.execution != PackageIndex::Execution::Partial)
            throw HardError(Error::Package,
                            "rebuild this game: games with a partial root run on the partial-root runtime");

        // Loading never depends on what the root has heard; commands check device adapters against that.
        if (m_is_root)
            check_root_session(session, index, setup);
        else
            check_environment(index, session);

        // Until the register lists it, a device checks its own class, asks to join and routes for the others
        // meanwhile. Once listed, it plays the class it is listed with, whatever it declares now.
        if (!m_is_root && !listed) {
            // A class of another game is none here.
            if (!index.find_class(own_class(setup))) {
                wait_for_class(control, session, setup);
                return;
            }

            if (const auto problem = own_problems(index, setup, session.root); !problem.empty()) {
                const auto* said = setup.device(m_mac);
                const auto* row = own_row(setup);

                // One that nobody gave it here it only has of another game, or of another time.
                if (m_linked || (said && said->link) || (row && !row->class_name.empty()))
                    fail(Error::Setup, problem);
                else
                    wait_for_class(control, session, setup, problem);

                return;
            }

            if (!m_run)
                open_run(control, session, setup, nullptr);

            if (!std::exchange(m_joining, true)) {
                m_joiner.start(own_member(index, setup));
                m_airtime.flood().adapt(true);
            }

            settle(Status::Waiting, "joining");
            return;
        }

        m_joining = false;
        open_run(control, session, setup, &index);

        m_library.touch(session.game);
        settle(Status::Loaded, "");
    }

    /**
     * A partial-root session or a package of ABI 2 runs as a `PartialRun`, a game with a full root under "always" as a
     * `FullRun`: its routing and, unless this device only routes for the others (`index` null), its
     * histories. A device that is not a member, unassigned or joining, does not need the game: in a full-root session
     * it routes for the others, in a partial-root session it plays nothing.
     */
    void open_run(const Register& control, const Session& session, const Setup& setup, const PackageIndex* index) {
        // The old run goes first: it detaches its sources and resets the flood TTL, which the new one then sets.
        unload();
        RunResident resident{.mac = m_mac, .is_root = m_is_root, .device_type = m_device_type, .random = m_random};
        const auto partial =
            index ? index->execution == PackageIndex::Execution::Partial : session.root_type == RootType::Partial;

        if (partial) {
            auto run = std::make_unique<PartialRun>(std::move(resident), m_device, m_airtime, m_library, control,
                                                    session, setup, index, m_sensors);
            m_partial = run.get();
            m_run = std::move(run);
            return;
        }

        if constexpr (std::same_as<Log, chronicler::Chronicler>) {
            auto run = std::make_unique<FullRun>(std::move(resident), m_device, m_airtime, m_library, m_services,
                                                 control, session, setup, index, m_sensors);
            m_full = run.get();
            m_run = std::move(run);
        } else {
            throw HardError(Error::Package, "games with a full root need a Chronicler journal on this device");
        }
    }
};

} // namespace bricks::tet
