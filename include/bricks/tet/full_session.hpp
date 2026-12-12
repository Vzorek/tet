#pragma once

#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/bayou/loaded_games.hpp"
#include "bricks/tet/bayou/relay.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/partial/interactions.hpp"
#include "bricks/tet/partial/partial_session.hpp"
#include "bricks/tet/partial/roster.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/radio/publication_traffic.hpp"
#include "bricks/tet/radio/uplink.hpp"
#include "bricks/tet/session.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet {

struct RootSessionServices {
    bayou::LoadedGameLimits memory{.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                   .total_arena_bytes = bayou::SessionGame::arena_bytes};
    std::function<std::unique_ptr<bayou::OwnerSession>(bayou::SessionGame&, const bayou::OwnerSessionConfig&)>
        open_history;
    /// Selects which known operations the root commits; only the root is a commitment authority.
    bayou::CommitPolicy commitment = bayou::default_commitment;
};

/**
 * @brief A full-root session of a game under `corrections: "liveCorrections"`, played through Bayou owner histories:
 * routing, relays and publications. A host's visits keep its half in its own history (`Hosting`, docs/cards.md).
 *
 * Opened by `Node` once the register's setup (and, on a device that plays, its game and the root's answer) is stored; it
 * opens the session's routing and its histories. The root opens one per device it admitted, owner number the
 * admission's place plus two, also for one that it admits mid-session; a device opens only its own, under the owner
 * number the root's answer gave it (docs/sessions.md). The class of the game (built for the partial-root
 * runtime) runs it on the root in a `partial::RootPlay` instead of a history, which pushes its timeline events into the
 * register's timeline; devices apply them in order (`partial::TimelineEvents`), each becoming an operation of the
 * device's own history. Requests are partial-root only. A
 * game with a partial root, or with a full root in the default mode (package ABI 2), plays as a `partial::PartialSession`
 * instead. See docs/architecture.md and
 * docs/full-root.md.
 */
class FullSession final : public Session {
  public:
    using Resident = SessionResident;

    /// A published value, a device id field's whole, and its publisher's revision.
    struct Published {
        std::uint64_t value = 0;
        std::uint32_t revision = 0;
    };

    /**
     * @param airtime The resident's radio budget; the router's frames are its session source until the session ends.
     * @param index The game, or null on a device that plays no class: it only routes for the others.
     * @param sensors The device's hardware, which the poll function reads; it outlives the session.
     * @throws std::runtime_error If the session is not a full-root one, or the session's classes or histories cannot be
     * opened.
     */
    FullSession(Resident resident, Device& device, Airtime& airtime, const Library& library,
                const RootSessionServices& services, const Register& control, const Setup& setup,
                const PackageIndex* index, const Sensors& sensors)
        : m_resident(std::move(resident)), m_device(device), m_airtime(airtime), m_library(library),
          m_services(services), m_sensors(sensors), m_histories(m_resident.mac, m_resident.is_root), m_sender(*this) {
        if (control.root_type != RootType::Full)
            throw std::runtime_error("a full session needs a full-root session");

        // Every owner starts from the environment values every device resolves alike for the session.
        if (index) {
            for (const auto& value : resolve_environment(*index, setup, control.seed()))
                m_start.push_back({.key = value.code, .value = value.value});
        }

        m_histories.attach(m_relay);
        m_histories.attach(m_publications);
        open_routing(control, index);

        if (index)
            open_histories(control, setup, *index);

        join_members();

        if (m_local)
            open_timeline_events();

        open_uplink(static_cast<std::uint32_t>(control.session));
        attach(m_sender, Airtime::Priority::Session);
    }

    ~FullSession() override {
        for (auto* source : m_attached)
            m_airtime.detach(*source);

        m_airtime.flood().adapt(false);
    }

    FullSession(const FullSession&) = delete;
    FullSession& operator=(const FullSession&) = delete;

    /// Only while the session is active here: a paused session takes no input. The root's organizer events also while paused.
    bool input(const std::string& hardware_event, std::uint64_t local_ms) override {
        if (m_root) {
            refresh_lvars();
            return m_root->input(hardware_event, device_time(local_ms)) == partial::RootPlay::Result::Applied;
        }

        if (!m_local || !m_device.active())
            return false;

        const auto time = m_device.time(local_ms);
        live(device_time(local_ms));
        return m_local->input(hardware_event, time, device_time(local_ms));
    }

    std::span<const bayou::RuntimeParam> runtime_params() const override {
        return m_root ? m_game->params() : std::span<const bayou::RuntimeParam>{};
    }

    bool change(const bayou::RuntimeParam& param, std::uint32_t value, std::uint64_t local_ms) override {
        m_now = local_ms;
        return m_root && m_root->change(param, value, device_time(local_ms)) == partial::RootPlay::Result::Applied;
    }

    /// An advertisement (`0xc0`) goes to the neighbor table with its signal strength; the rest to the router.
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                 std::optional<std::int8_t> rssi) override {
        m_now = local_ms;
        join_members();

        if (m_neighbors && m_neighbors->receive(sender, bytes, local_ms, rssi)) {
            interact(local_ms);
            return;
        }

        // The root's acks for this device's uplink; the frame still goes on, as another resident may carry it for
        // others.
        if (m_local && !m_resident.is_root)
            m_uplink.receive(bytes);

        m_histories.receive(sender, bytes, local_ms, [&] { return m_device.time(local_ms); });
    }

    void heard(std::uint64_t sender, std::uint64_t local_ms) override {
        m_histories.heard(sender, local_ms);
    }

    /// Frames go out when the resident's airtime asks the router; see `Sender`.
    void poll(std::uint64_t local_ms) override {
        m_now = local_ms;
        join_members();
        push_timeline(local_ms);
        m_timeline.poll(m_device.state().timeline);

        if (m_root && m_device.active()) {
            refresh_lvars();
            m_root->due(device_time(local_ms));
        }

        if (!m_local)
            return;

        // The view keeps rebuilding on every poll, within the execution budget; the router polls only linked histories.
        m_local->maintain(m_device.time(local_ms));

        // Only the owner's device submits its scheduled events, ticks and encounters, and only while the session is running
        // here.
        interact(local_ms);

        if (m_device.active()) {
            const auto game_time = m_device.game_time(local_ms);
            live(device_time(local_ms));
            m_local->fire(m_device.time(local_ms), game_time);
        }

        beacon();

        if (m_resident.is_root)
            return;

        // The root's progress in the owner link acknowledges too, e.g. what it held before this device restarted.
        m_uplink.acknowledge(m_local->peer_holds());
        m_uplink.stream(m_histories.root_silent(local_ms));

        if (m_local->own_operations() > m_uplinked) {
            m_uplinked = m_local->own_operations();
            m_uplink.sooner();
        }
    }

    /// The renderer learns whether local input is gated, the device's time and game time, and the guest on its reader.
    std::optional<std::string> render(std::uint64_t local_ms, const std::optional<Guest>& guest,
                                      RenderReason reason) override {
        const auto provisioning = m_device.provisioning();

        if (m_root && provisioning)
            return m_game->provisioning(m_root->state(), device_time(local_ms), guest, reason, m_live.get());

        if (m_root)
            return m_game->has_renderer()
                       ? std::optional(m_game->render(m_root->state(), !m_device.active(), device_time(local_ms), guest,
                                                      reason, m_live.get()))
                       : std::nullopt;

        if (m_local && provisioning)
            return m_local->provisioning(device_time(local_ms), guest, reason);

        return m_local ? m_local->render(!m_device.active(), device_time(local_ms), guest, reason) : std::nullopt;
    }

    /// See `Node::visit`.
    bayou::Host::Visit visit(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) override {
        if (!m_host || !m_local)
            return {};

        return m_host->visit(card, input, device_time(local_ms), m_device.active(), m_hosting,
                             m_device.state().timeline);
    }

    /// The host's guest is no neighbor; its `onLeave` for one that entered, once the session is active (`Hosting::leave`).
    void left(std::uint64_t local_ms) override {
        if (m_host && m_local)
            m_host->left(m_hosting, device_time(local_ms), m_device.active());
    }

    std::span<const std::uint8_t> view() const noexcept override {
        if (m_root)
            return m_root->state();

        return m_local ? std::span<const std::uint8_t>(m_local->replica().last_view())
                       : std::span<const std::uint8_t>{};
    }

    /// The root class's journal full, or its snapshot too large for one record, stops the session.
    std::optional<Error> error() const override {
        if (m_root && m_root->full())
            return Error::StorageFull;

        return std::nullopt;
    }

    std::string problem() const override {
        if (m_root && m_root->oversized())
            return "the root's snapshot outgrew one journal record; input stops until a new session";

        return error() ? "device journal full: the root class's records are not stored; input stops until a new session"
                       : std::string{};
    }

    std::string warning() const override {
        return m_root && m_root->refused() ? partial::timeline_warning(m_root->refused()) : std::string{};
    }

    /// The root class's play on the root, or null.
    const partial::RootPlay* root() const {
        return m_root.get();
    }

    /// This device's class, whose layouts read its records; nothing before a session loads.
    const bayou::SessionGame* game() const {
        return m_game.get();
    }

    /// A device's timeline events applied so far.
    const partial::TimelineEvents& timeline() const {
        return m_timeline;
    }

    /// The largest timeline event number this device's own history holds.
    std::uint32_t timeline_events() const {
        return m_local ? m_game->timeline_events(m_local->replica().view()) : 0;
    }

    /**
     * An event into `owner`'s history, if this device may write it; the session must be active here. The root may write
     * another owner's history (docs/full-root.md).
     */
    bayou::Result submit(std::uint32_t owner, const bayou::SessionGame::Payload& payload, std::uint64_t local_ms) {
        auto* history = m_histories.writable(owner);

        if (!m_device.active())
            return bayou::Result::Waiting;

        return history ? history->submit(payload, m_device.time(local_ms), m_device.game_time(local_ms))
                       : bayou::Result::Invalid;
    }

    const bayou::SessionReplica* owner(std::uint32_t id) const {
        const auto* history = m_histories.find(id);
        return history ? &history->replica() : nullptr;
    }

    /// This device's own history, or null without a part.
    const bayou::SessionReplica* own() const {
        return m_local ? &m_local->replica() : nullptr;
    }

    /// The logic of owner `id`'s history, which reads its views (`SessionGame::value`).
    const bayou::SessionGame* owner_game(std::uint32_t id) const {
        const auto* entry = m_histories.entry(id);

        if (!entry)
            return nullptr;

        return entry->mac == m_resident.mac ? m_game.get() : class_game(entry->class_id);
    }

    bool checkpoint() {
        return m_histories.checkpoint();
    }

    const bayou::Relay& relay() const {
        return m_relay;
    }

    std::optional<Published> global(std::uint32_t owner, std::uint32_t code) const {
        return published(owner, m_publications.global(owner, code));
    }

    std::optional<std::uint32_t> environment(std::uint32_t code) const {
        return m_publications.environment(code);
    }

    const bayou::PublicationTraffic& publications() const {
        return m_publications;
    }

    /// This device's neighbor table and advertisement, or null if its class neither advertises nor hears.
    const partial::StateCarrier* neighbors() const {
        return m_neighbors && m_neighbors_attached ? m_neighbors.get() : nullptr;
    }

    /// This device's bindings, ticks and physical reads, or null without an own class.
    partial::Interactions* interactions() {
        return m_interactions.get();
    }

  private:
    /// The router's frames, at its own pace of one per second, as the resident's session airtime source.
    class Sender final : public Airtime::Source {
      public:
        explicit Sender(FullSession& session) : m_session(session) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            return m_session.m_histories.transmit(local_ms, output, [&] { return m_session.m_device.time(local_ms); });
        }

      private:
        FullSession& m_session;
    };

    /// A device's own history operations as its uplink's events; the root holding them marks nothing more here, as the
    /// history retires only what the root committed (docs/radio.md).
    class OwnEvents final : public Uplink::Events {
      public:
        explicit OwnEvents(FullSession& session) : m_session(session) {}

        std::uint32_t made() const override {
            return m_session.m_local ? m_session.m_local->own_operations() : 0;
        }

        std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
            return m_session.m_local ? m_session.m_local->write_own(sequence, output) : std::nullopt;
        }

        void acknowledged(std::uint32_t) override {}

      private:
        FullSession& m_session;
    };

    using Period = std::span<const std::pair<std::uint64_t, std::size_t>>;

    /**
     * This host's own play in a visit (docs/cards.md): its `onEnter` for the guest, kept until
     * the card commits and then submitted to its own history like any of its events, so the root replays it and may
     * refuse it; its `onLeave` once the guest left. The guest's half is final on the card: no `V` record, and the root
     * keeps no view of a card.
     */
    class Hosting final : public bayou::Host::Own {
      public:
        explicit Hosting(FullSession& session) : m_session(session) {}

        Turn begin(bayou::DeviceTime time) override {
            m_enter.reset();
            m_session.live(time);
            return {.reads = *m_session.m_live, .values = m_values};
        }

        std::uint64_t value(std::uint32_t code, std::uint32_t absent) const override {
            return bayou::Host::Visiting::value(*m_session.m_game, m_enter ? m_entered : m_session.m_local->replica().view(),
                                                code, absent);
        }

        /// Nothing to stage: the build refuses requests under a full root and transactions under "liveCorrections".
        bool take(const bayou::Host::Held&, bayou::Host::Guest&) override {
            return true;
        }

        /// The `onEnter` for `guest`, kept for `journal`, its result on the history's view kept for the guest's reads
        /// (`value`): of its arms, in order, the first the history would take. If the root refuses it at commit, it
        /// does nothing.
        bool enter(bayou::Host::Guest& guest, bayou::DeviceTime time) override {
            auto& game = *m_session.m_game;
            const auto& view = m_session.m_local->replica().view();

            for (const auto& trigger : game.triggers()) {
                if (trigger.kind != bayou::SessionGame::Encounter::Enter ||
                    trigger.query.class_index != guest.class_index)
                    continue;

                std::optional<bayou::SessionGame::Payload> payload;

                try {
                    payload = game.encounter(trigger.code, guest.card, view, time.game, *m_session.m_live);
                } catch (const std::runtime_error&) {
                    continue; // A failed poll: not made.
                }

                // Refused like any of its events, which the history rejects at submission when their guard fails.
                if (!payload || !m_session.admits(*payload, time, m_entered))
                    continue;

                m_enter = Entered{.payload = *payload, .game_time = time.game};
                return true;
            }

            return false;
        }

        /// Submits the kept `onEnter`; the guest is then in this host's neighborhood until `leave`.
        bool journal(const bayou::Host::Visit&, std::uint64_t now) override {
            if (!m_enter)
                return true;

            const auto entered = *std::exchange(m_enter, std::nullopt);
            return m_session.m_local->submit(entered.payload, m_session.m_device.time(now), entered.game_time) ==
                   bayou::Result::Applied;
        }

        /// Submits the `onLeave` for the guest's class to this host's history: of its arms, in order, the first the
        /// history would take.
        void leave(const bayou::Host::Leaving& guest, bayou::DeviceTime time) override {
            auto& game = *m_session.m_game;
            m_session.live(time);

            for (const auto& trigger : game.triggers()) {
                if (trigger.kind != bayou::SessionGame::Encounter::Leave ||
                    trigger.query.class_index != guest.class_index)
                    continue;

                try {
                    const auto payload =
                        game.encounter(trigger.code, guest.card, m_session.m_local->replica().view(), time.game,
                                       *m_session.m_live);
                    bayou::SessionGame::State after;

                    if (payload && m_session.admits(*payload, time, after)) {
                        m_session.m_local->submit(*payload, m_session.m_device.time(time.now), time.game);
                        return;
                    }
                } catch (const HardError&) {
                    throw; // Its logic failed, not its poll.
                } catch (const std::runtime_error&) {
                    // A failed poll: not made.
                }
            }
        }

      private:
        struct Entered {
            bayou::SessionGame::Payload payload;
            std::uint32_t game_time;
        };

        FullSession& m_session;
        std::optional<Entered> m_enter;
        bayou::SessionGame::State m_entered{};
        std::array<std::uint8_t, bayou::SessionGame::max_record_bytes> m_values{};
    };

    /// The root class reads no neighborhood values and has none (scope rule), so its carrier knows no owners, hears
    /// no class and advertises nothing.
    Resident m_resident;
    Device& m_device;
    Airtime& m_airtime;
    const Library& m_library;
    const RootSessionServices& m_services;
    const Sensors& m_sensors;
    // Declared first so they are destroyed last: histories borrow this shared class code.
    std::unique_ptr<bayou::LoadedGames<>> m_classes;
    std::unique_ptr<bayou::SessionGame> m_game;
    bayou::Relay m_relay;
    bayou::PublicationTraffic m_publications;
    bayou::HistoryRouter m_histories;
    std::deque<bayou::HistoryValues> m_values; ///< What each history publishes, read from it.
    std::vector<std::pair<std::uint32_t, std::size_t>> m_reporters; ///< Root: owner ids and class indexes.
    bayou::OwnerSession* m_local = nullptr;
    std::uint32_t m_local_owner = 0;
    Sender m_sender;
    OwnEvents m_own_events{*this};
    Uplink m_uplink;
    std::uint32_t m_uplinked = 0; ///< Own operations the uplink was last told of.
    // The root class and timeline event catch-up. The carrier holds the root's LVar reads, joined from its histories;
    // it is no airtime source. The ack batch acknowledges the owners' uplinks.
    std::vector<partial::LvarTable::Slot> m_slots;
    std::unique_ptr<partial::StateCarrier> m_carrier;
    AckBatch m_acks;
    partial::TimelineEvents m_timeline;
    std::unique_ptr<partial::RootPlay> m_root;
    std::vector<bayou::SetupEntry> m_start; ///< Environment start values of the session.
    std::vector<Airtime::Source*> m_attached;
    std::size_t m_members = 0;    ///< Root: admissions added so far.
    std::optional<Setup> m_setup; ///< On a device that plays, the setup values its histories start from.
    std::vector<PackageIndex::Key> m_keys; ///< The package's setup keys, for `context`.
    std::uint64_t m_package = 0;  ///< On a device that plays, the game's version id.
    std::function<std::optional<bool>(bayou::TimePoint, bayou::TimePoint)> m_discard; ///< See `discard_paused`.
    // This device's own class among its neighbors, as under a partial root: the carrier keeps the neighbor table and
    // sends the advertisement, and what the class reads goes through `m_live`.
    std::unique_ptr<partial::StateCarrier> m_neighbors;
    bool m_neighbors_attached = false;
    std::unique_ptr<partial::Interactions> m_interactions;
    std::unique_ptr<partial::Interactions::Live> m_live;
    std::unique_ptr<bayou::Host> m_host; ///< The guest classes this device hosts, reading `m_setup`'s card rows.
    Hosting m_hosting{*this};
    bool m_paused = false; ///< Whether the session was paused at the last `interact`.
    std::uint64_t m_now =
        0; ///< Local time of the poll or frame being handled: a timeline event applied then is stamped with it.

    /// The logic of another owner's class `class_id`, which only the root holds.
    const bayou::SessionGame* class_game(std::uint32_t class_id) const {
        return m_classes && m_classes->contains(class_id) ? &m_classes->at(class_id) : nullptr;
    }

    void attach(Airtime::Source& source, Airtime::Priority priority) {
        m_airtime.attach(source, priority);
        m_attached.push_back(&source);
    }

    /**
     * Joins the root's LVar reads from the histories it holds: each owner's environment components (stable
     * contributions, which are never skipped, so admitted is final) under its resident's MAC, and the start values
     * under `environment_id`, which no device has. The root class's `RootPlay` floors them by what its records read.
     */
    void refresh_lvars() {
        const auto& table = m_carrier->lvars();
        const auto join = [&](DeviceId owner, std::uint8_t slot, std::uint64_t value) {
            const auto flag = table.slot(slot).kind == bayou::LvarKind::Flag;
            const auto word = static_cast<std::uint32_t>(std::min<std::uint64_t>(value, 0xffffffffu));
            const auto joined = flag ? std::min(word, std::uint32_t{1}) : word;
            m_carrier->contribute({.owner = flag ? 0 : owner, .slot = slot, .value = joined});
        };

        for (const auto& [owner, class_index] : m_reporters) {
            const auto* entry = m_histories.entry(owner);

            if (!entry || !m_classes)
                continue;

            const auto* history = entry->history.get();
            const auto& game = m_classes->at(static_cast<std::uint32_t>(class_index + 1));

            for (std::size_t target = 0; target < game.target_count(); ++target) {
                const auto field = game.target(target);
                const auto slot = table.slot_of(field.code, 0);

                if (field.scope != bayou::FieldScope::Environment || !slot)
                    continue;

                std::uint64_t sum = 0;

                for (bayou::Origin origin = 0; origin < 2; ++origin)
                    sum += history->replica().stable_component(static_cast<bayou::Target>(target), origin).value_or(0);

                join(entry->mac, *slot, sum);
            }
        }

        for (const auto& start : m_start) {
            if (const auto slot = table.slot_of(start.key, 0))
                join(environment_id, *slot, start.value);
        }
    }

    /**
     * Device: timeline event n becomes an operation of this device's own history, only when the history holds n − 1;
     * the timeline event is applied once the history takes it. A timeline event the history already holds counts as
     * applied.
     */
    bool apply_timeline_event(const partial::TimelineEvent& timeline_event, std::uint32_t game_time) {
        const auto held = m_game->timeline_events(m_local->replica().view());

        if (timeline_event.number <= held)
            return true;

        if (timeline_event.number != held + 1)
            return false;

        // A reaction's physical reads are this device's at the game time of the timeline event's place.
        if (m_live)
            live({.now = m_now, .game = game_time});

        const auto payload = m_game->timeline_event(timeline_event.number, timeline_event.type, timeline_event.data,
                                                    game_time, m_live.get());

        if (!payload)
            throw HardError(Error::Package, "a timeline event this class cannot apply");

        return m_local->submit(*payload, m_device.time(m_now), game_time) == bayou::Result::Applied;
    }

    /**
     * How the commitment authority of a pausable game judges an event created at session time `created`: skipped if
     * the root's timeline says the session was paused then. The root knows its timeline up to its own clock. Empty for
     * games that cannot be paused and for the other devices, which follow the root's commits.
     */
    std::function<std::optional<bool>(bayou::TimePoint, bayou::TimePoint)> discard_paused(
        const PackageIndex& index) const {
        if (!index.allow_pause || !m_resident.is_root)
            return {};

        return [this](bayou::TimePoint created, bayou::TimePoint now) -> std::optional<bool> {
            if (created > now)
                return std::nullopt;

            return !m_device.state().timeline.running_at(created);
        };
    }

    std::optional<Published> published(std::uint32_t owner,
                                       const std::optional<bayou::PublicationTraffic::Value>& value) const {
        if (!value)
            return std::nullopt;

        return Published{.value = value->value, .revision = value->revision};
    }

    /// What event translation functions and renderers learn of time; rules see only the game time their event recorded.
    bayou::DeviceTime device_time(std::uint64_t local_ms) const {
        return {.now = local_ms, .game = m_device.game_time(local_ms)};
    }

    /**
     * Routing for a session, with its traffic classes: every resident but the root relays other owners' histories (see
     * docs/radio.md), and every resident passes publications on (see docs/full-root.md). Histories are added by
     * `join_members`. Without the game, `index` is null.
     */
    void open_routing(const Register& control, const PackageIndex* index) {
        m_histories.open(control.root, true, control.session);
        bayou::PublicationTraffic::Session traffic{.epoch = control.session, .environment = m_start};

        if (!m_resident.is_root)
            m_relay.open(control.root, control.session);

        if (index)
            traffic.layout = index->published;

        // Global values carry the owner's game time at publishing (docs/full-root.md).
        traffic.game_time = [this](std::uint64_t local_ms) { return m_device.game_time(local_ms); };
        m_publications.open(std::move(traffic));
    }

    /**
     * What a history publishes: on the device that plays it, its global and environment fields; on the full root,
     * every other owner's environment contributions too, as it holds their histories. Neighborhood values travel on the
     * device's advertisement instead (`m_neighbors`).
     */
    static std::vector<bayou::PublicationTraffic::Field> published_fields(const bayou::SessionGame& game, bool own) {
        using Kind = bayou::PublicationTraffic::Kind;
        using Scope = bayou::FieldScope;
        auto fields = own ? bayou::PublicationTraffic::globals(game) : std::vector<bayou::PublicationTraffic::Field>{};

        const auto kind = [own](Scope scope) -> std::optional<Kind> {
            if (scope == Scope::Environment)
                return Kind::Environment;

            return own && scope == Scope::Global ? std::optional(Kind::Global) : std::nullopt;
        };

        for (std::size_t i = 0; i < game.target_count(); ++i) {
            const auto target = game.target(i);

            if (const auto published = kind(target.scope))
                fields.push_back({.code = target.code,
                                  .kind = *published,
                                  .target = true,
                                  .index = static_cast<std::uint8_t>(i),
                                  .lattice = game.targets()[i]});
        }

        return fields;
    }

    /**
     * Class code for this session. A device loads its class's logic and its device adapter. The root loads logic for every
     * class another device may join with, a resident class but the game, and loads its own class again with its
     * device adapter, if it has one, for its own part. The guest classes a device hosts run in its own class's engine.
     */
    void load_games(const Register& control, const PackageIndex& index) {
        const auto code = m_library.package_code(control.game);
        const auto& own = m_resident.own;

        if (m_resident.is_root) {
            bayou::LoadedGames<>::Selection replayed;

            for (std::size_t i = 0; i < index.classes.size(); ++i)
                replayed.set(i, !index.classes[i].root && !index.classes[i].guest);

            const auto& limits = m_services.memory;
            const auto engines = replayed.count() + (own ? 1 : 0);

            if (!limits.class_arena_bytes || engines > limits.total_arena_bytes / limits.class_arena_bytes)
                throw std::runtime_error("session exceeds the root's JS arena budget");

            if (replayed.any())
                m_classes = std::make_unique<bayou::LoadedGames<>>(index, code, limits, replayed);
        }

        if (!own)
            return;

        const auto arena = m_resident.is_root ? m_services.memory.class_arena_bytes : bayou::SessionGame::arena_bytes;
        const auto engine = std::make_shared<bayou::JsEngine>(arena);

        if (!m_resident.is_root) {
            auto host = std::make_unique<bayou::Host>(index, code, own->class_index, m_resident.device_type,
                                                      bayou::CardStore::session_tag(control.root, control.session),
                                                      m_resident.mac, engine, &*m_setup);

            if (!host->empty())
                m_host = std::move(host);
        }

        m_game = bayou::load_class<bayou::SessionGame>(index, code, own->class_index,
                                                       index.adapter_range(own->class_index, m_resident.device_type),
                                                       engine);
    }

    /// The root commits and archives every history, and each device links its own to the root: their classes and what
    /// they start from. `join_members` opens the histories.
    void open_histories(const Register& control, const Setup& setup, const PackageIndex& index) {
        if (m_resident.is_root && !m_services.open_history)
            throw std::runtime_error("root requires a durable owner-history provider");

        m_setup = setup;
        load_games(control, index);
        m_keys = index.keys;
        m_package = control.game;
        m_discard = discard_paused(index);

        // Before the histories, which then open none for the root class.
        if (m_resident.is_root && m_game && m_game->abi() == static_cast<std::uint32_t>(PackageIndex::Execution::Partial))
            open_root_class(static_cast<std::uint32_t>(control.session));

        open_neighbors(static_cast<std::uint32_t>(control.session), control, index);
    }

    /// Root: the admissions not added yet, each owner number its place plus two; a device: its own, once.
    void join_members() {
        if (!m_resident.is_root) {
            if (m_members == 0 && m_resident.own && m_resident.owner) {
                m_members = 1;
                add_member(*m_resident.own, m_resident.owner);
            }

            return;
        }

        for (const auto& admitted = m_device.state().admitted; m_members < admitted.size(); ++m_members)
            add_member(admitted[m_members], static_cast<std::uint32_t>(m_members + 2));
    }

    /**
     * A device the root admitted, with its owner number: the root opens its history, a device its own. A device
     * admitted again, with another class, plays its newest history.
     */
    void add_member(const Admission& member, std::uint32_t owner_id) {
        const auto class_id = static_cast<std::uint32_t>(member.class_index + 1);
        const auto own = member.id == m_resident.mac;

        // The root class's state is the root's own play, not a history.
        if (!m_setup || (own && m_root))
            return;

        auto& game = own ? *m_game : m_classes->at(class_id);
        std::vector<bayou::SetupEntry> row;
        const bayou::OwnerSessionConfig config{
            .epoch = {.epoch = static_cast<std::uint32_t>(m_device.state().session),
                      .members = {1, owner_id},
                      .authority = 0},
            .local = static_cast<bayou::Origin>(m_resident.is_root ? 0 : 1),
            .class_id = class_id,
            .package_id = m_package,
            .setup = context(member, row),
            .external = m_start,
            .commitment = m_services.commitment,
            // Node exposes owner-local submissions, with no pending cross-owner outbox.
            // Replica still pins stable prerequisites independently of this policy.
            .can_forget = [](void*, const bayou::SessionReplica::OperationType&) { return true; },
            .discard_paused = m_discard,
            .heard = own ? m_live.get() : nullptr};
        auto history = m_resident.is_root ? m_services.open_history(game, config)
                                          : std::make_unique<bayou::DeviceSession>(game, m_device.journal(), config);

        if (!history)
            throw std::runtime_error("owner-history provider returned no history");

        m_device.recovered_time(history->recovered_time());
        auto& added =
            m_histories.add({.mac = member.id, .id = owner_id, .class_id = class_id, .history = std::move(history)});
        m_reporters.emplace_back(owner_id, class_id - 1);
        m_publications.add({.owner = owner_id,
                            .class_id = class_id,
                            .values = &m_values.emplace_back(added),
                            .fields = published_fields(game, own),
                            .own = own});

        if (own) {
            m_local = &added;
            m_local_owner = owner_id;
        }
    }

    /**
     * Both ends of the uplink (docs/radio.md): a resident sends its own operations through it, and the root
     * acknowledges what each owner's history holds. Duplicates on the root and retries on a resident are failed
     * deliveries for the resident's Flood TTL, which adapts for the session.
     */
    void open_uplink(std::uint32_t session) {
        if (m_resident.is_root) {
            m_acks.open(session);
            attach(m_acks, Airtime::Priority::Ack);
            m_histories.on_uplink = [this](DeviceId mac, std::uint32_t holds, bool duplicate) {
                if (holds)
                    m_acks.add(mac, holds);

                if (duplicate)
                    m_airtime.flood().missed(m_now);
            };
        } else if (m_local) {
            m_local->uplinked(true);
            m_uplinked = m_local->own_operations();
            m_uplink.open(session, m_resident.mac, m_own_events, m_local->peer_holds());
            m_uplink.report(m_airtime.flood());
            attach(m_uplink, Airtime::Priority::Requests);
        }

        m_airtime.flood().adapt(true);
    }

    /// Setup values a class resolves for `member` in this session, from the row it was admitted with; `row` keeps them.
    bayou::SetupContext context(const Admission& member, std::vector<bayou::SetupEntry>& row) const {
        row = setup_entries(m_keys, *m_setup, m_setup->row(member.row));
        return {.mac = id_bytes(member.id), .session_seed = m_device.state().session, .row = row};
    }

    /// Root: the root class's play, replayed from the device journal, and the timeline events it serves.
    void open_root_class(std::uint32_t session) {
        std::vector<bayou::SetupEntry> row;
        const auto setup = context(m_resident.own ? *m_resident.own : Admission{.id = m_resident.mac}, row);

        m_slots = partial::lvar_slots(*m_game);
        m_carrier = std::make_unique<partial::StateCarrier>(m_resident.random, m_slots, partial::StateCarrier::Plan{});
        m_root = std::make_unique<partial::RootPlay>(*m_game, m_device.journal(), *m_carrier, m_acks);
        m_root->fits = [this](const partial::TimelineEvent& timeline_event) {
            return m_device.fits(timeline_event.type, m_root->args(timeline_event));
        };
        m_root->on_timeline_event = [this](const partial::TimelineEvent&) { push_timeline(m_now); };

        try {
            m_root->open(session, m_resident.mac, setup, m_start);
        } catch (const HardError&) {
            throw;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            throw HardError(Error::Journal, std::string("the root class's records do not replay: ") + error.what());
        }
    }

    /// Root: the timeline events its records hold and the register's timeline lacks (`partial::push_timeline`).
    void push_timeline(std::uint64_t local_ms) {
        if (m_root)
            partial::push_timeline(m_device, *m_root, local_ms);
    }

    /**
     * This device's own class among its neighbors, as under a partial root (docs/full-root.md
     * kinds-of-root): its neighbor table and its advertisement, attached to the airtime only if its class advertises or
     * hears; its bindings, ticks and physical reads. Not for the root class, which has no neighborhood values.
     */
    void open_neighbors(std::uint32_t session, const Register& control, const PackageIndex& index) {
        const auto& own = m_resident.own;

        if (!m_game || !own || m_root)
            return;

        const auto own_class = own->class_index;
        const auto plan = partial::carrier_plan(index, own_class, m_resident.device_type);
        m_neighbors = std::make_unique<partial::StateCarrier>(m_resident.random,
                                                              std::span<const partial::LvarTable::Slot>{}, plan);

        m_neighbors->open(session, m_resident.mac);

        if (plan.advertise_ms > 0 || !index.classes[own_class].hears.empty()) {
            attach(*m_neighbors, Airtime::Priority::Session);
            m_neighbors_attached = true;
        }

        m_interactions = std::make_unique<partial::Interactions>(*m_game, *m_neighbors);
        m_interactions->sensors = &m_sensors;
        m_interactions->guests = m_host.get();
        m_interactions->game_time = [this](std::uint64_t local_ms) { return m_device.game_time_at(local_ms); };
        m_live = std::make_unique<partial::Interactions::Live>(*m_interactions, bayou::DeviceTime{});
    }

    /// Sets the device time of what the class reads next, a tick's reads with `ticking`.
    void live(bayou::DeviceTime time, bool ticking = false) {
        if (m_live) {
            m_live->time = time;
            m_live->ticking = ticking;
        }
    }

    /**
     * Device, while the session is active: submits the ticks whose period came, each period's at its game time, then the
     * `onEnter` and `onLeave` events of the neighbors that entered or left a binding, to the device's own history. An
     * event whose guard is false, whose poll fails or that the history refuses is not tried again for the same change
     * or period, as under a partial root. Each firing is its own operation: the root replays whole events
     * (docs/full-root.md).
     */
    void interact(std::uint64_t local_ms) {
        if (!m_interactions || !m_local)
            return;

        if (!m_device.active()) {
            m_paused = true;
            return;
        }

        const auto resumed = std::exchange(m_paused, false);
        const auto now = m_device.time(local_ms);
        const auto time = device_time(local_ms);
        const auto due = m_interactions->due(time.game);

        // Ticks due at one game time are one period.
        for (auto begin = due.begin(); begin != due.end();) {
            const auto end =
                std::find_if(begin, due.end(), [&](const auto& item) { return item.first != begin->first; });
            period(Period(begin, end), local_ms);
            begin = end;
        }

        live(time);

        // The first arm of the binding the history would take runs, and no other.
        for (const auto& change : m_interactions->meet(local_ms, resumed)) {
            for (const auto code : change.codes) {
                try {
                    const auto payload =
                        m_game->encounter(code, change.owner, m_local->replica().view(), time.game, *m_live);
                    bayou::SessionGame::State after;

                    if (payload && admits(*payload, time, after)) {
                        m_local->submit(*payload, now, time.game);
                        break;
                    }
                } catch (const HardError&) {
                    throw; // Its logic failed, not its poll.
                } catch (const std::runtime_error&) {
                }
            }
        }
    }

    /**
     * Whether this device's history would take `payload`, made at `time`, on its view, as it checks an event at
     * submission: `after` is the view with it applied.
     */
    bool admits(const bayou::SessionGame::Payload& payload, bayou::DeviceTime time, bayou::SessionGame::State& after) {
        const auto owner = static_cast<DeviceId>(m_local_owner);
        const bayou::ExecutionContext context{.epoch = static_cast<std::uint32_t>(m_device.state().session),
                                              .origin_identity = owner,
                                              .owner_identity = m_game->owner_scoped() ? owner : 0};
        const auto recorded = m_game->record(payload, time.game, m_device.time(time.now));
        auto app = m_game->application();
        after = m_local->replica().view();

        if (!app.check(after, recorded, context))
            return false;

        app.apply(after, recorded, context);
        return true;
    }

    /// One period's ticks, all due at its game time, each its own operation.
    void period(Period ticks, std::uint64_t local_ms) {
        const auto game_time = static_cast<std::uint32_t>(ticks.front().first);
        const auto now = m_device.time(local_ms);
        live({.now = local_ms, .game = game_time}, true);

        for (const auto& [at, i] : ticks) {
            try {
                auto payload =
                    m_game->tick(m_interactions->ticks()[i].code, m_local->replica().view(), game_time, *m_live);

                // Of a branched tick's arms, the first the history takes.
                while (payload && m_local->submit(*payload, now, game_time) == bayou::Result::Invalid) {
                    std::optional<bayou::SessionGame::Payload> made;

                    for (auto next = m_game->next_arm((*payload)[0]); next && !made; next = m_game->next_arm(*next)) {
                        made = m_game->arm(*next, *payload, m_local->replica().view(), game_time, m_live.get());

                        if (made)
                            break;
                    }

                    payload = made;
                }
            } catch (const HardError&) {
                throw; // Its logic failed, not its poll.
            } catch (const std::runtime_error&) {
                // A failed poll: the firing waits for the next period.
            }
        }

        live({.now = local_ms, .game = game_time});
    }

    /// Device: its own neighborhood fields, as its history's view holds them, on its advertisement; the view's
    /// publication revision is the advertisement's sequence, so it grows with every change.
    void beacon() {
        if (!m_neighbors || !m_local)
            return;

        const auto& view = m_local->replica().view();
        std::array<std::uint8_t, partial::StateFrame::max_beacon_bytes> values{};
        std::uint16_t size = 0;

        // The class's neighborhood fields in field order at their widths, as the package lists them.
        for (std::size_t i = 0; i < m_game->field_count(); ++i) {
            if (m_game->field(i).scope != bayou::FieldScope::Neighborhood)
                continue;

            const auto width = m_game->placement(i).width;
            bayou::store_value(values, {.offset = size, .width = width}, m_game->value(view, i));
            size = static_cast<std::uint16_t>(size + width);
        }

        m_neighbors->beacon(m_local->replica().publication_revision(), std::span(values).first(size));
    }

    /// Device: timeline events this device has not applied, from where its own history stands.
    void open_timeline_events() {
        auto data_bytes = partial::timeline_event_bytes(*m_game);
        bool declared = false;

        for (std::uint32_t type = 1; type <= TimelineEntry::last_game_type; ++type)
            declared = declared || data_bytes(static_cast<std::uint8_t>(type));

        if (!declared)
            return;

        m_timeline.open(timeline_events(), std::move(data_bytes),
                        [this](const partial::TimelineEvent& timeline_event, std::uint32_t game_time) {
                            return apply_timeline_event(timeline_event, game_time);
                        });
    }
};

} // namespace bricks::tet
