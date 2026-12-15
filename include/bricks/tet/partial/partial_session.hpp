#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/bayou/relay.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/guests/host.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/partial/invariants.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/record_uplink.hpp"
#include "bricks/tet/partial/render_reads.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/root_views.hpp"
#include "bricks/tet/partial/roster.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/partial/timeline_events.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/radio/publication_traffic.hpp"
#include "bricks/tet/session.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/// The package's LVar slots in wire order: its environment fields as a partial-root runtime class lists them, one per
/// key value.
inline std::vector<LvarTable::Slot> lvar_slots(const bayou::SessionGame& game) {
    std::vector<LvarTable::Slot> out;

    for (std::size_t i = 0; i < game.target_count(); ++i) {
        const auto lvar = game.lvar_description(i);

        if (lvar.field.scope != bayou::FieldScope::Environment)
            continue;

        for (std::uint32_t slot = 0; slot < lvar.slots; ++slot)
            out.push_back({.code = lvar.field.code, .key = slot, .kind = lvar.kind, .max = lvar.max});
    }

    return out;
}

/// Every timeline event's data bytes, which every class registers: what a timeline event of each type carries.
inline TimelineEvents::DataBytes timeline_event_bytes(const bayou::SessionGame& game) {
    return [&game](std::uint8_t type) -> std::optional<std::size_t> {
        if (type == 0 || type > TimelineEntry::last_game_type)
            return std::nullopt;

        return game.data_bytes(bayou::SessionGame::Entry::Reaction, type);
    };
}

/// A lasting timeline event type's length in ms of game time, from its data (`TimelineEvents::Length`).
inline TimelineEvents::Length lasting_length(const bayou::SessionGame& game) {
    return [&game](std::uint8_t type, std::span<const std::uint8_t> data) -> std::optional<std::uint32_t> {
        const auto lasting = game.lasting(type);
        return lasting ? std::optional(game.lasting_ms(*lasting, data)) : std::nullopt;
    };
}

/**
 * @brief A session of a game with a partial root (of the format version, `format.hpp`): the device's or the root's play, timeline events and the
 * state carrier.
 *
 * The plan picks components by role, for the class the register lists this device with. A device with a part:
 * `LocalPlay` with its `Outbox`, `TimelineEvents` that apply the register's timeline events through it in order, and
 * the `StateCarrier`. The root, which declares the root class: `RootPlay` with its `AckBatch`, which pushes each
 * timeline event into the register's timeline
 * (`Device::push`), and the `StateCarrier`. Anything else plays nothing. A timeline event the timeline cannot take is
 * refused and the game goes on (`warning`); after a restart, the root pushes those its records hold and the register
 * lacks.
 * Device input is taken only
 * while the session is active; the root's organizer events also while paused. So are a device's `onEnter` and `onLeave`
 * events, which every advertisement heard and every poll looks for (`LocalPlay::meet`), and its ticks, made before
 * them, before any input and before a timeline event is applied (`LocalPlay::tick`). A run of tick firings closes at a
 * pause (`LocalPlay::control`). An event that reads
 * physical state polls the device adapter's poll function over the hardware's `Sensors`. Transaction offers and answers
 * (`0xc5`, `0xc6`) go to `LocalPlay` from the resident that is the frame's sender, also while paused, and its
 * frames go out as their own airtime source; every poll gives up the transactions past their time.
 * A full journal stops the session with `Error::StorageFull`, a journal that no longer replays with `Error::Journal`. See
 * docs/architecture.md.
 *
 * A game with a full root in the default mode runs here too
 * (docs/full-root.md). A device sends every
 * record but a `P` to the root through a `RecordUplink` in place of the outbox, which is also its journal's reclaiming
 * policy; the root keeps `RootViews` of every device, which `RootPlay` archives and replays. Publications
 * (`bayou::PublicationTraffic`) carry the root's committed global values of each device, keyed by its place in the
 * register plus two. Every device relays others' records to the root and its acks back (`bayou::Relay`, docs/radio.md). While the session is
 * paused the organizer may correct a device (`correct`): the root sends the correction (`0xc7`) until the device's `X`
 * record arrives, and a device applies one only while it knows the session is in the phase the correction names
 * (docs/full-root.md). In provisioning, under either root, the organizer sets values of devices and of cards held to a
 * host the same way; a host writes a card's to the card at its next visit (docs/sessions.md). Under
 * `corrections: "liveCorrections"` the organizer corrects a device at any time, a merge that applies goes to its event's
 * device as a correction too (`RootPlay::take_back`), and a device applies these at once (docs/full-root.md). The root checks the package's game invariants over every
 * device's actual state at most once a second after a change, warning of one two checks in a row find, and over a
 * correction's result before it is issued (`preview`): warnings, never refusals
 * (docs/full-root.md).
 *
 * A game with shared values also spreads them (`shared::Gossip`): a device's are in its `LocalPlay`, the root's in its
 * `RootPlay` (docs/radio.md).
 *
 * A device whose class hosts guest classes runs their visits (`visit`, `bayou::Host`): the guest's event is the
 * device's own, its requests go out through its outbox and, under a full root, its `V` record to the root, which keeps
 * the guest's views from it (docs/cards.md).
 */
template <chronicler::Journal Log> class BasicPartialSession final : public Session {
  public:
    using Device = BasicDevice<Log>;
    using Outbox = BasicOutbox<Log>;
    using LocalPlay = BasicLocalPlay<Log>;
    using RootPlay = BasicRootPlay<Log>;
    using RecordUplink = BasicRecordUplink<Log>;

    using Game = bayou::SessionGame;

    /// The root checks the invariants at most this often, in ms of its clock.
    static constexpr std::uint64_t invariants_every_ms = 1000;

    /**
     * @param index The game, or null on a device that plays no part. In a session of a full root such a device only
     * relays (`relay`).
     * @param sensors The device's hardware, which the poll function reads; it outlives the session.
     * @throws HardError With `Error::Journal` if the session's records no longer replay; other exceptions if the class
     * cannot be loaded.
     */
    BasicPartialSession(SessionResident resident, Device& device, Airtime& airtime, const Library& library,
                        const Register& control, const Setup& setup, const PackageIndex* index,
                        const Sensors& sensors)
        : m_resident(std::move(resident)), m_device(device), m_airtime(airtime), m_sensors(sensors) {
        const auto& own = m_resident.own;

        if (!index || !own) {
            // It relays for those out of the root's reach, as any device under a full root does.
            if (!m_resident.is_root && (index ? index->required_root : control.root_type) == RootType::Full) {
                m_relay = std::make_unique<bayou::Relay>();
                m_relay->open(control.root, static_cast<std::uint32_t>(control.session));
                m_airtime.attach(m_passing, Airtime::Priority::Session);
                m_attached.push_back(&m_passing);
            }

            return;
        }

        const auto code = library.package_code(control.game);
        const auto plan = carrier_plan(*index, own->class_index, m_resident.device_type);
        m_full_root = index->required_root == RootType::Full;
        m_live = m_full_root && index->reconciliation == Reconciliation::Always;
        m_setup = setup;
        m_keys = index->keys;

        for (const auto& type : index->classes)
            m_guests.push_back(type.guest.has_value());

        const auto engine = std::make_shared<bayou::JsEngine>(Game::arena_bytes);

        if (!m_resident.is_root)
            load_host(*index, code, own->class_index, bayou::CardStore::session_tag(control.root, control.session), engine);

        m_game = bayou::load_class<Game>(*index, code, own->class_index,
                                         index->adapter_range(own->class_index, m_resident.device_type), engine);
        m_game->bind(m_resident.bind);
        m_game->setup_names(m_setup.names);
        m_slots = lvar_slots(*m_game);
        m_carrier = std::make_unique<StateCarrier>(m_resident.random, m_slots, plan);

        if (m_full_root)
            open_publications(static_cast<std::uint32_t>(control.session), *index);

        // The root is the relayed frames' destination and relays nothing.
        if (m_full_root && !m_resident.is_root) {
            m_relay = std::make_unique<bayou::Relay>();
            m_relay->open(control.root, static_cast<std::uint32_t>(control.session));
        }

        // The devices the session expects, the root among them: the setup's rows of devices, or those admitted.
        m_devices = std::max({static_cast<std::size_t>(std::ranges::count_if(setup.rows, &Setup::Row::device)),
                              control.admitted.size(), std::size_t{1}}) -
                    1;

        // A session that cannot open (a journal it cannot replay) leaves no pointer to itself behind: its destructor does
        // not session. `open_records` hands the journal one, `attach` the airtime.
        try {
            open(control.session, resolve_environment(*index, setup, control.seed()), own->class_index, *index, code);
        } catch (...) {
            if (m_local && m_full_root)
                m_device.journal().use(nullptr);

            throw;
        }

        attach();

        if (m_views)
            m_capacity = archive_warning(m_devices, index->expected_hours);
    }

    ~BasicPartialSession() override {
        if (m_local && m_full_root)
            m_device.journal().use(nullptr);

        for (auto* source : m_attached)
            m_airtime.detach(*source);

        if (!m_attached.empty())
            m_airtime.flood().adapt(false);
    }

    BasicPartialSession(const BasicPartialSession&) = delete;
    BasicPartialSession& operator=(const BasicPartialSession&) = delete;

    /// Device input only while the session is active; the root's organizer events also while it is paused.
    bool input(const std::string& hardware_event, std::uint64_t local_ms, EventParameters parameters) override {
        m_now = local_ms;
        check_clock(local_ms);

        if (m_local) {
            if (!m_device.active())
                return false;

            // Ticks whose period has come go first, so the journal holds what happened in order.
            m_local->tick(time(local_ms));
            return m_local->input(hardware_event, time(local_ms), parameters) == LocalPlay::Result::Applied;
        }

        return m_root && m_root->input(hardware_event, adapter_time(local_ms), parameters) == RootPlay::Result::Applied;
    }

    std::span<const bayou::RuntimeParam> runtime_params() const override {
        return m_root ? m_game->params() : std::span<const bayou::RuntimeParam>{};
    }

    bool step(std::size_t step, std::uint64_t local_ms, std::uint64_t at = 0) override {
        m_now = local_ms;

        if (at != 0)
            m_preparing = {.at = at, .step = static_cast<std::uint32_t>(step + 1)};

        const auto made = m_root && m_root->step(step, time(local_ms)) == RootPlay::Result::Applied;
        m_preparing.reset();
        return made;
    }

    std::optional<std::uint32_t> lasting_ms(std::uint8_t type, std::span<const std::uint8_t> args) const override {
        return m_game ? lasting_length(*m_game)(type, args) : std::nullopt;
    }

    std::size_t step_bytes(std::size_t step) const override {
        if (!m_root || !m_game || !m_game->step(step))
            return 0;

        return Timeline::event_fixed_bytes + m_game->widest_timeline_event();
    }

    bool change(const bayou::RuntimeParam& param, std::uint32_t value, std::uint64_t local_ms) override {
        m_now = local_ms;
        return m_root && m_root->change(param, value, time(local_ms)) == RootPlay::Result::Applied;
    }

    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                 std::optional<std::int8_t> rssi, std::span<const DeviceId> to) override {
        m_now = local_ms;
        heard(sender, local_ms);

        if (m_relay && !m_game && !bytes.empty())
            m_relay->receive(sender, bytes, local_ms);

        if (!m_game || bytes.empty())
            return;

        if (m_views)
            hear(bytes, local_ms);

        if (m_carrier->receive(sender, bytes, local_ms, rssi)) {
            meet(local_ms);
            return;
        }

        if (bytes[0] == OfferFrame::tag || bytes[0] == AnswerFrame::tag) {
            exchanged(sender, bytes, local_ms, to);
            return;
        }

        if (bytes[0] == CorrectionFrame::tag) {
            corrected(bytes);
            return;
        }

        if (m_gossip && m_gossip->receive(bytes, local_ms))
            return;

        if (m_full_root && m_publications.receive(sender, bytes, local_ms))
            return;

        // The root's acks go on to this device's own uplink: one may be for both.
        if (m_relay)
            m_relay->receive(sender, bytes, local_ms);

        if (m_local) {
            if (m_full_root)
                m_records.receive(bytes);
            else
                m_outbox.receive(bytes);

            return;
        }

        // A request counts by the device it names: the mesh relays it, so the sender need not be that resident.
        if (bytes[0] != RequestFrame::tag)
            return;

        // A duplicate from the device itself is sent again because its ack did not arrive: the root's flood missed.
        // Another device's copy, carried here, is not.
        const auto duplicates = m_root->_duplicates;
        m_root->receive(bytes);

        if (m_root->_duplicates != duplicates && sender_of(bytes) == sender)
            m_airtime.flood().missed(local_ms);
    }

    void heard(std::uint64_t sender, std::uint64_t local_ms) override {
        if (m_relay)
            m_relay->heard(sender, local_ms);

        if (m_views && m_views->device(sender))
            m_heard.at(sender) = local_ms + 1;
    }

    /// Pushes or applies the timeline's events, then fires the ticks and a scheduled event that are due while the session is
    /// active.
    void poll(std::uint64_t local_ms) override {
        m_now = local_ms;

        if (!m_game)
            return;

        check_clock(local_ms);
        push_timeline(local_ms);
        join_members();
        check_invariants(local_ms);
        meet(local_ms);
        if (m_local)
            m_timeline.poll(m_device.state().timeline, time(local_ms).session, m_local->ongoing());

        // Timeline entries heard late, placed at their time if the game says so (docs/sessions.md#late-entries).
        if (m_local)
            m_local->late(m_device.state().timeline, time(local_ms));

        // Not while paused, when the organizer corrects and ends the game by what the root has.
        m_records.give_way(m_gossip && m_device.active());

        // Transactions go on while paused, so a pause strands nothing; game time stands still then.
        if (m_local)
            m_local->expire(time(local_ms));

        if (m_root) {
            m_root->settle(time(local_ms).session);
            m_root->take_back();
        }

        if (!m_device.active())
            return;

        if (m_local)
            m_local->due(time(local_ms));
        else
            m_root->due(time(local_ms));
    }

    std::optional<std::uint32_t> render(std::uint64_t local_ms, const std::optional<Guest>& guest,
                                        const RenderEvent& event, std::uint32_t dt) override {
        if (!m_game || !m_game->has_renderer())
            return std::nullopt;

        // The adapter reads shared values, and the environment's LVars as this resident heard them; what it read is kept,
        // so that a change of it renders again (`heard_changed`).
        struct Ended {
            RenderReads& reads;
            ~Ended() {
                reads.end();
            }
        };

        if (!m_local) {
            const typename RootPlay::Live reads(*m_root);
            m_render_reads.begin(reads);
            const Ended ended{m_render_reads};
            const auto at = adapter_time(local_ms);
            m_rendered_underway = m_underway;
            return m_game->render(m_root->state(), at, guest, event, dt, &m_render_reads);
        }

        const Interactions::Live reads(m_local->interactions(), time(local_ms));
        m_render_reads.begin(reads);
        const Ended ended{m_render_reads};
        m_rendered_underway = m_local->ongoing();
        return m_game->render(m_local->state(), time(local_ms), guest, event, dt, &m_render_reads);
    }

    bool heard_changed(std::uint64_t local_ms) override {
        if (!m_game || !m_game->has_renderer())
            return false;

        // A lasting timeline event that started or ended renders again, also where no state changed with it.
        if (!m_local) {
            const typename RootPlay::Live reads(*m_root);
            adapter_time(local_ms);
            return m_render_reads.changed(reads) || m_underway != m_rendered_underway;
        }

        const Interactions::Live reads(m_local->interactions(), time(local_ms));
        return m_render_reads.changed(reads) || m_local->ongoing() != m_rendered_underway;
    }

    std::string state_text(std::uint64_t local_ms) override {
        if (!m_game)
            return {};

        // LVars as the render reads them: as this resident heard them.
        if (m_local) {
            const Interactions::Live reads(m_local->interactions(), time(local_ms));
            return m_game->state_text(m_local->state(), &reads);
        }

        if (!m_root)
            return {};

        const typename RootPlay::Live reads(*m_root);
        return m_game->state_text(m_root->state(), &reads);
    }

    std::uint32_t failures() const noexcept override {
        return m_local ? m_local->failures() : 0;
    }

    std::optional<FailedTrade> last_failure() const override {
        return m_local ? m_local->last_failure() : std::nullopt;
    }

    std::span<const std::uint8_t> view() const noexcept override {
        if (m_local)
            return m_local->state();

        return m_root ? std::span<const std::uint8_t>(m_root->state()) : std::span<const std::uint8_t>{};
    }

    std::optional<Error> error() const override {
        if ((m_local && m_local->full()) || (m_root && m_root->full()))
            return Error::StorageFull;

        return std::nullopt;
    }

    std::string problem() const override {
        if (m_root && m_root->oversized())
            return "the root's snapshot outgrew one journal record; input stops until a new session";

        return error() ? "device journal full: the session's records are not stored; input stops until a new session"
                       : std::string{};
    }

    /// The root admitted this device as `owner`: its records name that number from now on.
    void admitted(std::uint32_t owner) override {
        m_resident.owner = owner;

        if (m_local && m_full_root)
            m_records.readmitted(owner);
    }

    /// Timeline events the timeline refused; under a full root, a journal too small for the game and the devices whose
    /// records no longer apply.
    std::string warning() const override {
        auto out = m_root && m_root->refused() ? timeline_warning(m_root->refused()) : std::string{};

        if (!m_capacity.empty())
            out += (out.empty() ? "" : "; ") + m_capacity;

        for (const auto& device :
             m_views ? m_views->devices() : std::span<const std::unique_ptr<RootViews::Device>>{}) {
            if (device->broken.empty())
                continue;

            std::array<char, 13> id{};
            std::snprintf(id.data(), id.size(), "%012llx", static_cast<unsigned long long>(device->id));
            out += (out.empty() ? "device " : "; device ") + std::string(id.data()) +
                   " is no longer replayed: " + device->broken;
        }

        constexpr auto severity = shared::Application::ManualHighSeverity;

        if (const auto count = m_root && m_root->order() ? m_root->order()->conflicts(severity) : 0)
            out += (out.empty() ? "conflicts: " : "; conflicts: ") + std::to_string(count);

        for (const auto& violation : m_violations)
            out += (out.empty() ? "" : "; ") + Invariants::describe(violation);

        if (!m_unchecked.empty())
            out += (out.empty() ? "invariants not checked: " : "; invariants not checked: ") + m_unchecked;

        return out;
    }

    /// The game invariants that did not hold at the last two checks; a full root only.
    std::span<const Invariants::Violation> violations() const {
        return m_violations;
    }

    /**
     * Root, under a full root: the game invariants that would not hold were device `device` corrected with `writes`
     * (`correct`), over a copy of its actual view: a warning, the correction may be issued all the same.
     * @throws std::invalid_argument If this is not a full root or no device of the session has that id.
     * @throws std::runtime_error If the check itself fails: out of memory or time.
     */
    std::vector<Invariants::Violation> preview(DeviceId device, std::span<const Correction::Write> writes) {
        const auto* target = m_views ? m_views->device(device) : nullptr;

        // A partial root checks no invariants, and a card in provisioning is no device of the views: `correct` decides.
        if (!m_invariants || !target)
            return {};

        auto actual = target->view->actual();
        Correction{.device = device, .writes = {writes.begin(), writes.end()}}.apply(
            m_views->class_game(target->class_index), actual);
        auto devices = snapshot();

        for (auto& entry : devices) {
            if (entry.id == device)
                entry.state = &actual;
        }

        return m_invariants->check(devices);
    }

    /**
     * Root: the organizer's values for device `device`, or for card `device` of class `card` held to a host, `writes`
     * absolute (`RootPlay::correct`): under a full root while paused after the first start, or under
     * `corrections: "liveCorrections"` at any time; under either root in provisioning; a card's only in provisioning.
     * Returns its number.
     * @throws std::invalid_argument If this is no root, it is not the time, or `RootPlay::correct` refuses.
     * @throws std::runtime_error If the journal is full.
     */
    std::uint32_t correct(DeviceId device, std::span<const Correction::Write> writes,
                          std::optional<std::uint8_t> card = std::nullopt) {
        const auto& control = m_device.state();
        const auto provisioning = m_device.provisioning();

        if (!m_root)
            throw std::invalid_argument("only the root sets values");

        // Under live corrections a device's values go at any time, tied to no phase; in provisioning they are its.
        const auto live = m_live && !provisioning && !card;

        if (!live && (m_device.active() || (!provisioning && (!m_views || control.timeline.boundaries() < 2))))
            throw std::invalid_argument(m_views ? "a device is corrected only while the session is paused"
                                                : "values are set only in provisioning");

        const bayou::SessionGame* game = nullptr;

        if (card) {
            if (!provisioning)
                throw std::invalid_argument("a card's values are set only in provisioning");

            if (*card >= m_guests.size() || !m_guests[*card])
                throw std::invalid_argument("no card of the session has that id");

            game = m_views ? &m_views->class_game(*card) : nullptr;
        } else if (m_views) {
            const auto* target = m_views->device(device);

            if (!target)
                throw std::invalid_argument("no device of the session has that id");

            if (target->owner == 0)
                throw std::invalid_argument("a guest is not corrected");

            game = &m_views->class_game(target->class_index);
        } else {
            const auto* admission = control.admission(device);

            if (!admission || device == m_resident.mac || m_guests.at(admission->class_index))
                throw std::invalid_argument("no device of the session has that id");
        }

        return m_root->correct(device, game, writes, live ? Correction::live : control.timeline.phase());
    }

    /// Root: a host says that it wrote correction `number` to card `card`.
    void prepared(DeviceId card, std::uint32_t number) {
        if (m_root && number != 0)
            m_root->corrections().delivered(card, number);
    }

    /// A host: the newest correction it wrote to card `card` in provisioning, or 0.
    std::uint32_t prepared(DeviceId card) const {
        const auto found = m_prepared.find(card);
        return found == m_prepared.end() ? 0 : found->second;
    }

    /// A host: grows when the card on its reader has new values to write, so that the hardware visits it again.
    std::uint32_t revisits() const {
        return m_revisits;
    }

    /**
     * Root, under a full root: the organizer's change of shared values (`RootPlay::change`). Returns its number.
     * @throws std::invalid_argument If this is not a full root, or `RootPlay::change` refuses.
     * @throws std::runtime_error If the journal is full.
     */
    std::uint32_t change(std::span<const shared::Part> parts, std::uint64_t local_ms) {
        if (!m_root || !m_views)
            throw std::invalid_argument("only a full root changes shared values");

        return m_root->change(parts, time(local_ms).session);
    }

    /**
     * Root, under a full root: the organizer's decision about a conflict (`RootPlay::decide`).
     * @throws std::invalid_argument If this is not a full root, or there is no such conflict.
     * @throws std::runtime_error If the journal is full.
     */
    void decide(DeviceId device, std::uint32_t when, shared::Decision decision) {
        if (!m_root || !m_views)
            throw std::invalid_argument("only a full root has conflicts");

        m_root->decide(device, when, decision);
    }

    /// The invariants that would not hold after such a change.
    std::vector<Invariants::Violation> preview(std::span<const shared::Part> parts) {
        if (!m_invariants || !m_root->changeable(parts))
            return {};

        auto devices = snapshot();
        std::vector<shared::Value> values(devices[0].shared.begin(), devices[0].shared.end());

        for (const auto& part : parts) {
            auto& value = values[part.slot].value;
            value = shared::Effect::of(m_game->shared()[part.slot], part.operation, part.amount).apply(value);
        }

        devices[0].shared = values;
        return m_invariants->check(devices);
    }

    /// See `Node::visit`.
    bayou::Host::Visit visit(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) override {
        if (!m_host)
            return {};

        if (!m_device.provisioning())
            return m_host->visit(card, input, time(local_ms), m_device.active(), *m_local, m_device.state().timeline);

        // The organizer's newest values for the card, written once.
        const bayou::Host::Prepare prepare = [this](DeviceId id, const bayou::SessionGame& game,
                                                    bayou::SessionGame::State& state) {
            const auto found = m_cards.find(id);

            if (found == m_cards.end() || found->second.number <= prepared(id) ||
                found->second.pause != m_device.state().timeline.phase())
                return false;

            found->second.apply(game, state);
            m_prepared[id] = found->second.number;
            return true;
        };

        return m_host->visit(card, input, time(local_ms), *m_local, m_device.state().timeline, prepare);
    }

    /// The hardware reports no guest on the reader: the host's guest is no neighbor; its `onLeave` for one that entered,
    /// once the session is active (`LocalPlay::leave`).
    void left(std::uint64_t local_ms) override {
        if (m_host && m_local)
            m_host->left(*m_local, time(local_ms), m_device.active());
    }

    /// The device's own play, or null on the root and on a device without a part.
    const LocalPlay* local() const {
        return m_local.get();
    }

    /// The root's play, or null on a device.
    const RootPlay* root() const {
        return m_root.get();
    }

    const StateCarrier* carrier() const {
        return m_carrier.get();
    }

    /// A device's timeline events applied so far.
    const TimelineEvents& timeline() const {
        return m_timeline;
    }

    /// This device's class, whose layouts read its records; nothing before a session loads.
    const Game* game() const {
        return m_game.get();
    }

    const Outbox& outbox() const {
        return m_outbox;
    }

    /// A device's records sent to a full root.
    const RecordUplink& records() const {
        return m_records;
    }

    /// A full root's views of its devices, or null.
    const RootViews* views() const {
        return m_views.get();
    }

    /// A full root: the local time it last heard device `id`, by any frame of it; none since boot.
    std::optional<std::uint64_t> heard(DeviceId id) const {
        const auto at = m_heard.get(id);
        return at ? std::optional(at - 1) : std::nullopt;
    }

    /// This resident's class: on a root, the root class, whose state `root()` holds.
    std::size_t class_index() const {
        return m_class_index;
    }

    /// Other devices' frames this device of a game with a full root carries, or null.
    const bayou::Relay* relay() const {
        return m_relay.get();
    }

    /// Publications of the root's committed global values under a full root; see docs/full-root.md.
    const bayou::PublicationTraffic& publications() const {
        return m_publications;
    }

    /// This device's own play, for tests that change how it plays (`LocalPlay::merging`).
    LocalPlay* local() {
        return m_local.get();
    }

  private:
    /// The device's transaction offers and answers as an airtime source, sent to neighbours only.
    class Exchange final : public Airtime::Source {
      public:
        explicit Exchange(const std::unique_ptr<LocalPlay>& play) : m_play(play) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            const auto frame = m_play ? m_play->exchange(local_ms, output) : std::nullopt;
            return frame ? std::optional(Airtime::Frame{.bytes = frame->bytes, .nearby = true, .to = frame->to})
                         : std::nullopt;
        }

      private:
        const std::unique_ptr<LocalPlay>& m_play;
    };

    /// What a resident under a full root passes on, as one airtime source: frames it relays, flooded, at most one per
    /// `relay_interval_ms` as through a `HistoryRouter`, and the publications, to neighbours only.
    class Passing final : public Airtime::Source {
      public:
        Passing(const std::unique_ptr<bayou::Relay>& relay, bayou::PublicationTraffic& publications)
            : m_relay(relay), m_publications(publications) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            if (m_relay && local_ms >= m_next_relay) {
                if (const auto bytes = m_relay->poll(local_ms, output)) {
                    m_next_relay = local_ms + relay_interval_ms;
                    return Airtime::Frame{.bytes = *bytes, .nearby = false};
                }
            }

            const auto bytes = m_publications.poll(local_ms, output);
            return bytes ? std::optional(Airtime::Frame{.bytes = *bytes, .nearby = true}) : std::nullopt;
        }

      private:
        static constexpr std::uint64_t relay_interval_ms = 1000;

        const std::unique_ptr<bayou::Relay>& m_relay;
        bayou::PublicationTraffic& m_publications;
        std::uint64_t m_next_relay = 0;
    };

    SessionResident m_resident;
    Device& m_device;
    Airtime& m_airtime;
    const Sensors& m_sensors;
    std::vector<LvarTable::Slot> m_slots;
    // The engine outlives the plays that run it.
    std::unique_ptr<Game> m_game;
    RenderReads m_render_reads; ///< What the last render read besides the state (`heard_changed`).
    std::unique_ptr<StateCarrier> m_carrier;
    Outbox m_outbox;
    AckBatch m_acks;
    TimelineEvents m_timeline;
    mutable bayou::OngoingEvents m_underway; ///< On the root, what its device adapter last read as underway.
    bayou::OngoingEvents m_rendered_underway; ///< What the last render read as underway (`heard_changed`).
    /// Root: while a prepared step of the schedule sends its event, when it takes effect (`step`).
    std::optional<typename Device::Prepared> m_preparing;
    std::unique_ptr<LocalPlay> m_local;
    std::unique_ptr<RootPlay> m_root;
    Exchange m_exchange{m_local};
    bool m_full_root = false; ///< A game with a full root.
    bool m_live = false;      ///< Under `corrections: "liveCorrections"`.
    Setup m_setup;
    std::vector<PackageIndex::Key> m_keys; ///< The package's setup keys, for `setup_row`.
    std::unique_ptr<bayou::Host> m_host; ///< The guest classes this device hosts, reading `m_setup`'s card rows.
    std::vector<bool> m_guests;          ///< By class index: a guest class, which no resident plays.
    std::map<DeviceId, Correction> m_cards;        ///< A host in provisioning: the newest values for each card held.
    std::map<DeviceId, std::uint32_t> m_prepared; ///< A host: by card, the newest correction written to it.
    std::uint32_t m_revisits = 0;
    RecordUplink m_records;
    std::unique_ptr<shared::Gossip> m_gossip; ///< In a game with shared values.
    bayou::PublicationTraffic m_publications;
    std::unique_ptr<bayou::Relay> m_relay; ///< On a device of a game with a full root; on the heap for its ring.
    Passing m_passing{m_relay, m_publications};
    std::unique_ptr<RootViews> m_views;
    PerDevice<std::uint64_t> m_heard; ///< A full root: per device of its views, when last heard plus one (`heard`).
    std::unique_ptr<RootViews::Values> m_own_values;
    std::unique_ptr<Invariants> m_invariants;          ///< A full root's game invariants, if the package has any.
    std::vector<Invariants::Violation> m_found;        ///< Those that did not hold when last checked.
    std::vector<Invariants::Violation> m_violations;   ///< Those of `m_found` that held at the check before too.
    std::string m_unchecked;                           ///< Why the invariants could not be checked, if so.
    std::optional<std::uint64_t> m_checked_at;         ///< When they were last checked.
    /// Records admitted, root events, devices in the views and shared writes counted then.
    std::tuple<std::uint64_t, std::uint32_t, std::size_t, std::uint32_t> m_checked;
    std::size_t m_class_index = 0; ///< This resident's class.
    std::size_t m_members = 0;                ///< Admissions joined to the views and publications.
    std::uint32_t m_session = 0;
    std::vector<Airtime::Source*> m_attached;
    std::uint64_t m_now =
        0; ///< Local time of the frame being handled: a timeline event applied from it is stamped with it.
    bool m_paused = true;    ///< The session was not active at the last `meet`: not started yet, or paused.
    std::string m_capacity;  ///< Under a full root, why the root's journal may not hold the game.
    std::size_t m_devices = 0; ///< The devices the session expects, but the root.

    /// The device an uplink frame names as its own, 0 if it does not read.
    static DeviceId sender_of(std::span<const std::uint8_t> bytes) {
        const auto frame = UplinkFrame::read(bytes);
        return frame ? frame->owner : 0;
    }

    /// Root: the lasting events underway at session time `now`, and the prepared events not yet in effect, which
    /// devices hold (`bayou::Ongoing`).
    std::size_t underway(const Timeline& timeline, std::uint64_t now) const {
        const auto gone = timeline.cancelled();
        std::size_t pending = 0;

        for (std::size_t i = 0; i < timeline._entries.size(); ++i)
            pending += timeline._entries[i].prepared() && !gone[i] && timeline._entries[i].effective() > now ? 1 : 0;

        return underway_at(timeline, *m_game, now + 1).size() + pending;
    }

    /// Root: the timeline events its records hold and the register's timeline lacks (`partial::push_timeline`).
    void push_timeline(std::uint64_t local_ms) {
        if (m_root)
            partial::push_timeline(m_device, *m_root, local_ms, m_preparing);
    }

    /// A running session whose clock passed u32 stops with the hard error `Clock` (docs/troubleshooting.md).
    void check_clock(std::uint64_t local_ms) {
        if (m_device.active())
            static_cast<void>(m_device.time(local_ms));
    }

    bayou::DeviceTime time(std::uint64_t local_ms) const {
        return {.now = local_ms,
                .game = m_device.game_time(local_ms),
                .session = m_device.session_time(local_ms),
                .left = m_device.left(local_ms),
                .paused = !m_device.active(),
                .provisioning = m_device.provisioning(),
                .ongoing = m_local ? &m_local->ongoing() : nullptr};
    }

    /**
     * The time a device adapter reads at `local_ms`: as `time`, and on the root the lasting timeline events underway by
     * its timeline (`underway_at`), which its adapter's `game.lasting` reads.
     */
    bayou::DeviceTime adapter_time(std::uint64_t local_ms) const {
        auto out = time(local_ms);

        if (m_root && m_game) {
            m_underway = underway_at(m_device.state().timeline, *m_game, std::uint64_t{out.session} + 1);
            out.ongoing = &m_underway;
        }

        return out;
    }

    /**
     * The ticks that are due, then neighbors entering and leaving the device's bindings, only while the session is active;
     * see `LocalPlay::tick` and `LocalPlay::meet`. A pause and a resume raise the session-control version.
     */
    void meet(std::uint64_t local_ms) {
        if (!m_local)
            return;

        if (!m_device.active()) {
            if (!std::exchange(m_paused, true))
                m_local->control();

            return;
        }

        const auto resumed = std::exchange(m_paused, false);

        if (resumed)
            m_local->control();

        m_local->tick(time(local_ms));
        m_local->meet(time(local_ms), resumed);
    }

    /// A full root notes that it heard the owner a record frame names, which another resident may have carried.
    void hear(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (bytes[0] != UplinkFrame::tag)
            return;

        if (const auto frame = UplinkFrame::read(bytes); frame && frame->session == m_session && m_views->device(frame->owner))
            m_heard.at(frame->owner) = local_ms + 1;
    }

    /**
     * A `0xc5` or `0xc6` frame from `sender`, the mesh's origin, for the devices `to` the mesh's header names: taken in
     * this session by a device with a part. An offer is for its one target; an answer names its initiator by its place
     * among the targets. Ticks whose period has come go first, as before any record.
     */
    void exchanged(DeviceId sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                   std::span<const DeviceId> to) {
        if (!m_local)
            return;

        const auto offer = to.size() == 1 ? OfferFrame::read(bytes, [&](std::uint8_t type) { return m_local->offer_bytes(type); })
                                          : std::nullopt;
        const auto answers = offer ? std::nullopt : AnswerFrame::read(bytes, to);
        const auto session = offer ? offer->session : answers ? answers->session : 0;

        if ((!offer && !answers) || session != m_session)
            return;

        if (m_device.active())
            m_local->tick(time(local_ms));

        if (offer)
            m_local->offer(sender, to[0], offer->class_index, *offer, time(local_ms));

        for (std::size_t i = 0; answers && i < answers->count; ++i)
            m_local->answer(sender, answers->answers[i], time(local_ms), answers->values_of(i));
    }

    /// A device: its correction in this session, applied at once if it is live, else only while it knows the session is
    /// in the correction's phase; a host in provisioning keeps the one for the card on its reader.
    void corrected(std::span<const std::uint8_t> bytes) {
        const auto frame = m_local ? CorrectionFrame::read(bytes) : std::nullopt;

        if (!frame || frame->session != m_session)
            return;

        const auto& control = m_device.state();
        const auto provisioning = m_device.provisioning();
        const auto phase = control.timeline.phase();
        const auto* held = m_host ? m_host->neighbor() : nullptr;

        for (const auto& correction : frame->corrections) {
            if (correction.pause == Correction::live) {
                if (m_live && correction.device == m_resident.mac)
                    m_local->correct(correction);

                continue;
            }

            if (m_device.active() || correction.pause != phase)
                continue;

            if (correction.device == m_resident.mac) {
                m_local->correct(correction);
                continue;
            }

            if (!provisioning || !held || held->card != correction.device || correction.number <= prepared(held->card))
                continue;

            const auto known = m_cards.find(held->card);

            if (known == m_cards.end() || known->second.number < correction.number) {
                m_cards[held->card] = correction;
                ++m_revisits;
            }
        }
    }

    /// Replays the session's records into the role's play. Anything replay throws is the journal's.
    void open(std::uint32_t session, const std::vector<EnvironmentValue>& environment, std::size_t own,
              const PackageIndex& index, const PackageCode& code) {
        m_session = session;
        m_class_index = own;

        const auto row = setup_row(m_resident.mac);
        std::vector<bayou::SetupEntry> external;

        for (const auto& value : environment)
            external.push_back({.key = value.code, .value = value.value});

        const bayou::SetupContext context{.mac = id_bytes(m_resident.mac), .session_seed = session, .row = row};

        try {
            if (m_resident.is_root) {
                m_root = std::make_unique<RootPlay>(*m_game, m_device.journal(), *m_carrier, m_acks);
                m_root->settle_ms = index.auto_merge_ms;
                m_root->expected_entries = m_devices * index.expected_hours * shared::Order::entries_per_device_hour;
                m_root->live = m_live;
                // A lasting or prepared event fits only while devices hold room for it among those underway, with
                // room to spare for devices whose clocks end theirs a little later (`bayou::Ongoing::max`).
                m_root->fits = [this](const TimelineEvent& timeline_event) {
                    const auto& timeline = m_device.state().timeline;
                    const auto held = m_game->lasting(timeline_event.type) || m_preparing;

                    if (held && underway(timeline, time(m_now).session) + 8 >= bayou::Ongoing::max)
                        return false;

                    return m_device.fits(timeline_event.type, m_root->args(timeline_event),
                                         m_preparing ? Timeline::prepared_bytes : 0);
                };
                m_root->on_timeline_event = [this](const TimelineEvent&) { push_timeline(m_now); };
                m_root->ongoing_at = [this](std::uint32_t made) {
                    return underway_at(m_device.state().timeline, *m_game, made);
                };
                m_root->corrections().phase = [this] {
                    return m_device.state().timeline.phase();
                };
                m_root->corrections().confirmed = m_full_root;

                if (m_full_root)
                    open_views(session, index, code, external);

                m_root->open(session, m_resident.mac, context, external);
                m_device.recovered_time(m_root->session());
            } else {
                m_local = std::make_unique<LocalPlay>(*m_game, m_device.journal(), *m_carrier, m_outbox);
                m_local->initiators = transaction_initiators(index, own, m_resident.device_type);
                m_local->late_pause = index.late_pause;

                if (!index.late_events.empty())
                    m_local->late_event = [late = index.late_events](std::uint8_t type) {
                        for (const auto& [listed, how] : late) {
                            if (listed == type)
                                return how;
                        }

                        return Late::Now;
                    };
                m_local->interactions().game_time = [this](std::uint64_t local_ms) {
                    return m_device.game_time_at(local_ms);
                };
                m_local->interactions().sensors = &m_sensors;
                m_local->interactions().guests = m_host.get();

                if (m_full_root)
                    open_records(session);

                m_local->open(session, m_resident.mac, context, external);

                // Ticks whose period came before the event go first, so the journal holds what happened in order. The
                // reaction runs at the game time of the event's place in the timeline, the same on every device.
                // A lasting one ends, and a prepared one begins, by this device's own clock, at the game time of its
                // end or its time (docs/sessions.md#lasting-events).
                m_timeline.open(
                    m_local->timeline_events(), timeline_event_bytes(*m_game),
                    [this](const TimelineEvent& timeline_event, std::uint32_t game_time, bool pending) {
                        if (m_device.active())
                            m_local->tick(time(m_now));

                        return m_local->timeline_event(timeline_event.number, timeline_event.type, timeline_event.data,
                                                       {.now = m_now, .game = game_time},
                                                       pending) == LocalPlay::Result::Applied;
                    },
                    [this](std::uint32_t number, TimelineEvents::Change change, std::uint32_t game_time) {
                        if (m_device.active())
                            m_local->tick(time(m_now));

                        const bayou::DeviceTime at{.now = m_now, .game = game_time};
                        const auto result = change == TimelineEvents::Change::Begin ? m_local->begin(number, at)
                                            : change == TimelineEvents::Change::End ? m_local->end(number, at)
                                                                                    : m_local->drop(number, at);
                        return result == LocalPlay::Result::Applied || result == LocalPlay::Result::Ignored;
                    },
                    lasting_length(*m_game));
            }

            start_values(environment);

            if (m_game->shares())
                m_gossip = std::make_unique<shared::Gossip>(
                    m_local ? static_cast<shared::Store&>(*m_local) : *m_root, session, m_local ? m_resident.mac : 0,
                    m_resident.random, [this](std::uint64_t local_ms) { return time(local_ms).session; });
        } catch (const HardError&) {
            throw;
        } catch (const std::bad_alloc&) {
            throw; // Error::Memory, not the journal's.
        } catch (const std::invalid_argument&) {
            throw; // Not a partial-root runtime class: the package's, not the journal's.
        } catch (const std::exception& error) {
            throw HardError(Error::Journal, std::string("the session's records do not replay: ") + error.what());
        }
    }

    /**
     * Joins the session's environment start values into the LVar table under `environment_id`, which no device has, as
     * a full root does: every device holds the session, so each joins them itself and none waits for a frame.
     */
    void start_values(const std::vector<EnvironmentValue>& environment) {
        const auto& table = m_carrier->lvars();

        for (const auto& start : environment) {
            const auto slot = table.slot_of(start.code, 0);

            if (!slot)
                continue;

            // A Flag's or Max's entry names no owner and stays within its range.
            const auto& kind = table.slot(*slot);
            const auto counter = kind.kind == bayou::LvarKind::Counter;
            const auto max = kind.kind == bayou::LvarKind::Flag ? 1u : kind.max;
            m_carrier->contribute({.owner = counter ? environment_id : 0,
                                   .slot = *slot,
                                   .value = counter ? start.value : std::min(start.value, max)});
        }
    }

    void attach() {
        const auto add = [&](Airtime::Source& source, Airtime::Priority priority) {
            m_airtime.attach(source, priority);
            m_attached.push_back(&source);
        };

        if (m_root)
            add(m_acks, Airtime::Priority::Ack);

        if (m_gossip)
            add(*m_gossip, Airtime::Priority::Shared);

        if (m_local) {
            add(m_full_root ? static_cast<Airtime::Source&>(m_records) : m_outbox, Airtime::Priority::Requests);
            add(m_exchange, Airtime::Priority::Transactions);
        }

        add(*m_carrier, Airtime::Priority::Session);

        if (m_full_root)
            add(m_passing, Airtime::Priority::Session);

        if (m_root)
            add(m_root->corrections(), Airtime::Priority::Corrections);

        // Only a partial-root session reports what failed to arrive, so the TTL adapts while one is loaded.
        m_outbox.report(m_airtime.flood());
        m_records.report(m_airtime.flood());
        m_airtime.flood().adapt(true);
    }

    /// A full root's publications: the package's layout of global values, stamped with the root's game time.
    void open_publications(std::uint32_t session, const PackageIndex& index) {
        bayou::PublicationTraffic::Session traffic{.epoch = session, .layout = index.published};
        traffic.game_time = [this](std::uint64_t local_ms) { return m_device.game_time(local_ms); };
        m_publications.open(std::move(traffic));
    }

    /// The guest classes this device's class hosts, with their device adapters for its device type, in its `engine`.
    void load_host(const PackageIndex& index, const PackageCode& code, std::size_t own, std::uint32_t tag,
                   const std::shared_ptr<bayou::JsEngine>& engine) {
        auto host = std::make_unique<bayou::Host>(index, code, own, m_resident.device_type, tag, m_resident.mac, engine,
                                                  &m_setup);

        if (!host->empty())
            m_host = std::move(host);
    }

    /// A device's records go to the full root through `m_records`, which also decides what its journal may reclaim.
    void open_records(std::uint32_t session) {
        m_records.open(session, m_resident.mac, m_device.journal(), m_resident.random(), m_resident.owner);
        m_device.journal().use(&m_records);
        m_local->uploads = &m_records;
    }

    /// The root's views of every device, each device's class loaded at its first admission; admissions join them now.
    void open_views(std::uint32_t session, const PackageIndex& index, const PackageCode& code,
                    const std::vector<bayou::SetupEntry>& external) {
        auto load = [index, code](std::size_t class_index) {
            if (class_index >= index.classes.size())
                throw std::runtime_error("no class of the package");

            return bayou::load_class<Game>(index, code, class_index, std::nullopt, Game::arena_bytes);
        };
        m_views = std::make_unique<RootViews>(session, std::move(load), external);
        m_root->views = m_views.get();
        m_root->late = index.late_pause != Late::Now || !index.late_events.empty();

        // A device's initial state, for `conserved`, from the setup as it joined (`join_members`).
        auto initial = [this, session, external](const Invariants::Device& device) {
            const auto row = setup_row(device.id);
            return device.game->initial({.mac = id_bytes(device.id), .session_seed = session, .row = row}, external);
        };

        // Invariants that do not load, even for want of memory, are warned about: they never stop the game.
        try {
            if (index.invariants.size)
                m_invariants = std::make_unique<Invariants>(code(index.invariants), std::move(initial));
        } catch (const std::exception& error) {
            m_unchecked = error.what();
        }

        m_own_values =
            std::make_unique<RootViews::Values>(*m_game, m_root->state(), [this] { return m_root->events(); });
        join_members();
    }

    /**
     * Under a full root, the invariants over the actual views, at most once a second and only after a record, a root
     * event or a join, or to confirm what the last check found: one is warned of once two checks in a row find it. A
     * restarted root checks at its first poll, over the views its archive replayed.
     */
    void check_invariants(std::uint64_t local_ms) {
        if (!m_invariants || (m_checked_at && local_ms < *m_checked_at + invariants_every_ms))
            return;

        const std::tuple changed{m_views->admissions(), m_root->events(), m_views->devices().size(),
                                 m_root->order() ? m_root->order()->number() : 0};

        if (m_checked_at && changed == m_checked && m_found == m_violations)
            return;

        m_checked_at = local_ms;
        m_checked = changed;
        std::vector<Invariants::Violation> found;

        try {
            found = m_invariants->check(snapshot());
            m_unchecked.clear();
        } catch (const std::exception& error) {
            m_unchecked = error.what();
        }

        // Only what the check before found too: not one that a transaction in flight causes between two checks.
        m_violations.clear();
        std::ranges::copy_if(found, std::back_inserter(m_violations),
                             [&](const auto& item) { return std::ranges::find(m_found, item) != m_found.end(); });
        m_found = std::move(found);
    }

    /// The root's own class and every device of the session as it shows its state now.
    std::vector<Invariants::Device> snapshot() const {
        std::vector<Invariants::Device> out{
            {.class_index = m_class_index, .id = m_resident.mac, .game = m_game.get(), .state = &m_root->state()}};

        if (auto* order = m_root->order())
            out[0].shared = order->values();

        for (const auto& device : m_views->devices())
            out.push_back({.class_index = device->class_index,
                           .id = device->id,
                           .game = &m_views->class_game(device->class_index),
                           .state = &device->view->actual()});

        return out;
    }

    /**
     * Under a full root, a warning when the root's journal cannot hold `devices` devices' archive for the game's
     * `hours`
     * (`RootViews::archive_bytes_per_hour`); warned, not refused.
     */
    std::string archive_warning(std::size_t devices, std::size_t hours) const {
        const auto hour = devices * (RootViews::archive_bytes_per_hour +
                                     (m_game->shares() ? RootViews::shared_bytes_per_hour : 0));
        const auto capacity = m_device.journal().capacity();

        if (devices == 0 || capacity >= hour * hours)
            return {};

        return "the root's journal holds about " + std::to_string(capacity / hour) + " h of " +
               std::to_string(devices) + " devices' records, under the game's expected " + std::to_string(hours) +
               " h; a full journal stops the session";
    }

    /// The setup values of device `mac`, from the row it was admitted with; this device's own from its own row.
    std::vector<bayou::SetupEntry> setup_row(DeviceId mac) const {
        const auto* admission = mac == m_resident.mac && m_resident.own ? &*m_resident.own
                                                                         : m_device.state().admission(mac);
        return setup_entries(m_keys, m_setup, admission ? m_setup.row(admission->row) : nullptr);
    }

    /**
     * A full root's admissions joined to its views and publications, every device but the root and guests, each
     * publishing its committed global values under its owner number: its admission's place plus two. A device
     * admitted again, with another class, starts over under its new number. At boot the views are of the latest
     * admissions before the journal replays.
     */
    void join_members() {
        if (!m_full_root || !m_views)
            return;

        for (const auto& admitted = m_device.state().admitted; m_members < admitted.size(); ++m_members) {
            const auto& admission = admitted[m_members];
            const auto owner = static_cast<std::uint32_t>(m_members + 2);
            const auto own = admission.id == m_resident.mac;
            const auto class_id = admission.class_index + 1u;

            if (!own && m_guests.at(admission.class_index))
                continue;

            if (own) {
                m_publications.add({.owner = owner,
                                    .class_id = class_id,
                                    .values = m_own_values.get(),
                                    .fields = bayou::PublicationTraffic::globals(*m_game),
                                    .own = true});
                continue;
            }

            // Its records name the owner number they were made under, so the old view's go nowhere, live or replayed.
            if (const auto* known = m_views->device(admission.id))
                m_publications.remove(known->owner);

            const auto& device = m_views->add(admission.id, owner, admission.class_index, setup_row(admission.id));
            m_publications.add({.owner = owner,
                                .class_id = class_id,
                                .values = device.values.get(),
                                .fields = bayou::PublicationTraffic::globals(m_views->class_game(admission.class_index)),
                                .own = true});
        }
    }
};

using PartialSession = BasicPartialSession<chronicler::Chronicler>;

} // namespace bricks::tet::partial
