#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/timeline_events.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/root_play.hpp"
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

/// Every timeline event's data words, which every class registers: what a timeline event of each type carries.
inline DataWords timeline_event_words(const bayou::SessionGame& game) {
    DataWords out{};
    out.fill(undeclared);

    for (std::uint32_t type = 1; type < out.size(); ++type) {
        if (const auto words = game.data_words(bayou::SessionGame::Entry::Reaction, type); words && *words < undeclared)
            out[type] = static_cast<std::uint8_t>(*words);
    }

    return out;
}

/// Whether a class knows any timeline event, so that its device applies the timeline's events.
inline bool has_timeline_events(const DataWords& words) {
    return std::any_of(words.begin(), words.end(), [](std::uint8_t count) { return count != undeclared; });
}

/**
 * @brief A run of a game with a partial root (package ABI 2): the device's or the root's play, timeline events and the
 * state carrier.
 *
 * The plan picks components by role. A device with a part: `LocalPlay` with its `Outbox`, `TimelineEvents` that apply
 * the register's timeline events through it in order, and the `StateCarrier`. The root, when the setup gives it the
 * root class: `RootPlay` with its `AckBatch`, which pushes each timeline event into the register's timeline
 * (`Device::push`), and the `StateCarrier`. Anything else plays nothing. A timeline event the timeline cannot take is
 * refused and the game goes on (`warning`); after a restart, the root pushes those its records hold and the register
 * lacks.
 * Device input is taken only
 * while the run is active; the root's organizer events also while paused. So are a device's `onEnter` and `onLeave`
 * events, which every advertisement heard and every poll looks for (`LocalPlay::meet`), and its ticks, made before
 * them, before any input and before a timeline event is applied (`LocalPlay::tick`). Merged tick firings close at a
 * pause and at the device's clock save, which their `C` record then is (`Device::carry_clock`). An event that reads
 * physical state polls the device adapter's poll function over the hardware's `Sensors`. Transaction offers and answers
 * (`0xc5`, `0xc6`) go to `LocalPlay` from the resident whose MAC the setup gives the sender, also while paused, and its
 * frames go out as their own airtime source; every poll gives up the transactions past their time and reports endings.
 * A full journal stops the run with `Error::StorageFull`, a journal that no longer replays with `Error::Journal`. See
 * tet/docs/partial-root-games.md#class-split and tet/docs/neighborhood-interactions.md#the-transaction-protocol.
 */
template <chronicler::Journal Log> class BasicPartialRun final : public Run {
  public:
    using Device = BasicDevice<Log>;
    using Outbox = BasicOutbox<Log>;
    using LocalPlay = BasicLocalPlay<Log>;
    using RootPlay = BasicRootPlay<Log>;

    using Game = bayou::SessionGame;

    /**
     * @param index The game, or null on a device the setup leaves unassigned.
     * @param sensors The device's hardware, which the poll function reads; it outlives the run.
     * @throws HardError With `Error::Journal` if the run's records no longer replay; other exceptions if the class
     * cannot be loaded.
     */
    BasicPartialRun(RunResident resident, Device& device, Airtime& airtime, const Library& library,
                    const Register& control, const Session& session, const Setup& setup, const PackageIndex* index,
                    const Sensors& sensors)
        : m_resident(std::move(resident)), m_device(device), m_airtime(airtime), m_sensors(sensors),
          m_roster(setup, index) {
        const auto* own = setup.find(m_resident.mac);

        if (!index || !own)
            return;

        const auto code = library.package_code(session.game);
        const auto class_index = index->find_class(own->class_name);

        if (!class_index)
            throw HardError(Error::Setup, "unknown assigned class");

        const auto plan = carrier_plan(*index, *class_index, setup);

        // Before this device's own engine, so that at most one more is loaded at a time.
        learn_classes(*index, code, *class_index);

        m_game = bayou::load_class<Game>(*index, code, *class_index,
                                         index->adapter_range(*class_index, m_resident.device_type), Game::arena_bytes);
        m_roster.learn(own->class_name, *m_game);
        m_slots = lvar_slots(*m_game);
        m_carrier = std::make_unique<StateCarrier>(m_resident.random, m_roster, m_slots, plan);
        open(static_cast<std::uint32_t>(control.run), session, setup, *own, *index);
        attach();

        if (m_local)
            m_device.carry_clock = [this](std::uint64_t local_ms) { return m_local->save(local_ms); };
    }

    ~BasicPartialRun() override {
        if (m_local)
            m_device.carry_clock = nullptr;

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

        if (m_local) {
            m_outbox.receive(bytes);
            return;
        }

        // A request counts by the owner it names: Flood relays it, so the sender need not be that resident.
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
        meet(local_ms);
        m_timeline.poll(m_device.state().timeline);

        // Transactions go on while paused, so a pause strands nothing; game time stands still then.
        if (m_local) {
            m_local->expire(time(local_ms));
            m_local->flush();
        }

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

    const Outbox& outbox() const {
        return m_outbox;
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

    /// The setup as the state carrier reads it: owners by MAC, and the neighborhood fields of each owner's class.
    class Roster final : public StateCarrier::Directory {
      public:
        Roster(const Setup& setup, const PackageIndex* index) {
            std::vector<const Setup::Entry*> entries;

            for (const auto& entry : setup.entries)
                entries.push_back(&entry);

            std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });

            // Owner ids are positions by MAC plus two, as in games with a full root.
            for (std::size_t i = 0; i < entries.size(); ++i)
                m_owners.push_back({.mac = entries[i]->mac,
                                    .owner = static_cast<std::uint32_t>(i + 2),
                                    .class_name = entries[i]->class_name,
                                    .class_index = index ? index->find_class(entries[i]->class_name) : std::nullopt});
        }

        std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
            for (const auto& entry : m_owners) {
                if (entry.mac == mac)
                    return entry.owner;
            }

            return std::nullopt;
        }

        std::optional<std::size_t> class_of(std::uint32_t owner) const override {
            if (owner < 2 || owner - 2 >= m_owners.size())
                return std::nullopt;

            return m_owners[owner - 2].class_index;
        }

        std::optional<std::uint32_t> neighborhood_code(std::uint32_t owner, std::uint8_t index) const override {
            if (owner < 2 || owner - 2 >= m_owners.size())
                return std::nullopt;

            const auto& name = m_owners[owner - 2].class_name;

            for (const auto& field : m_fields) {
                if (field.class_name == name && field.index == index)
                    return field.code;
            }

            return std::nullopt;
        }

        std::uint32_t neighborhood_min(std::uint32_t code) const override {
            for (const auto& field : m_fields) {
                if (field.code == code)
                    return field.min;
            }

            return 0;
        }

        bool knows(const std::string& class_name) const {
            return std::any_of(m_learned.begin(), m_learned.end(),
                               [&](const std::string& name) { return name == class_name; });
        }

        /// Records which state words of `class_name` are neighborhood values, as `LocalPlay` beacons them.
        void learn(const std::string& class_name, const Game& game) {
            if (knows(class_name))
                return;

            m_learned.push_back(class_name);

            for (std::size_t i = 0; i < game.field_count(); ++i) {
                const auto field = game.field(i);

                if (field.scope == bayou::FieldScope::Neighborhood)
                    m_fields.push_back({.class_name = class_name, .index = i, .code = field.code, .min = field.min});
            }

            for (std::size_t i = 0; i < game.component_count(); ++i) {
                const auto code = game.component(i).code;

                for (std::size_t t = 0; t < game.target_count(); ++t) {
                    if (game.target(t).code == code && game.target(t).scope == bayou::FieldScope::Neighborhood)
                        m_fields.push_back(
                            {.class_name = class_name, .index = game.field_count() + i, .code = code, .min = 0});
                }
            }
        }

      private:
        struct Owner {
            std::uint64_t mac;
            std::uint32_t owner;
            std::string class_name;
            std::optional<std::size_t> class_index;
        };

        struct Field {
            std::string class_name;
            std::size_t index;
            std::uint32_t code;
            std::uint32_t min;
        };

        std::vector<Owner> m_owners;
        std::vector<Field> m_fields;
        std::vector<std::string> m_learned;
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
        return {.now = local_ms, .game = m_device.game_time(local_ms)};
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
     * A `0xc5` or `0xc6` frame heard from `mac`: taken only from the resident the setup gives the sender's owner id, in
     * this run, by a device with a part. Ticks whose period has come go first, as before any record.
     */
    void exchanged(std::uint64_t mac, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (!m_local)
            return;

        const auto offers = OfferFrame::read(bytes);
        const auto answers = offers ? std::nullopt : AnswerFrame::read(bytes);
        const auto run = offers ? offers->run : answers ? answers->run : 0;
        const auto sender = offers ? offers->sender : answers ? answers->sender : 0;
        const auto sender_class = m_roster.class_of(sender);

        if ((!offers && !answers) || run != m_run || m_roster.owner(mac) != sender || !sender_class)
            return;

        if (m_device.active())
            m_local->tick(time(local_ms));

        for (const auto& offer : offers ? offers->items() : std::span<const OfferFrame::Offer>{})
            m_local->offer(sender, *sender_class, offer, time(local_ms));

        for (const auto& answer : answers ? answers->items() : std::span<const AnswerFrame::Answer>{})
            m_local->answer(sender, answer, time(local_ms));
    }

    /**
     * Entries of this device's responder table: the devices of the setup whose classes initiate the transactions its
     * class responds to. @throws HardError With `Error::Setup` if the tables outgrow
     * `device_limits::transaction_bytes`.
     */
    std::size_t initiators(const PackageIndex& index, std::size_t own, const Setup& setup) const {
        const auto count = transaction_initiators(index, own, setup);

        if (!Transactions::fits(count))
            throw HardError(Error::Setup, "the transaction tables for " + std::to_string(count) +
                                              " initiators outgrow this device's RAM budget");

        return count;
    }

    /**
     * Learns the neighborhood fields of every other class this device's class hears, one engine at a time, so that
     * their advertisements can be read. A class it does not hear is never loaded.
     */
    void learn_classes(const PackageIndex& index, const PackageCode& code, std::size_t own) {
        for (const auto& heard : index.classes[own].hears) {
            const auto& name = index.classes[heard.class_index].name;

            if (heard.class_index == own || m_roster.knows(name))
                continue;

            const auto game = bayou::load_class<Game>(index, code, heard.class_index, std::nullopt, Game::arena_bytes);
            m_roster.learn(name, *game);
        }
    }

    /**
     * What this device's class advertises and hears, from the package, its neighbor table sized from the setup.
     * @throws HardError With `Error::Setup` if the table outgrows `device_limits::neighborhood_bytes`.
     */
    StateCarrier::Plan carrier_plan(const PackageIndex& index, std::size_t own, const Setup& setup) const {
        const auto& advertises = index.classes[own].advertises;
        StateCarrier::Plan plan{.advertise_ms = advertises ? advertises->period_ms : 0,
                                .neighbors =
                                    neighborhood_plan(index, own, setup, m_resident.mac, m_resident.device_type)};

        if (!fits(plan.neighbors))
            throw HardError(Error::Setup, "the neighbor table of " + std::to_string(plan.neighbors.capacity) +
                                              " devices outgrows this device's RAM budget");

        return plan;
    }

    /// Replays the run's records into the role's play. Anything replay throws is the journal's.
    void open(std::uint32_t run, const Session& session, const Setup& setup, const Setup::Entry& own,
              const PackageIndex& index) {
        m_run = run;

        std::array<std::uint8_t, 6> mac{};

        for (unsigned byte = 0; byte < 6; ++byte)
            mac[byte] = static_cast<std::uint8_t>(own.mac >> (8 * (5 - byte)));

        std::vector<bayou::SetupEntry> row;

        for (const auto& value : own.values)
            row.push_back({.key = value.key, .value = value.value});

        std::vector<bayou::SetupEntry> external;

        for (const auto& value : session.environment)
            external.push_back({.key = value.code, .value = value.value});

        const bayou::SetupContext context{.mac = mac, .run_seed = run, .row = row};
        const auto owner = *m_roster.owner(own.mac);

        try {
            if (m_resident.is_root) {
                m_root = std::make_unique<RootPlay>(*m_game, m_device.journal(), *m_carrier, m_acks);
                m_root->fits = [this](const TimelineEvent& timeline_event) {
                    return m_device.fits(timeline_event.type, timeline_event.data);
                };
                m_root->on_timeline_event = [this](const TimelineEvent&) { push_timeline(m_now); };
                m_root->open(run, owner, context, external);
            } else {
                m_local = std::make_unique<LocalPlay>(*m_game, m_device.journal(), *m_carrier, m_outbox);
                m_local->initiators = initiators(index, *index.find_class(own.class_name), setup);
                m_local->game_time = [this](std::uint64_t local_ms) { return m_device.game_time_at(local_ms); };
                m_local->clock = [this](std::uint64_t local_ms) { return m_device.carried(local_ms); };
                m_local->sensors = &m_sensors;
                m_local->open(run, owner, context, external);

                // The newest `C` may be the newest clock save.
                if (m_local->saved_clock() != 0)
                    m_device.recovered_time(m_local->saved_clock());

                // Ticks whose period came before the event go first, so the journal holds what happened in order. The
                // reaction runs at the game time of the event's place in the timeline, the same on every device.
                m_timeline.open(m_local->timeline_events(), timeline_event_words(*m_game),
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
     * Joins the session's environment start values into the LVar table as owner 1, which no setup entry has, as a full
     * root does: every device holds the session, so each joins them itself and none waits for a frame.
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
            m_carrier->contribute({.owner = counter ? 1u : 0u,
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
            add(m_outbox, Airtime::Priority::Requests);
            add(m_exchange, Airtime::Priority::Transactions);
        }

        add(*m_carrier, Airtime::Priority::Session);

        // Only a partial-root run reports what Flood failed to deliver, so the TTL adapts while one is loaded.
        m_outbox.report(m_airtime.flood());
        m_airtime.flood().adapt(true);
    }
};

using PartialRun = BasicPartialRun<chronicler::Chronicler>;

} // namespace bricks::tet::partial
