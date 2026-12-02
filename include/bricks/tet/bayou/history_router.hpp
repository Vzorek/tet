#pragma once

#include "bricks/tet/bayou/session.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief Routes a board's radio traffic for its owner histories and shares one send budget between them.
 *
 * Holds the owner histories of the loaded run, checks the addressing and physical sender of history datagrams, and
 * sends at most one packet per interval, taking traffic sources in round-robin order. Owner histories are the first
 * sources; further traffic classes (carried relay frames, publications, interactions) attach as `Traffic` and share
 * the same budget and packet buffer. See tet/docs/owner-replication.md.
 */
class HistoryRouter {
  public:
    /// One owner history of the loaded run.
    struct Owner {
        std::uint64_t mac; ///< The owner's board.
        std::uint32_t id;  ///< Logical owner identity; the root is 1.
        std::uint32_t class_id;
        std::unique_ptr<OwnerSession> history;
    };

    /// A traffic class that shares the send budget with owner histories.
    class Traffic {
      public:
        virtual ~Traffic() = default;

        /// Offered every frame that is not a routed history datagram. Returns whether it was consumed.
        virtual bool receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, TimePoint now) = 0;

        /// Writes at most one frame into `output` and returns its size, or nothing to give up the turn.
        virtual std::optional<std::size_t> poll(TimePoint now, std::span<std::uint8_t> output) = 0;
    };

    static constexpr std::size_t max_traffic = 4;

    std::function<void(const std::vector<std::uint8_t>&)> send;

    /**
     * @param mac This board.
     * @param is_root Whether this board is the root, which talks to every owner; other boards talk to the root.
     * @param interval_ms Shortest time between two sends, in local milliseconds.
     */
    HistoryRouter(std::uint64_t mac, bool is_root, std::uint32_t interval_ms = 1000)
        : m_mac(mac), m_is_root(is_root), m_interval_ms(interval_ms) {}

    /**
     * @brief Starts a run's routing. Histories are linked when a full root commits them; in a mini-root session each
     * owner commits its own history, so history datagrams are neither sent nor accepted.
     */
    void open(std::uint64_t root, bool linked) {
        clear();
        m_root = root;
        m_linked = linked;
    }

    /// Destroys every history; call before the class code they borrow is released.
    void clear() {
        m_owners.clear();
        m_linked = false;
    }

    OwnerSession& add(Owner owner) {
        if (!owner.history)
            throw std::runtime_error("owner-history provider returned no history");

        m_owners.push_back(std::move(owner));
        return *m_owners.back().history;
    }

    /// Adds a traffic class for the router's lifetime.
    void attach(Traffic& traffic) {
        if (m_traffic_count == max_traffic)
            throw std::runtime_error("history router traffic classes exhausted");

        m_traffic[m_traffic_count++] = &traffic;
    }

    /**
     * @brief Delivers a frame from its original sender. `now` is called only when a history or traffic class takes
     * the frame, as reading session time can throw.
     *
     * A history datagram addressed to one of this board's linked histories is consumed, and dropped unless it comes
     * from the expected sender. Every other frame is offered to the traffic classes, in order.
     * @return Whether the frame was consumed.
     */
    template <class Now> bool receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, Now&& now) {
        if (const auto frame = LinkEnvelope<>::decode(bytes);
            frame && m_linked && route(sender, frame->address, bytes, now))
            return true;

        for (std::size_t i = 0; i < m_traffic_count; ++i) {
            if (m_traffic[i]->receive(sender, bytes, now()))
                return true;
        }

        return false;
    }

    /**
     * @brief Sends the next packet any source has, if the budget allows. `now` is session time, read only when a
     * source is polled.
     */
    template <class Now> void poll(std::uint64_t local_ms, Now&& now) {
        const auto sources = (m_linked ? m_owners.size() : 0) + m_traffic_count;

        if (!sources || local_ms < m_next_send)
            return;

        const auto time = now();

        for (std::size_t offset = 0; offset < sources; ++offset) {
            const auto index = (m_next + offset) % sources;
            const auto bytes = poll_source(index, time);

            if (!bytes)
                continue;

            m_next = (index + 1) % sources;
            m_next_send = local_ms + m_interval_ms;

            if (send)
                send(std::vector<std::uint8_t>(m_packet.begin(), m_packet.begin() + *bytes));

            return;
        }
    }

    /// The history this board may write for `owner`: the root writes to any owner, a board only to its own.
    OwnerSession* writable(std::uint32_t owner) {
        for (auto& entry : m_owners) {
            if (entry.id == owner && (m_is_root || entry.mac == m_mac))
                return entry.history.get();
        }

        return nullptr;
    }

    const OwnerSession* find(std::uint32_t owner) const {
        for (const auto& entry : m_owners) {
            if (entry.id == owner)
                return entry.history.get();
        }

        return nullptr;
    }

    /// Checkpoints every history; true when all were accepted.
    bool checkpoint() {
        bool accepted = true;

        for (auto& entry : m_owners)
            accepted = entry.history->checkpoint() == WriteResult::Accepted && accepted;

        return accepted;
    }

  private:
    std::uint64_t m_mac;
    bool m_is_root;
    std::uint32_t m_interval_ms;
    std::uint64_t m_root = 0;
    bool m_linked = false;
    std::vector<Owner> m_owners;
    std::array<Traffic*, max_traffic> m_traffic{};
    std::size_t m_traffic_count = 0;
    std::size_t m_next = 0; ///< Source polled first at the next send.
    std::uint64_t m_next_send = 0;
    std::array<std::uint8_t, link_datagram_bytes> m_packet{};

    /// The root hears each owner from the owner's board; a board hears its history only from the bound root. Returns
    /// whether the address is one of this board's histories.
    template <class Now>
    bool route(std::uint64_t sender, LinkAddress address, std::span<const std::uint8_t> bytes, Now&& now) {
        for (auto& owner : m_owners) {
            if (owner.id != address.owner || owner.class_id != address.class_id)
                continue;

            if (sender != (m_is_root ? owner.mac : m_root))
                return true;

            owner.history->receive(m_is_root ? owner.id : 1, now(), bytes);
            return true;
        }

        return false;
    }

    /// Histories come first, then traffic classes.
    std::optional<std::size_t> poll_source(std::size_t index, TimePoint now) {
        const auto histories = m_linked ? m_owners.size() : 0;

        if (index >= histories)
            return m_traffic[index - histories]->poll(now, m_packet);

        if (const auto packet = m_owners[index].history->poll(now, m_packet))
            return packet->bytes;

        return std::nullopt;
    }
};

} // namespace bricks::tet::bayou
