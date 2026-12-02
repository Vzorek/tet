#pragma once

#include "bricks/tet/device.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/bayou/resident_games.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/replicator.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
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
          m_library(storage.first_library, storage.second_library),
          m_replicator(m_library, mac, m_hardware, limit, is_root, m_random),
          m_device(storage.control, storage.journal, mac, limit, is_root, m_random,
                   [this](std::uint64_t session) { authorize_root_session(session); }) {
        if (limit < bayou::OwnerLink<4>::max_packet_bytes)
            throw std::runtime_error("transport cannot fit one Bayou record");

        if (!m_services.commitment.select)
            throw std::runtime_error("commitment policy requires a selector");

        m_device.send = [this](const std::vector<std::uint8_t>& bytes) {
            if (send)
                send(bytes);
        };
        m_device.send_nearby = m_replicator.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (send_nearby)
                send_nearby(bytes);
        };
    }

    ~Node() {
        m_owners.clear();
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

        if (!can_host(*game))
            throw std::runtime_error("game requires a full root");

        validate(decode_package(m_library.read(*game)), setup);

        const auto id = m_library.put(encode(Session{
            .nonce = m_random(), .game = *game, .setup = setup_id, .root = m_mac, .root_type = m_root_capability}));
        load_session(id, local_ms);
        return id;
    }

    /**
     * @brief Root: load a session, paused. Reloading the loaded session keeps its run.
     * @throws std::runtime_error If it, its setup or its game is not stored, it is bound to another root, or
     * the setup is invalid for the game. Run control is unchanged then.
     */
    void load_session(std::uint64_t id, std::uint64_t local_ms) {
        if (decode_session(m_library.read(id)).root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        const auto run = m_device.state().seq + 1;
        if (!run || run > UINT32_MAX)
            throw std::runtime_error("run identity space exhausted");

        m_device.load_session(id, run, local_ms);
        follow_register();
    }

    void start(std::uint64_t local_ms) {
        m_device.start(local_ms);
    }

    void pause(std::uint64_t local_ms) {
        m_device.pause(local_ms);
    }

    bool input(const std::string& hardware_event, std::uint64_t local_ms) {
        load();
        if (!m_device.active() || !m_local)
            return false;

        return m_local->input(hardware_event, m_device.time(local_ms));
    }

    /** Sender is the original transport sender, not the last relay hop. */
    void receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (!bytes.empty() && Replicator::handles(bytes[0])) {
            m_replicator.receive(bytes, local_ms);
            return;
        }

        if (!bytes.empty() && bytes[0] == detail::register_magic) {
            m_device.receive(bytes, local_ms);
            return;
        }

        load();
        if (!m_replicate_histories)
            return;

        const auto frame = bayou::LinkEnvelope<>::decode(bytes);
        if (!frame)
            return;

        for (auto& owner : m_owners) {
            if (owner.id != frame->address.owner || owner.class_id != frame->address.class_id)
                continue;

            const auto expected = m_is_root ? owner.mac : m_device.state().root;
            if (sender != expected)
                return;

            owner.history->receive(m_is_root ? owner.id : 1, m_device.time(local_ms), bytes);
            return;
        }
    }

    void poll(std::uint64_t local_ms) {
        follow_register();
        m_replicator.poll(local_ms);
        m_device.poll(local_ms);
        load();
        if (!m_replicate_histories || m_owners.empty() || local_ms < m_next_send)
            return;

        const auto now = m_device.time(local_ms);
        for (std::size_t offset = 0; offset < m_owners.size(); ++offset) {
            const auto index = (m_next_owner + offset) % m_owners.size();
            if (const auto packet = m_owners[index].history->poll(now, m_packet)) {
                m_next_owner = (index + 1) % m_owners.size();
                m_next_send = local_ms + 1000;
                if (send)
                    send(std::vector<std::uint8_t>(m_packet.begin(), m_packet.begin() + packet->bytes));

                break;
            }
        }
    }

    bayou::Result submit(std::uint32_t owner, const bayou::SessionGame::Payload& payload, std::uint64_t local_ms) {
        load();
        if (!m_device.active())
            return bayou::Result::Waiting;

        for (auto& entry : m_owners) {
            if (entry.id == owner && (m_is_root || entry.mac == m_mac))
                return entry.history->submit(payload, m_device.time(local_ms));
        }

        return bayou::Result::Invalid;
    }

    const bayou::SessionReplica* owner(std::uint32_t id) const {
        for (const auto& entry : m_owners) {
            if (entry.id == id)
                return &entry.history->replica();
        }

        return nullptr;
    }

    bool checkpoint() {
        bool accepted = true;
        for (auto& entry : m_owners)
            accepted = entry.history->checkpoint() == bayou::WriteResult::Accepted && accepted;

        return accepted;
    }

    /**
     * @brief Current hardware output, or nothing if no session runs here.
     *
     * The renderer learns whether local input is gated, so the adapter decides how a paused game looks.
     */
    std::optional<std::string> render() {
        return m_local ? m_local->render(!m_device.active()) : std::nullopt;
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

    /// Use when offering games on this root. Peers may still cache and play full games.
    bool can_host(std::uint64_t game_id) const {
        return m_is_root && supports_root(m_root_capability, decode_package(m_library.read(game_id)).required_root);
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
    static constexpr const char* legacy_choices = "legacy string choices; runtime setups use numeric values";

    std::uint64_t m_mac;
    bool m_is_root;
    RootType m_root_capability;
    std::string m_hardware;
    std::function<std::uint64_t()> m_random;
    RootServices m_services;
    struct Owner {
        std::uint64_t mac;
        std::uint32_t id;
        std::uint32_t class_id;
        std::unique_ptr<bayou::OwnerSession> history;
    };
    // Histories are explicitly destroyed before their shared class code.
    std::unique_ptr<bayou::ResidentGames<>> m_classes;
    std::unique_ptr<bayou::SessionGame> m_game;
    std::vector<Owner> m_owners;
    bayou::OwnerSession* m_local = nullptr;
    std::uint64_t m_run = 0; ///< Run that m_status describes.
    Status m_status = Status::Idle;
    std::optional<std::uint64_t> m_attempted; ///< Library version of the last attempt that waited.
    bool m_replicate_histories = false;
    std::uint64_t m_next_send = 0;
    std::size_t m_next_owner = 0;
    std::array<std::uint8_t, bayou::link_datagram_bytes> m_packet{};
    std::string m_problem;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_followed; ///< Session and library version last pinned.
    Library m_library;
    Replicator m_replicator;
    Device m_device;

    void authorize_root_session(std::uint64_t session_id) const {
        const auto session = decode_session(m_library.read(session_id));
        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (session.root != m_mac)
            throw std::runtime_error("the session is bound to another root");

        if (!supports_root(m_root_capability, session.root_type))
            throw std::runtime_error("session requires a full root");

        if (!can_host(session.game))
            throw std::runtime_error("game requires a full root");

        validate(decode_package(m_library.read(session.game)), decode_setup(m_library.read(session.setup)));
    }

    /// Why a package cannot run in a runtime session at all, or nothing.
    static std::optional<std::string> package_problem(const Package& package) {
        if (package.execution != Package::Execution::BayouJs)
            return "rebuild this game as a runtime Bayou package";

        if (package.paused_events == Package::PausedEvents::Discard)
            return "retroactive pause discard is not supported by runtime sessions";

        return std::nullopt;
    }

    /**
     * Whole-setup checks that need no device's hardware type. Duplicate MACs never get this far: decoding a setup
     * rejects them. Row keys, value ranges and adapters per hardware type wait for package metadata.
     */
    static void validate(const Package& package, const Setup& setup) {
        if (const auto problem = package_problem(package))
            throw std::runtime_error(*problem);

        for (const auto& entry : setup.entries) {
            const auto known = std::any_of(package.classes.begin(), package.classes.end(),
                                           [&](const auto& type) { return type.name == entry.class_name; });
            if (!known)
                throw std::runtime_error("setup assigns unknown class " + entry.class_name);

            if (!entry.choices.empty())
                throw std::runtime_error(std::string("setup has ") + legacy_choices);
        }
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
        m_local = nullptr;
        m_owners.clear();
        m_classes.reset();
        m_game.reset();
        m_replicate_histories = false;
    }

    void settle(Status status, std::string problem) {
        m_status = status;
        m_problem = std::move(problem);
    }

    /// An object needed now, or nothing while it is not stored yet.
    std::optional<std::vector<std::uint8_t>> stored(std::uint64_t id, const char* kind) {
        if (m_library.contains(id))
            return m_library.read(id);

        char text[17];
        std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(id));
        m_problem = std::string("waiting for ") + kind + " " + text;
        return std::nullopt;
    }

    /// Session, then setup, then game: an unassigned board stops before it needs the game.
    void attempt(const Register& control) {
        const auto session_bytes = stored(control.session, "session");
        if (!session_bytes)
            return;

        const auto session = decode_session(*session_bytes);
        if (session.root != control.root)
            throw std::runtime_error("session root does not match run control");

        const auto setup_bytes = stored(session.setup, "setup");
        if (!setup_bytes)
            return;

        const auto setup = decode_setup(*setup_bytes);
        const auto* entry = setup.find(m_mac);
        if (!m_is_root && !entry) {
            settle(Status::Unassigned, "unassigned");
            return;
        }

        if (!m_is_root && !entry->choices.empty()) {
            settle(Status::Invalid, legacy_choices);
            return;
        }

        const auto game_bytes = stored(session.game, "game");
        if (!game_bytes)
            return;

        const auto package = decode_package(*game_bytes);
        if (const auto problem = package_problem(package))
            throw std::runtime_error(*problem);

        // Mini-root distributes packages and run control, without replay or archival.
        if (!supports_root(session.root_type, package.required_root))
            throw std::runtime_error("session root does not support this game");

        if (m_is_root)
            authorize_root_session(control.session);

        if (!m_is_root) {
            if (const auto problem = entry_problem(package, *entry, m_hardware)) {
                settle(Status::Invalid, *problem);
                return;
            }
        }

        m_replicate_histories = session.root_type == RootType::Full;
        if (!m_is_root || m_replicate_histories)
            open_histories(control, session, setup, package);

        m_library.touch(session.game);
        settle(Status::Loaded, "");
    }

    void open_histories(const Register& control, const Session& session, const Setup& setup, const Package& package) {
        std::vector<const Setup::Entry*> entries;
        for (const auto& entry : setup.entries)
            entries.push_back(&entry);

        std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });

        if (m_is_root) {
            if (!m_services.open_history)
                throw std::runtime_error("root requires a durable owner-history provider");

            m_classes = std::make_unique<bayou::ResidentGames<>>(package, m_hardware, m_services.memory);
        }

        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = *entries[i];
            if (!m_is_root && entry.mac != m_mac)
                continue;

            const auto selected = std::find_if(package.classes.begin(), package.classes.end(),
                                               [&](const auto& cls) { return cls.name == entry.class_name; });
            if (selected == package.classes.end())
                throw std::runtime_error("unknown assigned class");

            if (!entry.choices.empty())
                throw std::runtime_error(legacy_choices);

            const auto class_id = static_cast<std::uint32_t>(selected - package.classes.begin() + 1);
            const auto owner_id = static_cast<std::uint32_t>(i + 2);
            if (!m_is_root)
                m_game = std::make_unique<bayou::SessionGame>(package, entry.class_name, m_hardware);

            auto& game = m_is_root ? m_classes->at(class_id) : *m_game;
            std::vector<bayou::SetupEntry> row;
            for (const auto& value : entry.values)
                row.push_back({.key = value.key, .value = value.value});

            std::vector<bayou::SetupEntry> external;
            for (const auto& value : entry.environment)
                external.push_back({.key = value.key, .value = value.value});

            std::array<std::uint8_t, 6> mac{};
            for (unsigned byte = 0; byte < 6; ++byte)
                mac[byte] = static_cast<std::uint8_t>(entry.mac >> (8 * (5 - byte)));

            const bayou::OwnerSessionConfig config{
                .epoch = {.epoch = static_cast<std::uint32_t>(control.run), .members = {1, owner_id}, .authority = 0},
                .local = static_cast<bayou::Origin>(m_is_root ? 0 : 1),
                .class_id = class_id,
                .package_id = session.game,
                .setup = {.mac = mac, .run_seed = static_cast<std::uint32_t>(control.run), .row = row},
                .external = external,
                .commitment = m_services.commitment,
                // Node exposes owner-local submissions, with no pending cross-owner outbox.
                // Replica still pins stable prerequisites independently of this policy.
                .can_forget = [](void*, const bayou::SessionReplica::OperationType&) { return true; }};
            auto history = m_is_root ? m_services.open_history(game, config)
                                     : std::make_unique<bayou::DeviceSession>(game, m_device.journal(), config);
            if (!history)
                throw std::runtime_error("owner-history provider returned no history");

            m_device.recovered_time(history->recovered_time());
            if (entry.mac == m_mac)
                m_local = history.get();

            m_owners.push_back({.mac = entry.mac, .id = owner_id, .class_id = class_id, .history = std::move(history)});
        }
    }
};

} // namespace bricks::tet
