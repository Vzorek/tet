#pragma once

#include "bricks/tet/device.hpp"
#include "bricks/tet/bayou/gossip.hpp"
#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/bayou/proxy.hpp"
#include "bricks/tet/bayou/publication_traffic.hpp"
#include "bricks/tet/bayou/relay.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/bayou/resident_games.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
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
    bayou::ResidentGameLimits memory{.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                     .total_arena_bytes = bayou::SessionGame::arena_bytes};
    std::function<std::unique_ptr<bayou::OwnerSession>(bayou::SessionGame&, const bayou::OwnerSessionConfig&)>
        open_history;
    /// Selects which known operations the root commits; only the root is a commitment authority.
    bayou::CommitPolicy commitment = bayou::default_commitment;
};

/**
 * @brief A run played through Bayou owner histories: routing, relays, device gossip, publications, proxied classes
 * and card reports.
 *
 * Opened by `Node` once the register's session (and, on an assigned board, its game) is stored; it opens the run's
 * routing and, on a board or a full root, its histories. A mini-root session runs here too until the mini runtime
 * replaces it (tet/docs/mini-root-games.md). See tet/docs/runtime.md#class-split.
 */
class FullRun final : public Run {
  public:
    /// The board a run is played on; it outlives the run.
    struct Board {
        std::uint64_t mac;
        bool is_root;
        std::string hardware;
        std::function<std::uint64_t()> random;
    };

    /// A published value: its publisher's revision, and whether device gossip knows a newer one (mini-root only).
    struct Published {
        std::uint32_t value = 0;
        std::uint32_t revision = 0;
        bool behind = false;
    };

    /**
     * @param airtime The board's radio budget; the router's frames are its session source until the run ends.
     * @param index The game, or null on a board the setup leaves unassigned: it only routes for the others.
     * @throws std::runtime_error If the run's classes or histories cannot be opened.
     */
    FullRun(Board board, Device& device, Airtime& airtime, const Library& library, const RootSessionServices& services,
            const Register& control, const Session& session, const Setup& setup, const PackageIndex* index)
        : m_board(std::move(board)), m_device(device), m_airtime(airtime), m_library(library), m_services(services),
          m_gossip(m_board.random), m_histories(m_board.mac, m_board.is_root), m_sender(*this) {
        m_histories.attach(m_relay);
        m_histories.attach(m_gossip);
        m_histories.attach(m_publications);
        open_routing(control, session, setup, index);

        const auto linked = session.root_type == RootType::Full;

        if (index && (!m_board.is_root || linked))
            open_histories(control, session, setup, *index, linked);

        m_airtime.attach(m_sender, Airtime::Priority::Session);
    }

    ~FullRun() override {
        m_airtime.detach(m_sender);
    }

    FullRun(const FullRun&) = delete;
    FullRun& operator=(const FullRun&) = delete;

    bool input(const std::string& hardware_event, std::uint64_t local_ms) override {
        if (!m_local)
            return false;

        const auto time = m_device.time(local_ms);
        return m_local->input(hardware_event, time, board_time(local_ms));
    }

    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) override {
        m_histories.receive(sender, bytes, local_ms, [&] { return m_device.time(local_ms); });
    }

    void heard(std::uint64_t sender, std::uint64_t local_ms) override {
        m_histories.heard(sender, local_ms);
    }

    /// Frames go out when the board's airtime asks the router; see `Sender`.
    void poll(std::uint64_t local_ms) override {
        // Before the histories commit and compact what arrived since the last poll.
        collect_card_reports();

        if (!m_local)
            return;

        // A board in a mini-root session commits its own history; a pausable game's events become decidable as the
        // root's clock arrives, also while paused. The router polls only linked histories.
        m_local->maintain(m_device.time(local_ms));

        // Only the owner's board submits its scheduled events, and only while the run is running here.
        if (m_device.active())
            m_local->fire(m_device.time(local_ms), m_device.game_time(local_ms));
    }

    /// The renderer learns whether local input is gated, and the board's time and game time.
    std::optional<std::string> render(std::uint64_t local_ms) override {
        return m_local ? m_local->render(!m_device.active(), board_time(local_ms)) : std::nullopt;
    }

    std::string problem() const override {
        return {};
    }

    /// See `Node::tap`.
    bayou::ProxyHost::Tap tap(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) {
        if (!m_proxy || !m_local)
            return {};

        const auto now = m_device.time(local_ms);
        const auto time = board_time(local_ms);
        auto& own = *m_local;
        return m_proxy->tap(card, input, time, m_device.active(), own.replica(),
                            [&](const bayou::SessionGame::Payload& report) -> std::optional<std::uint32_t> {
                                if (own.submit(report, now, time.game) != bayou::Result::Applied)
                                    return std::nullopt;

                                return own.replica().progress().received[own.replica().local_origin()];
                            });
    }

    /// See `Node::provision_card`.
    bayou::CardStore::Status provision_card(bayou::CardSession& card, const std::string& class_name,
                                            std::uint32_t card_id, bayou::CardStore::Commit& result) {
        const auto index = m_proxy_classes.find(class_name);

        if (!m_proxy || index == m_proxy_classes.end())
            throw std::runtime_error("this board hosts no proxied class " + class_name);

        return m_proxy->provision(card, index->second, card_id, result);
    }

    const bayou::CardReports* card_reports() const {
        return m_card_reports.get();
    }

    /// An event into `owner`'s history, if this board may write it; the run must be active here.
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

    std::optional<bayou::Gossip::Frontier> frontier(std::uint32_t owner) const {
        return m_gossip.frontier(owner);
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
    /// The router's frames, at its own pace of one per second, as the board's session airtime source.
    class Sender final : public Airtime::Source {
      public:
        explicit Sender(FullRun& run) : m_run(run) {}

        std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
            return m_run.m_histories.transmit(local_ms, output, [&] { return m_run.m_device.time(local_ms); });
        }

      private:
        FullRun& m_run;
    };

    Board m_board;
    Device& m_device;
    Airtime& m_airtime;
    const Library& m_library;
    const RootSessionServices& m_services;
    // Declared first so they are destroyed last: histories borrow this shared class code.
    std::unique_ptr<bayou::ResidentGames<>> m_classes;
    std::unique_ptr<bayou::SessionGame> m_game;
    bayou::Relay m_relay;
    bayou::Gossip m_gossip;
    bayou::PublicationTraffic m_publications;
    bayou::HistoryRouter m_histories;
    std::unique_ptr<bayou::ProxyHost> m_proxy;                      ///< Proxied classes this board's readers run.
    std::map<std::string, std::uint32_t> m_proxy_classes;           ///< Their class codes by name.
    std::unique_ptr<bayou::CardReports> m_card_reports;             ///< Root: what readers reported of cards.
    std::vector<std::pair<std::uint32_t, std::size_t>> m_reporters; ///< Root: owner ids and class indexes.
    bayou::OwnerSession* m_local = nullptr;
    Sender m_sender;

    /**
     * How the commitment authority of a pausable game judges an event created at session time `created`: skipped if
     * the root's timeline says the run was paused then. The full root knows its timeline up to its own clock. A board
     * in a mini-root session knows it up to the latest clock the root announced, heard directly or passed on; until
     * then the event stays tentative. Empty for games that cannot be paused and for boards that follow a full root's
     * commits.
     */
    std::function<std::optional<bool>(bayou::TimePoint, bayou::TimePoint)> discard_paused(const PackageIndex& index,
                                                                                          bool linked) const {
        if (!index.allow_pause || (linked && !m_board.is_root))
            return {};

        return [this, linked](bayou::TimePoint created, bayou::TimePoint now) -> std::optional<bool> {
            const auto covered = linked ? std::uint64_t{now} : m_device.covered();
            if (created > covered)
                return std::nullopt;

            return !m_device.state().timeline.running_at(created);
        };
    }

    std::optional<Published> published(std::uint32_t owner,
                                       const std::optional<bayou::PublicationTraffic::Value>& value) const {
        if (!value)
            return std::nullopt;

        const auto known = m_gossip.frontier(owner);
        return Published{
            .value = value->value, .revision = value->revision, .behind = known && known->revision > value->revision};
    }

    /// What adapters and renderers learn of time; rules see only the game time their event recorded.
    bayou::BoardTime board_time(std::uint64_t local_ms) const {
        return {.now = local_ms, .game = m_device.game_time(local_ms)};
    }

    /**
     * Routing for a run, with its traffic classes: every board but the root relays other owners' histories in a
     * full-root session, every board gossips committed frontiers in a mini-root session (see relays.md), and every
     * board passes publications on in both (see publications.md). Without the game, `index` is null and owners'
     * classes are unknown.
     */
    void open_routing(const Register& control, const Session& session, const Setup& setup, const PackageIndex* index) {
        const auto linked = session.root_type == RootType::Full;
        m_histories.open(control.root, linked);

        if (linked && !m_board.is_root)
            m_relay.open(control.root);

        if (!linked)
            m_gossip.open({.epoch = static_cast<std::uint32_t>(control.run)});

        bayou::PublicationTraffic::Run run{.epoch = static_cast<std::uint32_t>(control.run)};
        const auto entries = sorted_entries(setup);

        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto type = index ? index->find_class(entries[i]->class_name) : std::nullopt;
            run.roster.push_back({.owner = static_cast<std::uint32_t>(i + 2),
                                  .mac = entries[i]->mac,
                                  .class_id = type ? static_cast<std::uint32_t>(*type + 1) : 0});
        }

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
     * What a history publishes: on the board that plays it, its neighborhood, global and environment fields; on the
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
     * Class code for this run. A board loads its class's logic and its adapter. The root loads logic only for the
     * classes other devices play, and loads its own class again with its adapter, if it has one, for its own part.
     */
    void load_games(const Session& session, const Setup& setup, const PackageIndex& index) {
        const auto code = m_library.package_code(session.game);
        const auto* own = setup.find(m_board.mac);
        const auto own_class = own ? index.find_class(own->class_name) : std::nullopt;

        if (own && !own_class)
            throw std::runtime_error("unknown assigned class");

        if (m_board.is_root) {
            bayou::ResidentGames<>::Selection replayed;

            for (const auto& entry : setup.entries) {
                const auto selected = index.find_class(entry.class_name);

                if (!selected)
                    throw std::runtime_error("unknown assigned class");

                if (entry.mac != m_board.mac)
                    replayed.set(*selected);
            }

            const auto& limits = m_services.memory;
            const auto hosted = own ? hosted_count(index, *own_class) : 0;
            const auto engines = replayed.count() + (own ? 1 : 0) + hosted;

            if (!limits.class_arena_bytes || engines > limits.total_arena_bytes / limits.class_arena_bytes)
                throw std::runtime_error("session exceeds the root's JS arena budget");

            if (replayed.any())
                m_classes = std::make_unique<bayou::ResidentGames<>>(index, code, limits, replayed);
        }

        if (!own)
            return;

        const auto arena = m_board.is_root ? m_services.memory.class_arena_bytes : bayou::SessionGame::arena_bytes;
        m_game = bayou::load_class<bayou::SessionGame>(index, code, *own_class,
                                                       index.adapter_range(*own_class, m_board.hardware), arena);
    }

    /// Proxied classes a reader of class index `host` runs, each in its own engine.
    static std::size_t hosted_count(const PackageIndex& index, std::size_t host) {
        return std::count_if(index.classes.begin(), index.classes.end(),
                             [&](const auto& type) { return type.proxy && ((type.proxy->hosts >> host) & 1); });
    }

    /**
     * In a full-root session the root commits and archives every history, and each board links its own to the root. In
     * a mini-root session the root opens none: each board is the only writer of its history and commits it itself.
     */
    void open_histories(const Register& control, const Session& session, const Setup& setup, const PackageIndex& index,
                        bool linked) {
        if (m_board.is_root && !m_services.open_history)
            throw std::runtime_error("root requires a durable owner-history provider");

        load_games(session, setup, index);
        const auto entries = sorted_entries(setup);

        // Every owner starts from the environment values the root resolved for this session.
        std::vector<bayou::SetupEntry> external;

        for (const auto& value : session.environment)
            external.push_back({.key = value.code, .value = value.value});

        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = *entries[i];

            if (!m_board.is_root && entry.mac != m_board.mac)
                continue;

            const auto class_id = static_cast<std::uint32_t>(*index.find_class(entry.class_name) + 1);
            const auto owner_id = static_cast<std::uint32_t>(i + 2);
            auto& game = entry.mac == m_board.mac ? *m_game : m_classes->at(class_id);
            std::vector<bayou::SetupEntry> row;

            for (const auto& value : entry.values)
                row.push_back({.key = value.key, .value = value.value});

            std::array<std::uint8_t, 6> mac{};

            for (unsigned byte = 0; byte < 6; ++byte)
                mac[byte] = static_cast<std::uint8_t>(entry.mac >> (8 * (5 - byte)));

            using Mode = bayou::OwnerSessionConfig::Mode;
            const bayou::OwnerSessionConfig config{
                .epoch = {.epoch = static_cast<std::uint32_t>(control.run),
                          .members = {1, owner_id},
                          .authority = static_cast<bayou::Origin>(linked ? 0 : 1)},
                .local = static_cast<bayou::Origin>(m_board.is_root ? 0 : 1),
                .class_id = class_id,
                .package_id = session.game,
                .setup = {.mac = mac, .run_seed = static_cast<std::uint32_t>(control.run), .row = row},
                .external = external,
                .commitment = linked ? m_services.commitment : bayou::solo_commitment,
                // Node exposes owner-local submissions, with no pending cross-owner outbox.
                // Replica still pins stable prerequisites independently of this policy.
                .can_forget = [](void*, const bayou::SessionReplica::OperationType&) { return true; },
                .mode = linked ? Mode::Linked : Mode::Solo,
                .discard_paused = discard_paused(index, linked)};
            auto history = m_board.is_root ? m_services.open_history(game, config)
                                           : std::make_unique<bayou::DeviceSession>(game, m_device.journal(), config);

            if (!history)
                throw std::runtime_error("owner-history provider returned no history");

            m_device.recovered_time(history->recovered_time());
            auto& added = m_histories.add(
                {.mac = entry.mac, .id = owner_id, .class_id = class_id, .history = std::move(history)});
            m_reporters.emplace_back(owner_id, class_id - 1);
            m_publications.add({.owner = owner_id,
                                .history = &added,
                                .fields = published_fields(game, entry.mac == m_board.mac),
                                .own = entry.mac == m_board.mac});

            if (entry.mac != m_board.mac)
                continue;

            m_local = &added;
            open_proxy(session, index, class_id - 1, control.run, owner_id);

            if (!linked)
                m_gossip.open(
                    {.epoch = static_cast<std::uint32_t>(control.run), .owner = owner_id, .history = m_local});
        }

        if (m_board.is_root && linked)
            open_card_reports(index);
    }

    /// Proxied classes this board's own class may host, with their adapters for this board's hardware.
    void open_proxy(const Session& session, const PackageIndex& index, std::size_t own_class, std::uint64_t run,
                    std::uint32_t owner_id) {
        const auto arena = m_board.is_root ? m_services.memory.class_arena_bytes : bayou::ProxyHost::arena_bytes;
        auto proxy =
            std::make_unique<bayou::ProxyHost>(index, m_library.package_code(session.game), own_class, m_board.hardware,
                                               static_cast<std::uint32_t>(run), owner_id, arena);

        if (proxy->empty())
            return;

        for (std::size_t i = 0; i < index.classes.size(); ++i) {
            if (index.classes[i].proxy)
                m_proxy_classes.emplace(index.classes[i].name, static_cast<std::uint32_t>(i + 1));
        }

        m_proxy = std::move(proxy);
    }

    void open_card_reports(const PackageIndex& index) {
        std::vector<std::uint32_t> hosts;

        for (const auto& type : index.classes)
            hosts.push_back(type.proxy ? type.proxy->hosts : 0);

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
