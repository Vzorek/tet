#pragma once

#include "bricks/tet/device.hpp"
#include "bricks/tet/bayou/gossip.hpp"
#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/bayou/proxy.hpp"
#include "bricks/tet/bayou/relay.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/bayou/resident_games.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/replicator.hpp"
#include "bricks/tet/setup_validation.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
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
 * @brief Everything a board runs: run control, the object library and its replication.
 *
 * Fetches the session that run control names, with its game and setup, and plays the part that the
 * setup gives to this board's MAC. A board without a part reports itself unassigned without waiting
 * for the game. See tet/docs/runtime.md.
 */
class Node {
  public:
    /**
     * @brief What this board does with the current run.
     */
    enum class Status {
        Idle,       ///< No session is loaded.
        Waiting,    ///< A needed object is not stored yet; retried whenever the library changes.
        Unassigned, ///< The setup has no entry for this MAC; the game is not needed.
        Invalid,    ///< This board's entry cannot run here; kept until the run changes.
        Failed,     ///< Stored objects failed to load deterministically; kept until the run changes.
        Loaded,     ///< Playing this board's part, or controlling the session on the root.
    };

    /**
     * @brief Partitions of a board.
     */
    struct Storage {
        chronicler::PartitionHandle control;
        chronicler::PartitionHandle journal;
        chronicler::PartitionHandle first_library;
        chronicler::PartitionHandle second_library;
    };

    using RootServices = RootSessionServices;

    /// Broadcasts a packet to the network or to neighbours only; may be empty.
    std::function<void(const std::vector<std::uint8_t>&)> send;
    std::function<void(const std::vector<std::uint8_t>&)> send_nearby;
    std::size_t _load_attempts = 0; ///< Load evaluations since boot, for diagnostics and tests.

    /**
     * @param mac Identity of this board.
     * @param hardware Hardware type, which selects the adapter.
     * @param limit Largest packet the transport can carry; the same on all boards.
     * @param random Source of random numbers.
     * @param root_capability Local hardware capability; affects only root commands, never peer admission.
     */
    Node(Storage storage, std::uint64_t mac, std::string hardware, std::size_t limit, bool is_root,
         std::function<std::uint64_t()> random, RootType root_capability = RootType::Mini, RootServices services = {})
        : m_mac(mac), m_is_root(is_root), m_root_capability(root_capability), m_hardware(std::move(hardware)),
          m_random(std::move(random)), m_services(std::move(services)),
          m_library(storage.first_library, storage.second_library), m_gossip(m_random), m_histories(mac, is_root),
          m_replicator(m_library, mac, m_hardware, limit, is_root, m_random),
          m_device(storage.control, storage.journal, mac, limit, is_root, m_random,
                   [this](std::uint64_t session) { authorize_root_session(session); }) {
        if (limit < bayou::SessionLink::max_packet_bytes)
            throw std::runtime_error("transport cannot fit one Bayou record");

        if (!m_services.commitment.select)
            throw std::runtime_error("commitment policy requires a selector");

        m_device.send = [this](const std::vector<std::uint8_t>& bytes) {
            if (send)
                send(bytes);
        };
        m_histories.send = [this](const std::vector<std::uint8_t>& bytes) {
            if (send)
                send(bytes);
        };
        m_histories.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (send_nearby)
                send_nearby(bytes);
        };
        m_histories.attach(m_relay);
        m_histories.attach(m_gossip);
        m_device.send_nearby = m_replicator.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (send_nearby)
                send_nearby(bytes);
        };
    }

    ~Node() {
        unload();
    }

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    /**
     * @brief Operator recovery for run-control storage written by older firmware, which Node refuses to load.
     *
     * Erases the session journal, then run control; the library is kept. Never called implicitly.
     * @throws std::runtime_error If run control is in the current format: erasing it could reuse event identities;
     *         or on a root: its command counter numbers runs, so clearing it could reuse run ids.
     */
    static void clear_legacy_run_control(Storage storage, bool is_root) {
        if (is_root)
            throw std::runtime_error("a root's run control is never cleared: new runs could reuse its run ids");

        Device::clear_legacy_storage(storage.control, storage.journal);
    }

    /**
     * @brief Root: create a session of a setup with the newest version of its game, and load it paused.
     * @return The session id.
     * @throws std::runtime_error If the setup or its game is not stored, or the setup is invalid for the game.
     */
    std::uint64_t create_session(std::uint64_t setup_id, std::uint64_t local_ms) {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        const auto setup = decode_setup(m_library.read(setup_id));
        const auto game = m_library.newest_game(setup.game);

        if (!game)
            throw std::runtime_error("game " + setup.game + " is not in the library");

        const auto index = decode_package_index(m_library.package_source(*game));

        if (!can_host(index))
            throw std::runtime_error("game requires a full root");

        validate(index, setup, seen_hardware());

        // Environment start values are resolved once, here, so that every device starts from the same ones.
        const auto nonce = m_random();
        const auto id = m_library.put(encode(Session{.nonce = nonce,
                                                     .game = *game,
                                                     .setup = setup_id,
                                                     .root = m_mac,
                                                     .root_type = m_root_capability,
                                                     .environment = resolve_environment(index, setup, m_mac, nonce)}));
        load_session(id, local_ms);
        return id;
    }

    /**
     * @brief Root: every problem and warning of a setup with the newest version of its game, for offering setups.
     * @throws std::runtime_error If the setup or its game is not stored, or the game must be rebuilt.
     */
    std::vector<SetupProblem> check_setup(std::uint64_t setup_id) const {
        const auto setup = decode_setup(m_library.read(setup_id));
        const auto game = m_library.newest_game(setup.game);

        if (!game)
            throw std::runtime_error("game " + setup.game + " is not in the library");

        return validate_setup(decode_package_index(m_library.package_source(*game)), setup, m_mac, seen_hardware());
    }

    /**
     * @brief Root: load a session, paused. Reloading the loaded session keeps its run.
     * @throws std::runtime_error If it, its setup or its game is not stored, it is bound to another root, the
     * setup is invalid for the game, or reloading would pause a running game that does not allow pausing. Run
     * control is unchanged then.
     */
    void load_session(std::uint64_t id, std::uint64_t local_ms) {
        if (decode_session(m_library.read(id)).root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        const auto& control = m_device.state();

        if (control.seq != 0 && control.session == id && control.timeline.running())
            require_pausable(id);

        const auto run = m_device.state().seq + 1;
        if (!run || run > UINT32_MAX)
            throw std::runtime_error("run identity space exhausted");

        m_device.load_session(id, run, local_ms);
        follow_register();
    }

    void start(std::uint64_t local_ms) {
        m_device.start(local_ms);
    }

    /**
     * @brief Root: pause the run.
     * @throws std::runtime_error If no session is loaded, this board does not command it, or its game does not allow
     * pausing (`allowPause`, see tet/docs/runtime.md#paused-events).
     */
    void pause(std::uint64_t local_ms) {
        const auto& control = m_device.state();

        if (m_is_root && control.seq != 0 && control.root == m_mac)
            require_pausable(control.session);

        m_device.pause(local_ms);
    }

    bool input(const std::string& hardware_event, std::uint64_t local_ms) {
        load();
        if (!m_device.active() || !m_local)
            return false;

        const auto time = m_device.time(local_ms);
        return m_local->input(hardware_event, time, board_time(local_ms));
    }

    /** Sender is the original transport sender, not the last relay hop. */
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (!bytes.empty() && Replicator::handles(bytes[0])) {
            m_replicator.receive(bytes, local_ms);
            m_histories.heard(sender, local_ms);
            return;
        }

        if (!bytes.empty() && (bytes[0] == detail::register_magic || bytes[0] == detail::clock_magic)) {
            m_device.receive(bytes, local_ms, sender);
            m_histories.heard(sender, local_ms);
            return;
        }

        load();
        m_histories.receive(sender, bytes, local_ms, [&] { return m_device.time(local_ms); });
    }

    void poll(std::uint64_t local_ms) {
        follow_register();
        m_replicator.poll(local_ms);
        m_device.poll(local_ms);
        load();
        // Before the histories commit and compact what arrived since the last poll.
        collect_card_reports();
        m_histories.poll(local_ms, [&] { return m_device.time(local_ms); });

        if (!m_local)
            return;

        // A board in a mini-root session commits its own history; a pausable game's events become decidable as the
        // root's clock arrives, also while paused. The router polls only linked histories.
        m_local->maintain(m_device.time(local_ms));

        // Only the owner's board submits its scheduled events, and only while the run is running here.
        if (m_device.active())
            m_local->fire(m_device.time(local_ms), m_device.game_time(local_ms));
    }

    /**
     * @brief Run one tap of a card on this reader: the card's class executes `input` against the card's state.
     *
     * While paused no event runs; confirmed ring entries are still cleared and pending ones reported. See
     * tet/docs/proxied-devices.md.
     */
    bayou::ProxyHost::Tap tap(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) {
        load();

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

    /**
     * @brief Provision a card of a proxied class for this run, with logical id `card_id`.
     * @throws std::runtime_error If this board hosts no such class.
     */
    bayou::CardStore::Status provision_card(bayou::CardSession& card, const std::string& class_name,
                                            std::uint32_t card_id, bayou::CardStore::Commit& result) {
        load();
        const auto index = m_proxy_classes.find(class_name);

        if (!m_proxy || index == m_proxy_classes.end())
            throw std::runtime_error("this board hosts no proxied class " + class_name);

        return m_proxy->provision(card, index->second, card_id, result);
    }

    /// Root: reports of card events collected from readers' histories, or nothing without proxied classes.
    const bayou::CardReports* card_reports() const {
        return m_card_reports.get();
    }

    bayou::Result submit(std::uint32_t owner, const bayou::SessionGame::Payload& payload, std::uint64_t local_ms) {
        load();
        if (!m_device.active())
            return bayou::Result::Waiting;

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

    /// What device gossip has told this board of an owner's history in a mini-root session; see relays.md.
    std::optional<bayou::Gossip::Frontier> frontier(std::uint32_t owner) const {
        return m_gossip.frontier(owner);
    }

    /// Other owners' history datagrams this board carries in a full-root session; see relays.md.
    const bayou::Relay& relay() const {
        return m_relay;
    }

    /**
     * @brief Current hardware output, or nothing if no session runs here.
     *
     * The renderer learns whether local input is gated, so the adapter decides how a paused game looks, and
     * the board's time and game time, so it can show clocks and animations.
     */
    std::optional<std::string> render(std::uint64_t local_ms) {
        return m_local ? m_local->render(!m_device.active(), board_time(local_ms)) : std::nullopt;
    }

    Status status() const {
        const auto& control = m_device.state();
        if (!control.seq)
            return Status::Idle;

        return control.run == m_run ? m_status : Status::Waiting;
    }

    /**
     * @brief Why no part is played here, or empty.
     */
    std::string problem() const {
        return m_problem.empty() ? m_device._error : m_problem;
    }

    /// Use when offering games on this root. Peers may still cache and play full games. Superseded package
    /// versions cannot be hosted: they must be rebuilt.
    bool can_host(std::uint64_t game_id) const {
        const auto head = m_library.read(game_id, 0, 2);

        if (head.size() < 2 || head[1] < detail::indexed_package_version)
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

  private:
    std::uint64_t m_mac;
    bool m_is_root;
    RootType m_root_capability;
    std::string m_hardware;
    std::function<std::uint64_t()> m_random;
    RootServices m_services;
    // Histories are explicitly destroyed before their shared class code.
    std::unique_ptr<bayou::ResidentGames<>> m_classes;
    std::unique_ptr<bayou::SessionGame> m_game;
    bayou::OwnerSession* m_local = nullptr;
    std::unique_ptr<bayou::ProxyHost> m_proxy;                      ///< Proxied classes this board's readers run.
    std::map<std::string, std::uint32_t> m_proxy_classes;           ///< Their class codes by name.
    std::unique_ptr<bayou::CardReports> m_card_reports;             ///< Root: what readers reported of cards.
    std::vector<std::pair<std::uint32_t, std::size_t>> m_reporters; ///< Root: owner ids and class indexes.
    std::uint64_t m_run = 0;                                        ///< Run that m_status describes.
    Status m_status = Status::Idle;
    std::optional<std::uint64_t> m_attempted; ///< Library version of the last attempt that waited.
    std::string m_problem;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_followed; ///< Session and library version last pinned.
    Library m_library;
    bayou::Relay m_relay;
    bayou::Gossip m_gossip;
    bayou::HistoryRouter m_histories;
    Replicator m_replicator;
    Device m_device;

    /**
     * How the commitment authority of a pausable game judges an event created at session time `created`: skipped if
     * the root's timeline says the run was paused then. The full root knows its timeline up to its own clock. A board
     * in a mini-root session knows it up to the latest clock the root announced, heard directly or passed on; until
     * then the event stays tentative. Empty for games that cannot be paused and for boards that follow a full root's
     * commits.
     */
    std::function<std::optional<bool>(bayou::TimePoint, bayou::TimePoint)> discard_paused(const PackageIndex& index,
                                                                                          bool linked) const {
        if (!index.allow_pause || (linked && !m_is_root))
            return {};

        return [this, linked](bayou::TimePoint created, bayou::TimePoint now) -> std::optional<bool> {
            const auto covered = linked ? std::uint64_t{now} : m_device.covered();
            if (created > covered)
                return std::nullopt;

            return !m_device.state().timeline.running_at(created);
        };
    }

    /// Root: refuse a command that would pause a run of a game that does not allow pausing.
    void require_pausable(std::uint64_t session_id) const {
        const auto session = decode_session(m_library.read(session_id));
        const auto index = decode_package_index(m_library.package_source(session.game));

        if (!index.allow_pause)
            throw std::runtime_error("game " + index.name + " does not allow pausing");
    }

    /// What adapters and renderers learn of time; rules see only the game time their event recorded.
    bayou::BoardTime board_time(std::uint64_t local_ms) const {
        return {.now = local_ms, .game = m_device.game_time(local_ms)};
    }

    /// Before every command naming a session; checks adapters against every hardware type heard so far.
    void authorize_root_session(std::uint64_t session_id) const {
        const auto session = decode_session(m_library.read(session_id));
        const auto index = decode_package_index(m_library.package_source(session.game));
        check_root_session(session, index, decode_setup(m_library.read(session.setup)), seen_hardware());
    }

    void check_root_session(const Session& session, const PackageIndex& index, const Setup& setup,
                            const SeenHardware& seen) const {
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (session.root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        if (!supports_root(m_root_capability, session.root_type))
            throw std::runtime_error("session requires a full root");

        if (!can_host(index))
            throw std::runtime_error("game requires a full root");

        validate(index, setup, seen);
        check_environment(index, session);
    }

    bool can_host(const PackageIndex& index) const {
        return m_is_root && supports_root(m_root_capability, index.required_root);
    }

    /// Hardware types heard in advertisements, and this board's own.
    SeenHardware seen_hardware() const {
        SeenHardware out{{m_mac, m_hardware}};

        for (const auto& [mac, peer] : m_replicator._peers)
            out.emplace(mac, peer.hardware);

        return out;
    }

    /**
     * @throws std::runtime_error Listing every problem of the setup, if any is not a warning.
     */
    void validate(const PackageIndex& index, const Setup& setup, const SeenHardware& seen) const {
        std::string errors;

        for (const auto& problem : validate_setup(index, setup, m_mac, seen)) {
            if (problem.warning())
                continue;

            errors += errors.empty() ? "invalid setup: " : "; ";
            errors += problem.describe();
        }

        if (!errors.empty())
            throw std::runtime_error(errors);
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

        m_library.pin({ids.begin(), ids.end()});
        m_replicator.require(std::move(ids));
    }

    void load() {
        const auto& control = m_device.state();
        if (!control.seq)
            return;

        if (control.run != m_run)
            switch_run(control.run);

        // A stored id never changes content: only a missing object is worth another attempt.
        if (m_status != Status::Waiting || m_attempted == m_library._version)
            return;

        m_attempted = m_library._version;
        ++_load_attempts;

        try {
            attempt(control);
        } catch (const std::exception& error) {
            unload();
            settle(Status::Failed, error.what());
        }
    }

    /// Destroy old borrowers before releasing journal storage or class engines.
    void switch_run(std::uint64_t run) {
        unload();
        m_device.release_journal();
        m_run = run;
        m_attempted.reset();
        m_status = Status::Waiting;
        m_problem.clear();
    }

    void unload() {
        m_device.announce_clock(false);
        m_proxy.reset();
        m_proxy_classes.clear();
        m_card_reports.reset();
        m_reporters.clear();
        m_local = nullptr;
        m_gossip.close();
        m_relay.close();
        m_histories.clear();
        m_classes.reset();
        m_game.reset();
    }

    void settle(Status status, std::string problem) {
        m_status = status;
        m_problem = std::move(problem);
    }

    /// Whether an object needed now is stored; otherwise records what is awaited.
    bool available(std::uint64_t id, const char* kind) {
        if (m_library.contains(id))
            return true;

        char text[17];
        std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(id));
        m_problem = std::string("waiting for ") + kind + " " + text;
        return false;
    }

    /// Why this board's own entry cannot run here, or empty. Whole-setup problems are the root's to report.
    std::string own_problems(const PackageIndex& index, const Setup& setup, std::uint64_t root) const {
        std::string out;

        for (const auto& problem : validate_setup(index, setup, root, {{m_mac, m_hardware}})) {
            const auto own = problem.mac == m_mac || problem.code == SetupProblem::Code::LegacySetup;

            if (problem.warning() || !own)
                continue;

            out += out.empty() ? "" : "; ";
            out += problem.text;
        }

        return out;
    }

    /// Session, then setup, then game: an unassigned board stops before it needs the game.
    void attempt(const Register& control) {
        if (!available(control.session, "session"))
            return;

        const auto session = decode_session(m_library.read(control.session));

        if (session.root != control.root)
            throw std::runtime_error("session root does not match run control");

        if (!available(session.setup, "setup"))
            return;

        const auto setup = decode_setup(m_library.read(session.setup));
        const auto* entry = setup.find(m_mac);

        // A board without a part still relays or gossips for the others.
        if (!m_is_root && !entry) {
            open_routing(control, session);
            settle(Status::Unassigned, "unassigned");
            return;
        }

        if (!available(session.game, "game"))
            return;

        // Only the index is read here; class code is read range by range as it is loaded.
        const auto index = decode_package_index(m_library.package_source(session.game));

        // Mini-root distributes packages and run control, without replay or archival.
        if (!supports_root(session.root_type, index.required_root))
            throw std::runtime_error("session root does not support this game");

        // Loading never depends on what the root has heard; commands check adapters against that.
        if (m_is_root)
            check_root_session(session, index, setup, {{m_mac, m_hardware}});

        if (!m_is_root) {
            if (const auto problem = own_problems(index, setup, session.root); !problem.empty()) {
                settle(Status::Invalid, problem);
                return;
            }

            check_environment(index, session);
        }

        const auto linked = session.root_type == RootType::Full;
        open_routing(control, session);

        // Boards of a pausable mini-root game commit only what the root's clock announcements say was not paused.
        m_device.announce_clock(m_is_root && !linked && index.allow_pause);

        if (!m_is_root || linked)
            open_histories(control, session, setup, index, linked);

        m_library.touch(session.game);
        settle(Status::Loaded, "");
    }

    /**
     * Routing for a run, with its traffic classes: every board but the root relays other owners' histories in a
     * full-root session, and every board gossips committed frontiers in a mini-root session (see relays.md).
     */
    void open_routing(const Register& control, const Session& session) {
        const auto linked = session.root_type == RootType::Full;
        m_histories.open(control.root, linked);

        if (linked && !m_is_root)
            m_relay.open(control.root);

        if (!linked)
            m_gossip.open({.epoch = static_cast<std::uint32_t>(control.run)});
    }

    /**
     * Class code for this run. A board loads its class's logic and its adapter. The root loads logic only for the
     * classes other devices play, and loads its own class again with its adapter, if it has one, for its own part.
     */
    void load_games(const Session& session, const Setup& setup, const PackageIndex& index) {
        const auto code = m_library.package_code(session.game);
        const auto* own = setup.find(m_mac);
        const auto own_class = own ? index.find_class(own->class_name) : std::nullopt;

        if (own && !own_class)
            throw std::runtime_error("unknown assigned class");

        if (m_is_root) {
            bayou::ResidentGames<>::Selection replayed;

            for (const auto& entry : setup.entries) {
                const auto selected = index.find_class(entry.class_name);

                if (!selected)
                    throw std::runtime_error("unknown assigned class");

                if (entry.mac != m_mac)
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

        const auto arena = m_is_root ? m_services.memory.class_arena_bytes : bayou::SessionGame::arena_bytes;
        m_game = bayou::load_class<bayou::SessionGame>(index, code, *own_class,
                                                       index.adapter_range(*own_class, m_hardware), arena);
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
        if (m_is_root && !m_services.open_history)
            throw std::runtime_error("root requires a durable owner-history provider");

        load_games(session, setup, index);

        std::vector<const Setup::Entry*> entries;

        for (const auto& entry : setup.entries)
            entries.push_back(&entry);

        std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });

        // Every owner starts from the environment values the root resolved for this session.
        std::vector<bayou::SetupEntry> external;

        for (const auto& value : session.environment)
            external.push_back({.key = value.code, .value = value.value});

        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = *entries[i];

            if (!m_is_root && entry.mac != m_mac)
                continue;

            const auto class_id = static_cast<std::uint32_t>(*index.find_class(entry.class_name) + 1);
            const auto owner_id = static_cast<std::uint32_t>(i + 2);
            auto& game = entry.mac == m_mac ? *m_game : m_classes->at(class_id);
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
                .local = static_cast<bayou::Origin>(m_is_root ? 0 : 1),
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
            auto history = m_is_root ? m_services.open_history(game, config)
                                     : std::make_unique<bayou::DeviceSession>(game, m_device.journal(), config);

            if (!history)
                throw std::runtime_error("owner-history provider returned no history");

            m_device.recovered_time(history->recovered_time());
            auto& added = m_histories.add(
                {.mac = entry.mac, .id = owner_id, .class_id = class_id, .history = std::move(history)});
            m_reporters.emplace_back(owner_id, class_id - 1);

            if (entry.mac != m_mac)
                continue;

            m_local = &added;
            open_proxy(session, index, class_id - 1, control.run, owner_id);

            if (!linked)
                m_gossip.open(
                    {.epoch = static_cast<std::uint32_t>(control.run), .owner = owner_id, .history = m_local});
        }

        if (m_is_root && linked)
            open_card_reports(index);
    }

    /// Proxied classes this board's own class may host, with their adapters for this board's hardware.
    void open_proxy(const Session& session, const PackageIndex& index, std::size_t own_class, std::uint64_t run,
                    std::uint32_t owner_id) {
        const auto arena = m_is_root ? m_services.memory.class_arena_bytes : bayou::ProxyHost::arena_bytes;
        auto proxy = std::make_unique<bayou::ProxyHost>(index, m_library.package_code(session.game), own_class,
                                                        m_hardware, static_cast<std::uint32_t>(run), owner_id, arena);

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
