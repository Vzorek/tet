#pragma once

#include "bricks/tet/device.hpp"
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
         std::function<std::uint64_t()> random, RootType root_capability = RootType::Mini)
        : m_mac(mac), m_is_root(is_root), m_root_capability(root_capability), m_hardware(std::move(hardware)),
          m_random(std::move(random)), m_library(storage.first_library, storage.second_library),
          m_replicator(m_library, mac, m_hardware, limit, is_root, m_random),
          m_device(
              storage.control, storage.journal, mac, limit, is_root, m_random,
              [this](std::uint64_t session) { return find_loadout(session); },
              [this](std::uint64_t session) { authorize_root_session(session); }) {
        m_device.send = [this](const std::vector<std::uint8_t>& bytes) {
            if (send)
                send(bytes);
        };
        m_device.send_nearby = m_replicator.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            if (send_nearby)
                send_nearby(bytes);
        };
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

        const auto id =
            m_library.put(encode(Session{.nonce = m_random(), .game = *game, .setup = setup_id, .root = m_mac}));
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

        m_device.load_session(id, m_random(), local_ms);
        follow_register();
    }

    void start(std::uint64_t local_ms) {
        m_device.start(local_ms);
    }

    void pause(std::uint64_t local_ms) {
        m_device.pause(local_ms);
    }

    bool input(const std::string& hardware_event, std::uint64_t local_ms) {
        return m_device.input(hardware_event, local_ms);
    }

    void receive(std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        if (!bytes.empty() && Replicator::handles(bytes[0]))
            m_replicator.receive(bytes, local_ms);
        else
            m_device.receive(bytes, local_ms);
    }

    void poll(std::uint64_t local_ms) {
        follow_register();
        m_replicator.poll(local_ms);
        m_device.poll(local_ms);
    }

    /**
     * @brief Current hardware output, or nothing if no session runs here.
     */
    std::optional<std::string> render() {
        return m_device.render();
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

    std::optional<Device::Loadout> find_loadout(std::uint64_t session_id) {
        const std::pair state{session_id, m_library._version};

        if (m_searched == state)
            return std::nullopt;

        std::optional<Device::Loadout> out;
        m_problem.clear();

        try {
            out = read_loadout(session_id);
        } catch (const std::exception& error) {
            m_problem = error.what();
        }

        if (!out)
            m_searched = state;

        return out;
    }

    Device::Loadout relay(const Session& session, std::string problem) {
        m_problem = std::move(problem);
        Device::Loadout out{};
        out.definition = session.game;
        out.is_relay = true;
        return out;
    }

    /// @throws std::runtime_error If an object is missing.
    Device::Loadout read_loadout(std::uint64_t session_id) {
        const auto session = decode_session(m_library.read(session_id));
        if (m_is_root && session.root == m_mac)
            authorize_root_session(session_id);

        const auto setup = decode_setup(m_library.read(session.setup));
        const auto* entry = setup.find(m_mac);

        // The setup of a session never changes, so a board without a part can relay without the game.
        if (!entry)
            return relay(session, "unassigned");

        const auto game = decode_package(m_library.read(session.game));

        if (const auto problem = entry_problem(game, *entry, m_hardware))
            return relay(session, *problem);

        m_library.touch(session.game);

        return {.definition = session.game,
                .class_name = entry->class_name,
                .choices = choices_json(*entry),
                .code = game.bundle(entry->class_name, m_hardware).code,
                .paused_events = game.paused_events};
    }
};

} // namespace bricks::tet
