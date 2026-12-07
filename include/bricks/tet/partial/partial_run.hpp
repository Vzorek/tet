#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/bayou/publication_traffic.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/roster.hpp"
#include "bricks/tet/partial/timeline_events.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/record_uplink.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/root_views.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/run.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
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
            out.push_back({.code = lvar.field.code, .key = lvar.first + slot, .kind = lvar.kind, .max = lvar.max});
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

/**
 * @brief A run of a game with a partial root (package ABI 2): the device's or the root's play, timeline events and the
 * state carrier.
 *
 * The plan picks components by role, for the class the register lists this device with. A device with a part:
 * `LocalPlay` with its `Outbox`, `TimelineEvents` that apply the register's timeline events through it in order, and
 * the `StateCarrier`. The root, which declares the root class: `RootPlay` with its `AckBatch`, which pushes each timeline event into the register's timeline
 * (`Device::push`), and the `StateCarrier`. Anything else plays nothing. A timeline event the timeline cannot take is
 * refused and the game goes on (`warning`); after a restart, the root pushes those its records hold and the register
 * lacks.
 * Device input is taken only
 * while the run is active; the root's organizer events also while paused. So are a device's `onEnter` and `onLeave`
 * events, which every advertisement heard and every poll looks for (`LocalPlay::meet`), and its ticks, made before
 * them, before any input and before a timeline event is applied (`LocalPlay::tick`). A run of tick firings closes at a
 * pause (`LocalPlay::control`). An event that reads
 * physical state polls the device adapter's poll function over the hardware's `Sensors`. Transaction offers and answers
 * (`0xc5`, `0xc6`) go to `LocalPlay` from a member that is the frame's sender, also while paused, and its
 * frames go out as their own airtime source; every poll gives up the transactions past their time.
 * A full journal stops the run with `Error::StorageFull`, a journal that no longer replays with `Error::Journal`. See
 * tet/docs/partial-root-games.md#class-split and tet/docs/neighborhood-interactions.md#the-transaction-protocol.
 *
 * A game with a full root in the default mode runs here too
 * (tet/docs/neighborhood-interactions.md#proposal-every-event-to-the-root-local-state-final). A device sends every
 * record but a `P` to the root through a `RecordUplink` in place of the outbox, which is also its journal's reclaiming
 * policy; the root keeps `RootViews` of every device, which `RootPlay` archives and replays. Publications
 * (`bayou::PublicationTraffic`) carry the root's committed global values of each device and of its own class, keyed by
 * each member's place in the register plus two: a device adopts its own (`LocalPlay::adopt`) and reads the singleton's
 * with `observe.global`.
 */
template <chronicler::Journal Log> class BasicPartialRun final : public Run {
  public:
    using Device = BasicDevice<Log>;
    using Outbox = BasicOutbox<Log>;
    using LocalPlay = BasicLocalPlay<Log>;
    using RootPlay = BasicRootPlay<Log>;
    using RecordUplink = BasicRecordUplink<Log>;

    using Game = bayou::SessionGame;

    /**
     * @param index The game, or null on a device that plays no part.
     * @param sensors The device's hardware, which the poll function reads; it outlives the run.
     * @throws HardError With `Error::Journal` if the run's records no longer replay; other exceptions if the class
     * cannot be loaded.
     */
    BasicPartialRun(RunResident resident, Device& device, Airtime& airtime, const Library& library,
                    const Register& control, const Session& session, const Setup& setup, const PackageIndex* index,
                    const Sensors& sensors)
        : m_resident(std::move(resident)), m_device(device), m_airtime(airtime), m_sensors(sensors),
          m_roster(control) {
        const auto* own = control.member(m_resident.mac);

        if (!index || !own)
            return;

        const auto code = library.package_code(session.game);
        const auto plan = carrier_plan(*index, own->class_index, m_resident.device_type);
        m_full_root = index->required_root == RootType::Full;
        m_setup = setup;

        for (const auto& type : index->classes)
            m_guests.push_back(type.guest.has_value());

        m_game = bayou::load_class<Game>(*index, code, own->class_index,
                                         index->adapter_range(own->class_index, m_resident.device_type),
                                         Game::arena_bytes);
        m_slots = lvar_slots(*m_game);
        m_carrier = std::make_unique<StateCarrier>(m_resident.random, m_roster, m_slots, plan);
        if (m_full_root)
            open_publications(static_cast<std::uint32_t>(control.run), *index);

        open(static_cast<std::uint32_t>(control.run), session, setup, own->class_index, *index, code);
        attach();
    }

    ~BasicPartialRun() override {
        if (m_local && m_full_root)
            m_device.journal().use(nullptr);

        for (auto* source : m_attached)
            m_airtime.detach(*source);

        if (!m_attached.empty())
            m_airtime.flood().adapt(false);
    }

    BasicPartialRun(const BasicPartialRun&) = delete;
    BasicPartialRun& operator=(const BasicPartialRun&) = delete;

    /// Device input only while the run is active; the root's organizer events also while it is paused.
    bool input(const std::string& hardware_event, std::uint64_t local_ms) override {
        if (m_local) {
            if (!m_device.active())
                return false;

            // Ticks whose period has come go first, so the journal holds what happened in order.
            m_local->tick(time(local_ms));
            return m_local->input(hardware_event, time(local_ms)) == LocalPlay::Result::Applied;
        }

        return m_root && m_root->input(hardware_event, time(local_ms)) == RootPlay::Result::Applied;
    }

    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                 std::optional<std::int8_t> rssi) override {
        m_now = local_ms;

        if (!m_game || bytes.empty())
            return;

        if (m_carrier->receive(sender, bytes, local_ms, rssi)) {
            meet(local_ms);
            return;
        }

        if (bytes[0] == OfferFrame::tag || bytes[0] == AnswerFrame::tag) {
            exchanged(sender, bytes, local_ms);
            return;
        }

        if (m_full_root && m_publications.receive(sender, bytes, local_ms)) {
            adopt(local_ms);
            return;
        }

        if (m_local) {
            if (m_full_root)
                m_records.receive(bytes);
            else
                m_outbox.receive(bytes);

            return;
        }

        // A request counts by the device it names: Flood relays it, so the sender need not be that resident.
        if (bytes[0] != RequestFrame::tag)
            return;

        // A duplicate is a request sent again because its ack did not arrive: the root's Flood missed.
        const auto duplicates = m_root->_duplicates;
        m_root->receive(bytes);

        if (m_root->_duplicates != duplicates)
            m_airtime.flood().missed(local_ms);
    }

    void heard(std::uint64_t, std::uint64_t) override {}

    /// Pushes or applies the timeline's events, then fires the ticks and a scheduled event that are due while the run is
    /// active.
    void poll(std::uint64_t local_ms) override {
        m_now = local_ms;

        if (!m_game)
            return;

        push_timeline(local_ms);
        join_members();
        meet(local_ms);
        m_timeline.poll(m_device.state().timeline);

        // Transactions go on while paused, so a pause strands nothing; game time stands still then.
        if (m_local)
            m_local->expire(time(local_ms));

        if (!m_device.active())
            return;

        if (m_local)
            m_local->due(time(local_ms));
        else
            m_root->due(time(local_ms));
    }

    std::optional<std::string> render(std::uint64_t local_ms, const std::optional<Guest>& guest) override {
        if (!m_game || !m_game->has_renderer())
            return std::nullopt;

        return m_game->render(m_local ? m_local->state() : m_root->state(), !m_device.active(), time(local_ms), guest);
    }

    std::optional<Error> error() const override {
        if ((m_local && m_local->full()) || (m_root && m_root->full()))
            return Error::StorageFull;

        return std::nullopt;
    }

    std::string problem() const override {
        if (m_root && m_root->oversized())
            return "the root's snapshot outgrew one journal record; input stops until a new run";

        return error() ? "device journal full: the run's records are not stored; input stops until a new run"
                       : std::string{};
    }

    std::string warning() const override {
        return m_root && m_root->refused() ? timeline_warning(m_root->refused()) : std::string{};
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

    /// This device's class, whose layouts read its records; nothing before a run loads.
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

    /// Publications of the root's committed global values under a full root; see publications.md.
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
            const auto bytes = m_play ? m_play->exchange(local_ms, output) : std::nullopt;
            return bytes ? std::optional(Airtime::Frame{.bytes = *bytes, .nearby = true}) : std::nullopt;
        }

      private:
        const std::unique_ptr<LocalPlay>& m_play;
    };

    /// The publications as an airtime source, to neighbours only.
    class Publishing final : public Airtime::Source {
      public:
        explicit Publishing(bayou::PublicationTraffic& traffic) : m_traffic(traffic) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            const auto bytes = m_traffic.poll(local_ms, output);
            return bytes ? std::optional(Airtime::Frame{.bytes = *bytes, .nearby = true}) : std::nullopt;
        }

      private:
        bayou::PublicationTraffic& m_traffic;
    };

    /// The root's own play as it publishes its global values: at the count of its root events.
    class OwnValues final : public bayou::PublicationTraffic::Values {
      public:
        OwnValues(const Game& game, const RootPlay& root) : m_game(game), m_root(root) {}

        std::uint32_t revision() const override {
            return m_root.events();
        }

        std::uint64_t value(const bayou::PublicationTraffic::Field& field) const override {
            return m_game.value(m_root.state(), field.index);
        }

      private:
        const Game& m_game;
        const RootPlay& m_root;
    };

    /**
     * Global values as a device heard them published: the singleton's for `observe.global`, or with `own` this device's
     * committed ones, which it adopts.
     */
    class Published final : public bayou::Reads {
      public:
        Published(const BasicPartialRun& run, bool own) : m_run(run), m_own(own) {}

        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }

        std::optional<std::uint64_t> global(std::uint32_t code) const override {
            const auto value = find(code);
            return value ? std::optional(value->value) : std::nullopt;
        }

        std::optional<std::uint32_t> heard(bayou::Observation kind, std::uint32_t code) const override {
            const auto value = kind == bayou::Observation::Global ? find(code) : std::nullopt;
            return value ? std::optional(value->time) : std::nullopt;
        }

      private:
        const BasicPartialRun& m_run;
        bool m_own;

        std::optional<bayou::PublicationTraffic::Value> find(std::uint32_t code) const {
            const auto owner = m_own ? std::optional(m_run.m_owner) : m_run.singleton(code >> 16);
            return owner ? m_run.m_publications.global(*owner, code) : std::nullopt;
        }
    };

    RunResident m_resident;
    Device& m_device;
    Airtime& m_airtime;
    const Sensors& m_sensors;
    Roster m_roster;
    std::vector<LvarTable::Slot> m_slots;
    // The engine outlives the plays that run it.
    std::unique_ptr<Game> m_game;
    std::unique_ptr<StateCarrier> m_carrier;
    Outbox m_outbox;
    AckBatch m_acks;
    TimelineEvents m_timeline;
    std::unique_ptr<LocalPlay> m_local;
    std::unique_ptr<RootPlay> m_root;
    Exchange m_exchange{m_local};
    bool m_full_root = false; ///< A game with a full root in the default mode.
    Setup m_setup;
    std::vector<bool> m_guests; ///< By class index: a guest class, which no resident plays.
    RecordUplink m_records;
    bayou::PublicationTraffic m_publications;
    Publishing m_publishing{m_publications};
    std::unique_ptr<RootViews> m_views;
    std::unique_ptr<OwnValues> m_own_values;
    Published m_singletons{*this, false};
    Published m_committed{*this, true};
    std::uint32_t m_owner = 0;                ///< This resident's publication key, once the register lists it.
    std::optional<std::uint32_t> m_global; ///< The code of a global field of this device's class, if it has one.
    std::size_t m_members = 0;                ///< Members of the register joined to the publications.
    std::uint32_t m_run = 0;
    std::vector<Airtime::Source*> m_attached;
    std::uint64_t m_now =
        0; ///< Local time of the frame being handled: a timeline event applied from it is stamped with it.
    bool m_paused = true;    ///< The run was not active at the last `meet`: not started yet, or paused.

    /// Root: the timeline events its records hold and the register's timeline lacks (`partial::push_timeline`).
    void push_timeline(std::uint64_t local_ms) {
        if (m_root)
            partial::push_timeline(m_device, *m_root, local_ms);
    }

    bayou::DeviceTime time(std::uint64_t local_ms) const {
        return {.now = local_ms, .game = m_device.game_time(local_ms), .session = m_device.session_time(local_ms)};
    }

    /**
     * The ticks that are due, then neighbors entering and leaving the device's bindings, only while the run is active;
     * see `LocalPlay::tick` and `LocalPlay::meet`. A pause and a resume raise the run-control version.
     */
    void meet(std::uint64_t local_ms) {
        if (!m_local)
            return;

        if (!m_device.active()) {
            if (!std::exchange(m_paused, true))
                m_local->control(local_ms);

            return;
        }

        const auto resumed = std::exchange(m_paused, false);

        if (resumed)
            m_local->control(local_ms);

        m_local->tick(time(local_ms));
        m_local->meet(time(local_ms), resumed);
    }

    /**
     * A `0xc5` or `0xc6` frame heard from `mac`: taken only from the resident it names as its sender, a member, in
     * this run, by a device with a part. Ticks whose period has come go first, as before any record.
     */
    void exchanged(std::uint64_t mac, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (!m_local)
            return;

        const auto offer = OfferFrame::read(bytes, [&](std::uint8_t type) { return m_local->offer_bytes(type); });
        const auto answers = offer ? std::nullopt : AnswerFrame::read(bytes);
        const auto run = offer ? offer->run : answers ? answers->run : 0;
        const auto sender = offer ? offer->sender : answers ? answers->sender : 0;
        const auto sender_class = m_roster.class_of(sender);

        if ((!offer && !answers) || run != m_run || mac != sender || !m_roster.has(mac) || !sender_class)
            return;

        if (m_device.active())
            m_local->tick(time(local_ms));

        if (offer)
            m_local->offer(*sender_class, *offer, time(local_ms));

        for (const auto& answer : answers ? answers->items() : std::span<const AnswerFrame::Answer>{})
            m_local->answer(sender, answer, time(local_ms));
    }

    /// Replays the run's records into the role's play. Anything replay throws is the journal's.
    void open(std::uint32_t run, const Session& session, const Setup& setup, std::size_t own,
              const PackageIndex& index, const PackageCode& code) {
        m_run = run;

        std::array<std::uint8_t, 6> mac{};

        for (unsigned byte = 0; byte < 6; ++byte)
            mac[byte] = static_cast<std::uint8_t>(m_resident.mac >> (8 * (5 - byte)));

        std::vector<bayou::SetupEntry> row;

        if (const auto* entry = setup.find(m_resident.mac)) {
            for (const auto& value : entry->values)
                row.push_back({.key = value.key, .value = value.value});
        }

        std::vector<bayou::SetupEntry> external;

        for (const auto& value : session.environment)
            external.push_back({.key = value.code, .value = value.value});

        const bayou::SetupContext context{.mac = mac, .run_seed = run, .row = row};

        try {
            if (m_resident.is_root) {
                m_root = std::make_unique<RootPlay>(*m_game, m_device.journal(), *m_carrier, m_acks);
                m_root->fits = [this](const TimelineEvent& timeline_event) {
                    return m_device.fits(timeline_event.type, m_root->args(timeline_event));
                };
                m_root->on_timeline_event = [this](const TimelineEvent&) { push_timeline(m_now); };

                if (m_full_root)
                    open_views(run, own, index, code, external);

                m_root->open(run, m_resident.mac, context, external);
            } else {
                m_local = std::make_unique<LocalPlay>(*m_game, m_device.journal(), *m_carrier, m_outbox);
                m_local->initiators = transaction_initiators(index, own, m_resident.device_type);
                m_local->interactions().game_time = [this](std::uint64_t local_ms) {
                    return m_device.game_time_at(local_ms);
                };
                m_local->interactions().sensors = &m_sensors;

                if (m_full_root)
                    open_records(run);

                m_local->open(run, m_resident.mac, context, external);

                // Ticks whose period came before the event go first, so the journal holds what happened in order. The
                // reaction runs at the game time of the event's place in the timeline, the same on every device.
                m_timeline.open(m_local->timeline_events(), timeline_event_bytes(*m_game),
                                [this](const TimelineEvent& timeline_event, std::uint32_t game_time) {
                                    if (m_device.active())
                                        m_local->tick(time(m_now));

                                    return m_local->timeline_event(
                                               timeline_event.number, timeline_event.type, timeline_event.data,
                                               {.now = m_now, .game = game_time}) == LocalPlay::Result::Applied;
                                });
            }

            start_values(session);
        } catch (const HardError&) {
            throw;
        } catch (const std::bad_alloc&) {
            throw; // Error::Memory, not the journal's.
        } catch (const std::invalid_argument&) {
            throw; // Not a partial-root runtime class: the package's, not the journal's.
        } catch (const std::exception& error) {
            throw HardError(Error::Journal, std::string("the run's records do not replay: ") + error.what());
        }
    }

    /**
     * Joins the session's environment start values into the LVar table under `environment_id`, which no device has, as
     * a full root does: every device holds the session, so each joins them itself and none waits for a frame.
     */
    void start_values(const Session& session) {
        const auto& table = m_carrier->lvars();

        for (const auto& start : session.environment) {
            const auto slot = table.slot_of(start.code, 0);

            if (!slot)
                continue;

            // A Flag's or Max's entry names no owner and stays within its range.
            const auto& kind = table.slot(*slot);
            const auto counter = kind.kind == bayou::LvarKind::Counter || kind.kind == bayou::LvarKind::Keyed;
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

        if (m_local) {
            add(m_full_root ? static_cast<Airtime::Source&>(m_records) : m_outbox, Airtime::Priority::Requests);
            add(m_exchange, Airtime::Priority::Transactions);
        }

        add(*m_carrier, Airtime::Priority::Session);

        if (m_full_root)
            add(m_publishing, Airtime::Priority::Session);

        // Only a partial-root run reports what Flood failed to deliver, so the TTL adapts while one is loaded.
        m_outbox.report(m_airtime.flood());
        m_records.report(m_airtime.flood());
        m_airtime.flood().adapt(true);
    }

    /// A full root's publications: the package's layout of global values, stamped with the root's game time.
    void open_publications(std::uint32_t run, const PackageIndex& index) {
        bayou::PublicationTraffic::Run traffic{.epoch = run, .layout = index.published};
        traffic.game_time = [this](std::uint64_t local_ms) { return m_device.game_time(local_ms); };
        m_publications.open(std::move(traffic));

        for (std::size_t i = 0; i < m_game->field_count(); ++i) {
            if (m_game->field(i).scope == bayou::FieldScope::Global)
                m_global = m_game->field(i).code;
        }
    }

    /**
     * A device's records go to the full root through `m_records`, which also decides what its journal may reclaim. An
     * acknowledged `R`, a transaction's ending, is acknowledged in the outbox too, which numbers them.
     */
    void open_records(std::uint32_t run) {
        m_records.open(run, m_resident.mac, m_device.journal());
        m_records.on_acknowledged = [this](std::span<const std::uint8_t> bytes) {
            if (bytes[0] == LocalRecords::request_kind)
                m_outbox.acknowledge(LocalRecords::request<typename Outbox::Request>(bytes).sequence);
        };
        m_device.journal().use(&m_records);
        m_local->uploads = &m_records;
        m_local->interactions().published = &m_singletons;
    }

    /// The root's views of every device, each device's class loaded at its first member; members join them now.
    void open_views(std::uint32_t run, std::size_t own, const PackageIndex& index, const PackageCode& code,
                    const std::vector<bayou::SetupEntry>& external) {
        auto load = [index, code](std::size_t class_index) {
            return bayou::load_class<Game>(index, code, class_index, std::nullopt, Game::arena_bytes);
        };
        auto pauses = [this] { return pause_list(); };

        m_views = std::make_unique<RootViews>(*m_game, m_root->state(), own, run, std::move(load), std::move(pauses),
                                              external);
        m_root->views = m_views.get();
        m_own_values = std::make_unique<OwnValues>(*m_game, *m_root);
        join_members();
    }

    /// The run's pauses on the session clock: before the first start, and from each pause to the start after it.
    std::vector<DeviceViews::Pause> pause_list() const {
        std::vector<DeviceViews::Pause> out{{.from = 0, .to = 0xffffffffu}};

        for (const auto& entry : m_device.state().timeline._entries) {
            if (!entry.boundary())
                continue;

            const auto at = static_cast<std::uint32_t>(std::min<std::uint64_t>(entry.time, 0xffffffffu));

            if (entry.type == TimelineEntry::start)
                out.back().to = at;
            else
                out.push_back({.from = at, .to = 0xffffffffu});
        }

        return out;
    }

    /**
     * The register's members joined to a full root's publications, each keyed by its place plus two; on the root,
     * also to its views, every member but the root and guests, each publishing its committed global values.
     */
    void join_members() {
        if (!m_full_root)
            return;

        for (const auto& members = m_device.state().members; m_members < members.size(); ++m_members) {
            const auto& member = members[m_members];
            const auto owner = static_cast<std::uint32_t>(m_members + 2);
            const auto own = member.id == m_resident.mac;
            m_publications.join({.owner = owner, .mac = member.id, .class_id = member.class_index + 1u});

            if (own)
                m_owner = owner;

            if (!m_views || (!own && m_guests.at(member.class_index)))
                continue;

            if (own) {
                m_publications.add(
                    {.owner = owner, .values = m_own_values.get(), .fields = globals(*m_game), .own = true});
                continue;
            }

            std::vector<bayou::SetupEntry> row;

            if (const auto* entry = m_setup.find(member.id)) {
                for (const auto& value : entry->values)
                    row.push_back({.key = value.key, .value = value.value});
            }

            m_views->add(member.id, owner, member.class_index, std::move(row));
            const auto added = m_views->devices().size() - 1;
            m_publications.add({.owner = owner,
                                .values = &m_views->values(added),
                                .fields = globals(m_views->class_game(member.class_index)),
                                .own = true});
        }
    }

    /// A class's global fields as publications carry them.
    static std::vector<bayou::PublicationTraffic::Field> globals(const Game& game) {
        std::vector<bayou::PublicationTraffic::Field> out;

        for (std::size_t i = 0; i < game.field_count(); ++i) {
            if (game.field(i).scope == bayou::FieldScope::Global)
                out.push_back({.code = game.field(i).code,
                               .kind = bayou::PublicationTraffic::Kind::Global,
                               .index = static_cast<std::uint8_t>(i),
                               .place = game.placement(i)});
        }

        return out;
    }

    /// The publication key of the member playing singleton class `class_id`, the first of that class.
    std::optional<std::uint32_t> singleton(std::uint32_t class_id) const {
        const auto& members = m_device.state().members;

        for (std::size_t i = 0; i < members.size(); ++i) {
            if (members[i].class_index + 1u == class_id)
                return static_cast<std::uint32_t>(i + 2);
        }

        return std::nullopt;
    }

    /// A device adopts its committed global values from the newest publication of them it heard.
    void adopt(std::uint64_t local_ms) {
        if (!m_local || !m_global || !m_owner)
            return;

        if (const auto value = m_publications.global(m_owner, *m_global))
            m_local->adopt(value->revision, m_committed, local_ms);
    }
};

using PartialRun = BasicPartialRun<chronicler::Chronicler>;

} // namespace bricks::tet::partial
