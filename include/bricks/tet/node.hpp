#pragma once

#include "bricks/tet/device.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/bayou/resident_games.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/replicator.hpp"

#include <cstdint>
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
 * setup gives to this board's MAC. A board without a part stores and passes on the events.
 */
class Node {
  public:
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
          m_device(storage.control, storage.journal, mac, limit, is_root,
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
     * @brief Root: create a session of a setup with the newest version of its game, and load it paused.
     * @return The session id.
     * @throws std::runtime_error If the setup or its game is not stored.
     */
    std::uint64_t create_session(std::uint64_t setup_id, std::uint64_t local_ms) {
        const auto setup = decode_setup(m_library.read(setup_id));
        const auto game = m_library.newest_game(setup.game);

        if (!game)
            throw std::runtime_error("game " + setup.game + " is not in the library");

        if (!m_is_root)
            throw std::runtime_error("only the root issues commands");

        if (!can_host(*game))
            throw std::runtime_error("game requires a full root");

        const auto id = m_library.put(encode(Session{
            .nonce = m_random(), .game = *game, .setup = setup_id, .root = m_mac, .root_type = m_root_capability}));
        load_session(id, local_ms);
        return id;
    }

    /**
     * @brief Root: load a session, paused.
     * @throws std::runtime_error If it is not stored or is bound to another root.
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
     */
    std::optional<std::string> render() {
        return m_local ? m_local->render() : std::nullopt;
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
    std::uint64_t m_loaded_run = 0;
    bool m_replicate_histories = false;
    std::uint64_t m_next_send = 0;
    std::size_t m_next_owner = 0;
    std::array<std::uint8_t, bayou::link_datagram_bytes> m_packet{};
    std::string m_problem;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_searched; ///< Session and library version without result.
    std::optional<std::pair<std::uint64_t, std::uint64_t>> m_followed; ///< Same, for follow_register.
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
        if (!control.seq || control.run == m_loaded_run)
            return;

        // Destroy old borrowers before releasing journal storage or class engines.
        m_local = nullptr;
        m_owners.clear();
        m_classes.reset();
        m_game.reset();
        m_device.release_journal();
        const std::pair attempt{control.run, m_library._version};
        if (m_searched == attempt)
            return;

        try {
            const auto session = decode_session(m_library.read(control.session));
            if (session.root != control.root)
                throw std::runtime_error("session root does not match run control");

            const auto setup = decode_setup(m_library.read(session.setup));
            const auto package = decode_package(m_library.read(session.game));
            if (package.execution != Package::Execution::BayouJs)
                throw std::runtime_error("rebuild this game as a runtime Bayou package");

            if (package.paused_events == Package::PausedEvents::Discard)
                throw std::runtime_error("retroactive pause discard is not supported by runtime sessions");

            if (m_is_root)
                authorize_root_session(control.session);

            std::vector<const Setup::Entry*> entries;
            for (const auto& entry : setup.entries)
                entries.push_back(&entry);

            std::sort(entries.begin(), entries.end(), [](const auto* a, const auto* b) { return a->mac < b->mac; });
            for (std::size_t i = 1; i < entries.size(); ++i) {
                if (entries[i - 1]->mac == entries[i]->mac)
                    throw std::runtime_error("duplicate device in setup");
            }

            if (entries.size() > UINT32_MAX - 2)
                throw std::runtime_error("owner identity capacity exceeded");

            // Mini-root distributes packages and run control, without replay or archival.
            if (!supports_root(session.root_type, package.required_root))
                throw std::runtime_error("session root does not support this game");

            m_replicate_histories = session.root_type == RootType::Full;
            if (m_is_root && !m_replicate_histories) {
                m_library.touch(session.game);
                m_loaded_run = control.run;
                m_problem.clear();
                return;
            }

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

                const auto class_id = static_cast<std::uint32_t>(selected - package.classes.begin() + 1);
                const auto owner_id = static_cast<std::uint32_t>(i + 2);
                if (!m_is_root)
                    m_game = std::make_unique<bayou::SessionGame>(package, entry.class_name, m_hardware);

                auto& game = m_is_root ? m_classes->at(class_id) : *m_game;
                std::vector<bayou::SetupEntry> row;
                if (!entry.choices.empty())
                    throw std::runtime_error("runtime setups require numeric values, not legacy choices");

                for (const auto& value : entry.values)
                    row.push_back({.key = value.key, .value = value.value});

                std::vector<bayou::SetupEntry> external;
                for (const auto& value : entry.environment)
                    external.push_back({.key = value.key, .value = value.value});

                std::array<std::uint8_t, 6> mac{};
                for (unsigned byte = 0; byte < 6; ++byte)
                    mac[byte] = static_cast<std::uint8_t>(entry.mac >> (8 * (5 - byte)));

                const bayou::OwnerSessionConfig config{
                    .epoch = {.epoch = static_cast<std::uint32_t>(control.run),
                              .members = {1, owner_id},
                              .authority = 0},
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

                m_owners.push_back(
                    {.mac = entry.mac, .id = owner_id, .class_id = class_id, .history = std::move(history)});
            }

            m_library.touch(session.game);
            m_loaded_run = control.run;
            m_problem.clear();
        } catch (const std::exception& error) {
            m_local = nullptr;
            m_owners.clear();
            m_classes.reset();
            m_game.reset();
            m_problem = error.what();
            m_searched = attempt;
        }
    }
};

} // namespace bricks::tet
