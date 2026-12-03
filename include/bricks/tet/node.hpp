#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/full_run.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/replicator.hpp"
#include "bricks/tet/run.hpp"
#include "bricks/tet/setup_validation.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet {

static_assert(RegisterPacket::max_bytes <= bayou::link_datagram_bytes,
              "the register with a full timeline must fit one datagram");

/**
 * @brief Everything a board runs: run control, the object library and its replication, and the loaded run.
 *
 * Fetches the session that run control names, with its game and setup, and plays the part that the
 * setup gives to this board's MAC through a `Run`. A board without a part reports itself unassigned without waiting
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
          m_library(storage.first_library, storage.second_library),
          m_replicator(m_library, mac, m_hardware, limit, is_root, m_random),
          m_device(storage.control, storage.journal, mac, limit, is_root, m_random,
                   [this](std::uint64_t session) { authorize_root_session(session); }),
          m_airtime(limit) {
        if (limit < bayou::SessionLink::max_packet_bytes)
            throw std::runtime_error("transport cannot fit one Bayou record");

        if (!m_services.commitment.select)
            throw std::runtime_error("commitment policy requires a selector");

        m_airtime.send = [this](const std::vector<std::uint8_t>& bytes) {
            if (send)
                send(bytes);
        };
        m_airtime.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (send_nearby)
                send_nearby(bytes);
        };
        m_airtime.attach(m_device.commands(), Airtime::Priority::Command);
        m_airtime.attach(m_device.neighbours(), Airtime::Priority::Register);
        m_airtime.attach(m_replicator, Airtime::Priority::Transfer);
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

        require_runtime(index);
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
        push(local_ms);
    }

    /**
     * @brief Root: start the run.
     * @throws std::runtime_error If no session is loaded, this board does not command it, or the run has used
     * `Timeline::operator_boundaries` starts and pauses.
     */
    void start(std::uint64_t local_ms) {
        m_device.start(local_ms);
        push(local_ms);
    }

    /**
     * @brief Root: pause the run.
     * @throws std::runtime_error If no session is loaded, this board does not command it, its game does not allow
     * pausing (`allowPause`, see tet/docs/runtime.md#paused-events), or the run has used
     * `Timeline::operator_boundaries` starts and pauses.
     */
    void pause(std::uint64_t local_ms) {
        const auto& control = m_device.state();

        if (m_is_root && control.seq != 0 && control.root == m_mac)
            require_pausable(control.session);

        m_device.pause(local_ms);
        push(local_ms);
    }

    bool input(const std::string& hardware_event, std::uint64_t local_ms) {
        load();
        if (!m_device.active() || !m_run)
            return false;

        return m_run->input(hardware_event, local_ms);
    }

    /** Sender is the original transport sender, not the last relay hop. */
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        m_device.heard(local_ms);

        if (!bytes.empty() && Replicator::handles(bytes[0])) {
            m_replicator.receive(bytes, local_ms);
            heard(sender, local_ms);
            return;
        }

        if (!bytes.empty() && (bytes[0] == detail::register_magic || bytes[0] == detail::clock_magic)) {
            m_device.receive(bytes, local_ms, sender);
            heard(sender, local_ms);
            return;
        }

        load();

        if (m_run)
            m_run->receive(sender, bytes, local_ms);
    }

    /// Does what is due, then sends what the airtime budget allows.
    void poll(std::uint64_t local_ms) {
        follow_register();
        m_replicator.update(local_ms);
        m_device.poll(local_ms);
        load();

        if (m_run)
            m_run->poll(local_ms);

        m_airtime.poll(local_ms);
    }

    /**
     * @brief Run one tap of a card on this reader: the card's class executes `input` against the card's state.
     *
     * While paused no event runs; confirmed ring entries are still cleared and pending ones reported. See
     * tet/docs/proxied-devices.md.
     */
    bayou::ProxyHost::Tap tap(bayou::CardSession& card, const std::string& input, std::uint64_t local_ms) {
        load();
        return m_full ? m_full->tap(card, input, local_ms) : bayou::ProxyHost::Tap{};
    }

    /**
     * @brief Provision a card of a proxied class for this run, with logical id `card_id`.
     * @throws std::runtime_error If this board hosts no such class.
     */
    bayou::CardStore::Status provision_card(bayou::CardSession& card, const std::string& class_name,
                                            std::uint32_t card_id, bayou::CardStore::Commit& result) {
        load();

        if (!m_full)
            throw std::runtime_error("this board hosts no proxied class " + class_name);

        return m_full->provision_card(card, class_name, card_id, result);
    }

    /// Root: reports of card events collected from readers' histories, or nothing without proxied classes.
    const bayou::CardReports* card_reports() const {
        return m_full ? m_full->card_reports() : nullptr;
    }

    bayou::Result submit(std::uint32_t owner, const bayou::SessionGame::Payload& payload, std::uint64_t local_ms) {
        load();
        if (!m_device.active())
            return bayou::Result::Waiting;

        return m_full ? m_full->submit(owner, payload, local_ms) : bayou::Result::Invalid;
    }

    const bayou::SessionReplica* owner(std::uint32_t id) const {
        return m_full ? m_full->owner(id) : nullptr;
    }

    bool checkpoint() {
        return !m_full || m_full->checkpoint();
    }

    /// What device gossip has told this board of an owner's history in a mini-root session; see relays.md.
    std::optional<bayou::Gossip::Frontier> frontier(std::uint32_t owner) const {
        return m_full ? m_full->frontier(owner) : std::nullopt;
    }

    /// Other owners' history datagrams this board carries in a full-root session; see relays.md.
    const bayou::Relay& relay() const {
        static const bayou::Relay closed;
        return m_full ? m_full->relay() : closed;
    }

    using Published = FullRun::Published;

    /**
     * @brief `owner`'s neighborhood field `code` (owner class × 65536 + field code) while that owner is in reach:
     * this board's own value, or the latest advertisement heard within `PublicationTraffic::expiry_ms`.
     */
    std::optional<Published> neighborhood(std::uint32_t owner, std::uint32_t code, std::uint64_t local_ms) const {
        return m_full ? m_full->neighborhood(owner, code, local_ms) : std::nullopt;
    }

    /// The latest value of `owner`'s global field `code` this board has learnt, from any number of hops away.
    std::optional<Published> global(std::uint32_t owner, std::uint32_t code) const {
        return m_full ? m_full->global(owner, code) : std::nullopt;
    }

    /**
     * @brief An environment field's value: the start value the root resolved for the session, joined with every
     * contribution this board has learnt of. Empty on a board that runs no class of the game.
     */
    std::optional<std::uint32_t> environment(std::uint32_t code) const {
        return m_full ? m_full->environment(code) : std::nullopt;
    }

    /// Publications of this run: tables and counters; see publications.md.
    const bayou::PublicationTraffic& publications() const {
        static const bayou::PublicationTraffic closed;
        return m_full ? m_full->publications() : closed;
    }

    /**
     * @brief Current hardware output, or nothing if no session runs here.
     *
     * The renderer learns whether local input is gated, so the adapter decides how a paused game looks, and
     * the board's time and game time, so it can show clocks and animations.
     */
    std::optional<std::string> render(std::uint64_t local_ms) {
        return m_run ? m_run->render(local_ms) : std::nullopt;
    }

    Status status() const {
        const auto& control = m_device.state();
        if (!control.seq)
            return Status::Idle;

        return control.run == m_run_id ? m_status : Status::Waiting;
    }

    /**
     * @brief Why no part is played here, or empty.
     */
    std::string problem() const {
        if (!m_problem.empty())
            return m_problem;

        if (const auto run = m_run ? m_run->problem() : std::string{}; !run.empty())
            return run;

        return m_device._error;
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

    /// Every frame this board sends, counted per source.
    const Airtime& airtime() const {
        return m_airtime;
    }

  private:
    std::uint64_t m_mac;
    bool m_is_root;
    RootType m_root_capability;
    std::string m_hardware;
    std::function<std::uint64_t()> m_random;
    RootServices m_services;
    std::uint64_t m_run_id = 0; ///< Run that m_status describes.
    Status m_status = Status::Idle;
    std::optional<std::uint64_t> m_attempted; ///< Library version of the last attempt that waited.
    std::string m_problem;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_followed; ///< Session and library version last pinned.
    Library m_library;
    Replicator m_replicator;
    Device m_device;
    Airtime m_airtime;
    // Declared last so it is destroyed first: the run borrows the library, the device, its journal and the airtime.
    std::unique_ptr<Run> m_run;
    FullRun* m_full = nullptr; ///< m_run, for what only Bayou runs offer.

    /// Root: refuse a command that would pause a run of a game that does not allow pausing.
    void require_pausable(std::uint64_t session_id) const {
        const auto session = decode_session(m_library.read(session_id));
        const auto index = decode_package_index(m_library.package_source(session.game));

        if (!index.allow_pause)
            throw std::runtime_error("game " + index.name + " does not allow pausing");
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

    /// Mini-runtime packages (ABI 2) play once the mini runtime runs sessions (tet/docs/mini-root-games.md, step 7).
    static void require_runtime(const PackageIndex& index) {
        if (index.execution != Package::Execution::BayouJs)
            throw std::runtime_error("game needs the mini runtime, which this firmware does not run yet");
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

        if (control.run != m_run_id)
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
        m_run_id = run;
        m_attempted.reset();
        m_status = Status::Waiting;
        m_problem.clear();
    }

    void unload() {
        m_device.announce_clock(false);
        m_full = nullptr;
        m_run.reset();
    }

    /// A command goes out at once, if a token is free; nothing else is sent outside `poll`.
    void push(std::uint64_t local_ms) {
        m_airtime.poll(local_ms, Airtime::Priority::Command);
    }

    /// Notes the original sender of a frame Node consumed itself.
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

        // A board without a part still relays, gossips and passes publications on for the others.
        if (!m_is_root && !entry) {
            open_run(control, session, setup, nullptr);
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

        require_runtime(index);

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

        open_run(control, session, setup, &index);

        // Boards of a pausable mini-root game commit only what the root's clock announcements say was not paused.
        // Only the root announces, and it opens no histories in a mini-root session, so this may follow them.
        m_device.announce_clock(m_is_root && session.root_type != RootType::Full && index.allow_pause);

        m_library.touch(session.game);
        settle(Status::Loaded, "");
    }

    /// The run's routing and, unless this board only routes for the others (`index` null), its histories.
    void open_run(const Register& control, const Session& session, const Setup& setup, const PackageIndex* index) {
        FullRun::Board board{.mac = m_mac, .is_root = m_is_root, .hardware = m_hardware, .random = m_random};
        auto run = std::make_unique<FullRun>(std::move(board), m_device, m_airtime, m_library, m_services, control,
                                             session, setup, index);
        m_full = run.get();
        m_run = std::move(run);
    }
};

} // namespace bricks::tet
