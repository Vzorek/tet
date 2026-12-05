#pragma once

#include "bricks/tet/device.hpp"
#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/bayou/host.hpp"
#include "bricks/tet/bayou/publication_traffic.hpp"
#include "bricks/tet/bayou/relay.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/bayou/loaded_games.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/partial_run.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/radio/uplink.hpp"
#include "bricks/tet/run.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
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
 * @brief A full-root run played through Bayou owner histories: routing, relays, publications, guest classes and
 * card reports.
 *
 * Opened by `Node` once the register's session (and, on an assigned device, its game) is stored; it opens the run's
 * routing and its histories. A game with a root class (a singleton with timeline events, built for the partial-root
 * runtime) runs it on the root in a `partial::RootPlay` instead of a history, which pushes its timeline events into the
 * register's timeline; devices apply them in order (`partial::TimelineEvents`), each becoming an operation of the
 * device's own history. Requests are partial-root only. A
 * game with a partial root plays as a `partial::PartialRun` instead. See tet/docs/runtime.md#class-split and
 * tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root.
 */
class FullRun final : public Run {
  public:
    using Resident = RunResident;

    /// A published value and its publisher's revision.
    struct Published {
        std::uint32_t value = 0;
        std::uint32_t revision = 0;
    };

    /**
     * @param airtime The resident's radio budget; the router's frames are its session source until the run ends.
     * @param index The game, or null on a device the setup leaves unassigned: it only routes for the others.
     * @throws std::runtime_error If the session is not a full-root one, or the run's classes or histories cannot be
     * opened.
     */
    FullRun(Resident resident, Device& device, Airtime& airtime, const Library& library,
            const RootSessionServices& services, const Register& control, const Session& session, const Setup& setup,
            const PackageIndex* index)
        : m_resident(std::move(resident)), m_device(device), m_airtime(airtime), m_library(library),
          m_services(services), m_histories(m_resident.mac, m_resident.is_root), m_sender(*this) {
        if (session.root_type != RootType::Full)
            throw std::runtime_error("a full run needs a full-root session");

        m_histories.attach(m_relay);
        m_histories.attach(m_publications);
        open_routing(control, session, setup, index);

        if (index)
            open_histories(control, session, setup, *index);

        open_uplink(static_cast<std::uint32_t>(control.run));
        attach(m_sender, Airtime::Priority::Session);
    }

    ~FullRun() override {
        for (auto* source : m_attached)
            m_airtime.detach(*source);

        m_airtime.flood().adapt(false);
    }

    FullRun(const FullRun&) = delete;
    FullRun& operator=(const FullRun&) = delete;

    /// Only while the run is active here: a paused run takes no input. The root's organizer events also while paused.
    bool input(const std::string& hardware_event, std::uint64_t local_ms) override {
        if (m_root) {
            refresh_lvars();
            return m_root->input(hardware_event, device_time(local_ms)) == partial::RootPlay::Result::Applied;
        }

        if (!m_local || !m_device.active())
            return false;

        const auto time = m_device.time(local_ms);
        return m_local->input(hardware_event, time, device_time(local_ms));
    }

    /// Publications do not yet use the signal strength: distance is built for games with a partial root only.
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms,
                 std::optional<std::int8_t>) override {
        m_now = local_ms;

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

        // Before the histories commit and compact what arrived since the last poll.
        collect_card_reports();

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

        // Only the owner's device submits its scheduled events, and only while the run is running here.
        if (m_device.active())
            m_local->fire(m_device.time(local_ms), m_device.game_time(local_ms));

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
    std::optional<std::string> render(std::uint64_t local_ms, const std::optional<Guest>& guest) override {
        if (m_root)
            return m_game->has_renderer() ? std::optional(m_game->render(m_root->state(), !m_device.active(),
                                                                         device_time(local_ms), guest))
                                          : std::nullopt;

        return m_local ? m_local->render(!m_device.active(), device_time(local_ms), guest) : std::nullopt;
    }

    /// The root class's journal full, or its snapshot too large for one record, stops the run.
    std::optional<Error> error() const override {
        if (m_root && m_root->full())
            return Error::StorageFull;

        return std::nullopt;
    }

    std::string problem() const override {
        if (m_root && m_root->oversized())
            return "the root's snapshot outgrew one journal record; input stops until a new run";

        return error() ? "device journal full: the root class's records are not stored; input stops until a new run"
                       : std::string{};
    }

    std::string warning() const override {
        return m_root && m_root->refused() ? partial::timeline_warning(m_root->refused()) : std::string{};
    }

    /// The root class's play on the root, or null.
    const partial::RootPlay* root() const {
        return m_root.get();
    }

    /// A device's timeline events applied so far.
    const partial::TimelineEvents& timeline() const {
        return m_timeline;
    }

    /// The largest timeline event number this device's own history holds.
    std::uint32_t timeline_events() const {
        return m_local ? m_game->timeline_events(m_local->replica().view()) : 0;
    }

    /// See `Node::visit`.
    bayou::Host::Visit visit(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) {
        if (!m_host || !m_local)
            return {};

        const auto now = m_device.time(local_ms);
        const auto time = device_time(local_ms);
        auto& own = *m_local;
        return m_host->visit(card, input, time, m_device.active(), own.replica(),
                             [&](const bayou::SessionGame::Payload& report) -> std::optional<std::uint32_t> {
                                 if (own.submit(report, now, time.game) != bayou::Result::Applied)
                                     return std::nullopt;

                                 return own.replica().progress().received[own.replica().local_origin()];
                             });
    }

    /// See `Node::provision_card`.
    bayou::CardStore::Status provision_card(bayou::CardSession& card, const std::string& class_name,
                                            std::uint32_t card_id, bayou::CardStore::Commit& result) {
        const auto index = m_guest_classes.find(class_name);

        if (!m_host || index == m_guest_classes.end())
            throw std::runtime_error("this resident hosts no guest class " + class_name);

        return m_host->provision(card, index->second, card_id, result);
    }

    const bayou::CardReports* card_reports() const {
        return m_card_reports.get();
    }

    /// An event into `owner`'s history, if this device may write it; the run must be active here.
    bayou::Result submit(std::uint32_t owner, const bayou::SessionGame::Payload& payload, std::uint64_t local_ms) {
        auto* history = m_histories.writable(owner);
        return history ? history->submit(payload, m_device.time(local_ms), m_device.game_time(local_ms))
                       : bayou::Result::Invalid;
    }

    const bayou::SessionReplica* owner(std::uint32_t id) const {
        const auto* history = m_histories.find(id);
        return history ? &history->replica() : nullptr;
    }

    bool checkpoint() {
        return m_histories.checkpoint();
    }

    const bayou::Relay& relay() const {
        return m_relay;
    }

    std::optional<Published> neighborhood(std::uint32_t owner, std::uint32_t code, std::uint64_t local_ms) const {
        return published(owner, m_publications.neighborhood(owner, code, local_ms));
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

  private:
    /// The router's frames, at its own pace of one per second, as the resident's session airtime source.
    class Sender final : public Airtime::Source {
      public:
        explicit Sender(FullRun& run) : m_run(run) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            return m_run.m_histories.transmit(local_ms, output, [&] { return m_run.m_device.time(local_ms); });
        }

      private:
        FullRun& m_run;
    };

    /// A device's own history operations as its uplink's events; the root holding them marks nothing more here, as the
    /// history retires only what the root committed (tet/docs/radio.md#uplink).
    class OwnEvents final : public Uplink::Events {
      public:
        explicit OwnEvents(FullRun& run) : m_run(run) {}

        std::uint32_t made() const override {
            return m_run.m_local ? m_run.m_local->own_operations() : 0;
        }

        std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
            return m_run.m_local ? m_run.m_local->write_own(sequence, output) : std::nullopt;
        }

        void acknowledged(std::uint32_t) override {}

      private:
        FullRun& m_run;
    };

    /// The root class reads no neighborhood values and has none (scope rule), so its carrier knows no owners, hears
    /// no class and advertises nothing.
    class NoNeighbours final : public partial::StateCarrier::Directory {
      public:
        std::optional<std::uint32_t> owner(std::uint64_t) const override {
            return std::nullopt;
        }

        std::optional<std::size_t> class_of(std::uint32_t) const override {
            return std::nullopt;
        }

        std::optional<std::uint32_t> neighborhood_code(std::uint32_t, std::uint8_t) const override {
            return std::nullopt;
        }
    };

    Resident m_resident;
    Device& m_device;
    Airtime& m_airtime;
    const Library& m_library;
    const RootSessionServices& m_services;
    // Declared first so they are destroyed last: histories borrow this shared class code.
    std::unique_ptr<bayou::LoadedGames<>> m_classes;
    std::unique_ptr<bayou::SessionGame> m_game;
    bayou::Relay m_relay;
    bayou::PublicationTraffic m_publications;
    bayou::HistoryRouter m_histories;
    std::unique_ptr<bayou::Host> m_host;                            ///< Guest classes this device hosts.
    std::map<std::string, std::uint32_t> m_guest_classes;           ///< Their class codes by name.
    std::unique_ptr<bayou::CardReports> m_card_reports;             ///< Root: what hosts reported of cards.
    std::vector<std::pair<std::uint32_t, std::size_t>> m_reporters; ///< Root: owner ids and class indexes.
    bayou::OwnerSession* m_local = nullptr;
    std::uint32_t m_local_owner = 0;
    Sender m_sender;
    OwnEvents m_own_events{*this};
    Uplink m_uplink;
    std::uint32_t m_uplinked = 0; ///< Own operations the uplink was last told of.
    // The root class and timeline event catch-up. The carrier holds the root's LVar reads, joined from its histories;
    // it is no airtime source. The ack batch acknowledges the owners' uplinks.
    NoNeighbours m_directory;
    std::vector<partial::LvarTable::Slot> m_slots;
    std::unique_ptr<partial::StateCarrier> m_carrier;
    AckBatch m_acks;
    partial::TimelineEvents m_timeline;
    std::unique_ptr<partial::RootPlay> m_root;
    std::vector<bayou::SetupEntry> m_start; ///< Environment start values the root resolved for the session.
    std::vector<Airtime::Source*> m_attached;
    std::uint64_t m_now =
        0; ///< Local time of the poll or frame being handled: a timeline event applied then is stamped with it.

    void attach(Airtime::Source& source, Airtime::Priority priority) {
        m_airtime.attach(source, priority);
        m_attached.push_back(&source);
    }

    /**
     * Joins the root's LVar reads from the histories it holds: each owner's environment components (stable
     * contributions, which are never skipped, so admitted is final) and the start values, as owner 1, which no setup
     * entry has. The root class's `RootPlay` floors them by what its records read.
     */
    void refresh_lvars() {
        const auto& table = m_carrier->lvars();
        const auto join = [&](std::uint32_t owner, std::uint8_t slot, std::uint64_t value) {
            const auto flag = table.slot(slot).kind == bayou::LvarKind::Flag;
            const auto word = static_cast<std::uint32_t>(std::min<std::uint64_t>(value, 0xffffffffu));
            const auto joined = flag ? std::min(word, std::uint32_t{1}) : word;
            m_carrier->contribute({.owner = flag ? 0 : owner, .slot = slot, .value = joined});
        };

        for (const auto& [owner, class_index] : m_reporters) {
            const auto* history = m_histories.find(owner);

            if (!history || !m_classes)
                continue;

            const auto& game = m_classes->at(static_cast<std::uint32_t>(class_index + 1));

            for (std::size_t target = 0; target < game.target_count(); ++target) {
                const auto field = game.target(target);
                const auto slot = table.slot_of(field.code, 0);

                if (field.scope != bayou::FieldScope::Environment || !slot)
                    continue;

                std::uint64_t sum = 0;

                for (bayou::Origin origin = 0; origin < 2; ++origin)
                    sum += history->replica().stable_component(static_cast<bayou::Target>(target), origin).value_or(0);

                join(owner, *slot, sum);
            }
        }

        for (const auto& start : m_start) {
            if (const auto slot = table.slot_of(start.key, 0))
                join(1, *slot, start.value);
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

        const auto payload =
            m_game->timeline_event(timeline_event.number, timeline_event.type, timeline_event.data, game_time);

        if (!payload)
            throw HardError(Error::Package, "a timeline event this class cannot apply");

        return m_local->submit(*payload, m_device.time(m_now), game_time) == bayou::Result::Applied;
    }

    /**
     * How the commitment authority of a pausable game judges an event created at session time `created`: skipped if
     * the root's timeline says the run was paused then. The root knows its timeline up to its own clock. Empty for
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
     * Routing for a run, with its traffic classes: every resident but the root relays other owners' histories (see
     * relays.md), and every resident passes publications on (see publications.md). Without the game, `index` is null
     * and owners' classes are unknown.
     */
    void open_routing(const Register& control, const Session& session, const Setup& setup, const PackageIndex* index) {
        m_histories.open(control.root, true, static_cast<std::uint32_t>(control.run));
        bayou::PublicationTraffic::Run run{.epoch = static_cast<std::uint32_t>(control.run)};
        std::vector<bayou::Relay::Member> members;
        const auto entries = sorted_entries(setup);

        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto type = index ? index->find_class(entries[i]->class_name) : std::nullopt;
            const auto owner = static_cast<std::uint32_t>(i + 2);
            run.roster.push_back({.owner = owner,
                                  .mac = entries[i]->mac,
                                  .class_id = type ? static_cast<std::uint32_t>(*type + 1) : 0});
            members.push_back({.owner = owner, .mac = entries[i]->mac});
        }

        if (!m_resident.is_root)
            m_relay.open(control.root, std::move(members));

        for (const auto& value : session.environment)
            run.environment.push_back({.key = value.code, .value = value.value});

        m_publications.open(std::move(run));
    }

    /// Setup entries by MAC: owner ids are their positions plus two.
    static std::vector<const Setup::Entry*> sorted_entries(const Setup& setup) {
        std::vector<const Setup::Entry*> entries;

        for (const auto& entry : setup.entries)
            entries.push_back(&entry);

        std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });
        return entries;
    }

    /**
     * What a history publishes: on the device that plays it, its neighborhood, global and environment fields; on the
     * full root, every other owner's environment contributions too, as it holds their histories.
     */
    static std::vector<bayou::PublicationTraffic::Field> published_fields(const bayou::SessionGame& game, bool own) {
        using Kind = bayou::PublicationTraffic::Kind;
        using Scope = bayou::FieldScope;
        std::vector<bayou::PublicationTraffic::Field> fields;

        const auto kind = [own](Scope scope) -> std::optional<Kind> {
            if (scope == Scope::Environment)
                return Kind::Environment;

            if (!own || scope == Scope::Local)
                return std::nullopt;

            return scope == Scope::Neighborhood ? Kind::Neighborhood : Kind::Global;
        };

        for (std::size_t i = 0; i < game.field_count(); ++i) {
            const auto field = game.field(i);

            if (const auto published = kind(field.scope); published && *published != Kind::Environment)
                fields.push_back({.code = field.code, .kind = *published, .index = static_cast<std::uint8_t>(i)});
        }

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
     * Class code for this run. A device loads its class's logic and its device adapter. The root loads logic only for
     * the classes other devices play, and loads its own class again with its device adapter, if it has one, for its
     * own part.
     */
    void load_games(const Session& session, const Setup& setup, const PackageIndex& index) {
        const auto code = m_library.package_code(session.game);
        const auto* own = setup.find(m_resident.mac);
        const auto own_class = own ? index.find_class(own->class_name) : std::nullopt;

        if (own && !own_class)
            throw std::runtime_error("unknown assigned class");

        if (m_resident.is_root) {
            bayou::LoadedGames<>::Selection replayed;

            for (const auto& entry : setup.entries) {
                const auto selected = index.find_class(entry.class_name);

                if (!selected)
                    throw std::runtime_error("unknown assigned class");

                if (entry.mac != m_resident.mac)
                    replayed.set(*selected);
            }

            const auto& limits = m_services.memory;
            const auto hosted = own ? hosted_count(index, *own_class) : 0;
            const auto engines = replayed.count() + (own ? 1 : 0) + hosted;

            if (!limits.class_arena_bytes || engines > limits.total_arena_bytes / limits.class_arena_bytes)
                throw std::runtime_error("session exceeds the root's JS arena budget");

            if (replayed.any())
                m_classes = std::make_unique<bayou::LoadedGames<>>(index, code, limits, replayed);
        }

        if (!own)
            return;

        const auto arena = m_resident.is_root ? m_services.memory.class_arena_bytes : bayou::SessionGame::arena_bytes;
        m_game = bayou::load_class<bayou::SessionGame>(index, code, *own_class,
                                                       index.adapter_range(*own_class, m_resident.device_type), arena);
    }

    /// Guest classes a host of class index `host` runs, each in its own engine.
    static std::size_t hosted_count(const PackageIndex& index, std::size_t host) {
        return std::count_if(index.classes.begin(), index.classes.end(),
                             [&](const auto& type) { return type.guest && ((type.guest->hosts >> host) & 1); });
    }

    /// The root commits and archives every history, and each device links its own to the root.
    void open_histories(const Register& control, const Session& session, const Setup& setup,
                        const PackageIndex& index) {
        if (m_resident.is_root && !m_services.open_history)
            throw std::runtime_error("root requires a durable owner-history provider");

        load_games(session, setup, index);
        const auto entries = sorted_entries(setup);

        // Every owner starts from the environment values the root resolved for this session.
        std::vector<bayou::SetupEntry> external;

        for (const auto& value : session.environment)
            external.push_back({.key = value.code, .value = value.value});

        m_start = external;

        // Before the histories, which then open none for the root class.
        if (m_resident.is_root && m_game && m_game->abi() == static_cast<std::uint32_t>(Package::Execution::Partial))
            open_root_class(static_cast<std::uint32_t>(control.run), entries, external);

        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = *entries[i];

            if (!m_resident.is_root && entry.mac != m_resident.mac)
                continue;

            // The root class's state is the root's own play, not a history.
            if (m_root && entry.mac == m_resident.mac)
                continue;

            const auto class_id = static_cast<std::uint32_t>(*index.find_class(entry.class_name) + 1);
            const auto owner_id = static_cast<std::uint32_t>(i + 2);
            auto& game = entry.mac == m_resident.mac ? *m_game : m_classes->at(class_id);
            std::vector<bayou::SetupEntry> row;

            for (const auto& value : entry.values)
                row.push_back({.key = value.key, .value = value.value});

            std::array<std::uint8_t, 6> mac{};

            for (unsigned byte = 0; byte < 6; ++byte)
                mac[byte] = static_cast<std::uint8_t>(entry.mac >> (8 * (5 - byte)));

            const bayou::OwnerSessionConfig config{
                .epoch = {.epoch = static_cast<std::uint32_t>(control.run), .members = {1, owner_id}, .authority = 0},
                .local = static_cast<bayou::Origin>(m_resident.is_root ? 0 : 1),
                .class_id = class_id,
                .package_id = session.game,
                .setup = {.mac = mac, .run_seed = static_cast<std::uint32_t>(control.run), .row = row},
                .external = external,
                .commitment = m_services.commitment,
                // Node exposes owner-local submissions, with no pending cross-owner outbox.
                // Replica still pins stable prerequisites independently of this policy.
                .can_forget = [](void*, const bayou::SessionReplica::OperationType&) { return true; },
                .discard_paused = discard_paused(index)};
            auto history = m_resident.is_root
                               ? m_services.open_history(game, config)
                               : std::make_unique<bayou::DeviceSession>(game, m_device.journal(), config);

            if (!history)
                throw std::runtime_error("owner-history provider returned no history");

            m_device.recovered_time(history->recovered_time());
            auto& added = m_histories.add(
                {.mac = entry.mac, .id = owner_id, .class_id = class_id, .history = std::move(history)});
            m_reporters.emplace_back(owner_id, class_id - 1);
            m_publications.add({.owner = owner_id,
                                .history = &added,
                                .fields = published_fields(game, entry.mac == m_resident.mac),
                                .own = entry.mac == m_resident.mac});

            if (entry.mac != m_resident.mac)
                continue;

            m_local = &added;
            m_local_owner = owner_id;
            open_host(session, index, class_id - 1, control.run, owner_id);
        }

        if (m_resident.is_root)
            open_card_reports(index);

        if (m_local)
            open_timeline_events();
    }

    /**
     * Both ends of the uplink (tet/docs/radio.md#uplink): a resident sends its own operations through it, and the root
     * acknowledges what each owner's history holds. Duplicates on the root and retries on a resident are failed
     * deliveries for the resident's Flood TTL, which adapts for the run.
     */
    void open_uplink(std::uint32_t run) {
        if (m_resident.is_root) {
            m_acks.open(run);
            attach(m_acks, Airtime::Priority::Ack);
            m_histories.on_uplink = [this](std::uint32_t owner, std::uint32_t holds, bool duplicate) {
                if (holds)
                    m_acks.add(owner, holds);

                if (duplicate)
                    m_airtime.flood().missed(m_now);
            };
        } else if (m_local) {
            m_local->uplinked(true);
            m_uplinked = m_local->own_operations();
            m_uplink.open(run, m_local_owner, m_own_events, m_local->peer_holds());
            m_uplink.report(m_airtime.flood());
            attach(m_uplink, Airtime::Priority::Requests);
        }

        m_airtime.flood().adapt(true);
    }

    /// Setup values a class resolves for the owner of `entry` in run `run`; `row` keeps them.
    static bayou::SetupContext context(const Setup::Entry& entry, std::uint32_t run,
                                       std::vector<bayou::SetupEntry>& row) {
        std::array<std::uint8_t, 6> mac{};

        for (unsigned byte = 0; byte < 6; ++byte)
            mac[byte] = static_cast<std::uint8_t>(entry.mac >> (8 * (5 - byte)));

        row.clear();

        for (const auto& value : entry.values)
            row.push_back({.key = value.key, .value = value.value});

        return {.mac = mac, .run_seed = run, .row = row};
    }

    /// Root: the root class's play, replayed from the device journal, and the timeline events it serves.
    void open_root_class(std::uint32_t run, const std::vector<const Setup::Entry*>& entries,
                         std::span<const bayou::SetupEntry> external) {
        const auto own = std::find_if(entries.begin(), entries.end(),
                                      [&](const auto* entry) { return entry->mac == m_resident.mac; });
        const auto owner = static_cast<std::uint32_t>(own - entries.begin() + 2);
        std::vector<bayou::SetupEntry> row;
        const auto setup = context(**own, run, row);

        m_slots = partial::lvar_slots(*m_game);
        m_carrier = std::make_unique<partial::StateCarrier>(m_resident.random, m_directory, m_slots,
                                                            partial::StateCarrier::Plan{});
        m_root = std::make_unique<partial::RootPlay>(*m_game, m_device.journal(), *m_carrier, m_acks);
        m_root->fits = [this](const partial::TimelineEvent& timeline_event) {
            return m_device.fits(timeline_event.type, timeline_event.data);
        };
        m_root->on_timeline_event = [this](const partial::TimelineEvent&) { push_timeline(m_now); };

        try {
            m_root->open(run, owner, setup, external);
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

    /// Device: timeline events this device has not applied, from where its own history stands.
    void open_timeline_events() {
        const auto words = partial::timeline_event_words(*m_game);

        if (!partial::has_timeline_events(words))
            return;

        m_timeline.open(timeline_events(), words,
                        [this](const partial::TimelineEvent& timeline_event, std::uint32_t game_time) {
                            return apply_timeline_event(timeline_event, game_time);
                        });
    }

    /// Guest classes this device's own class may host, with their device adapters for this device's device type.
    void open_host(const Session& session, const PackageIndex& index, std::size_t own_class, std::uint64_t run,
                   std::uint32_t owner_id) {
        const auto arena = m_resident.is_root ? m_services.memory.class_arena_bytes : bayou::Host::arena_bytes;
        auto host =
            std::make_unique<bayou::Host>(index, m_library.package_code(session.game), own_class,
                                          m_resident.device_type, static_cast<std::uint32_t>(run), owner_id, arena);

        if (host->empty())
            return;

        for (std::size_t i = 0; i < index.classes.size(); ++i) {
            if (index.classes[i].guest)
                m_guest_classes.emplace(index.classes[i].name, static_cast<std::uint32_t>(i + 1));
        }

        m_host = std::move(host);
    }

    void open_card_reports(const PackageIndex& index) {
        std::vector<std::uint32_t> hosts;

        for (const auto& type : index.classes)
            hosts.push_back(type.guest ? type.guest->hosts : 0);

        if (std::any_of(hosts.begin(), hosts.end(), [](auto mask) { return mask != 0; }))
            m_card_reports = std::make_unique<bayou::CardReports>(std::move(hosts));
    }

    void collect_card_reports() {
        if (!m_card_reports)
            return;

        for (const auto& [owner, class_index] : m_reporters) {
            if (const auto* history = m_histories.find(owner))
                m_card_reports->scan(owner, class_index, history->replica());
        }
    }
};

} // namespace bricks::tet
