#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/radio/frames.hpp"
#include "bricks/tet/radio/publication_traffic.hpp"
#include "bricks/tet/radio/traffic_class.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief Routes a resident's radio traffic for its owner histories and shares one send budget between them.
 *
 * Holds the owner histories of the loaded session, checks the addressing and physical sender of history datagrams, and
 * sends at most one packet per interval. Owner histories are the first sources; further traffic classes (relays,
 * publications, later interactions) attach as `TrafficClass` and share the same budget and packet
 * buffer. When both have something, histories and traffic classes take turns, so traffic for others never takes more
 * than every other packet from this resident's histories. See docs/full-root.md and docs/radio.md.
 */
class HistoryRouter {
  public:
    /// One owner history of the loaded session.
    struct Owner {
        std::uint64_t mac; ///< The owner's resident.
        std::uint32_t id;  ///< Logical owner identity; the root is 1.
        std::uint32_t class_id;
        std::unique_ptr<OwnerSession> history;
    };

    /**
     * @brief A history datagram a resident carries for another: one tag byte, then the original datagram.
     *
     * `Up` goes from an owner toward the root, `Down` from the root toward an owner. The inner datagram keeps its
     * owner/class address; the original sender is implied by the direction. See docs/radio.md.
     */
    enum class Carried : std::uint8_t { Up = 0xb9, Down = 0xba };
    static constexpr std::size_t carried_header_bytes = 1;
    static_assert(SessionLink::max_packet_bytes + carried_header_bytes <= link_datagram_bytes,
                  "a carried history datagram must fit one datagram");

    static constexpr std::size_t max_traffic = 4;

    /// A history streams ahead of acknowledgments once its peer's resident (the root, or on the root the owner's
    /// resident) has not been heard for this long.
    static constexpr std::uint64_t peer_silence_ms = 5000;

    std::function<void(const std::vector<std::uint8_t>&)> send;
    std::function<void(const std::vector<std::uint8_t>&)> send_nearby;

    /// Root: after each uplink frame of a resident, named by its MAC, the operations its history now holds in order,
    /// and whether the frame repeated any it held already (its ack was lost). See docs/radio.md.
    std::function<void(DeviceId mac, std::uint32_t holds, bool duplicate)> on_uplink;

    /**
     * @param mac This resident.
     * @param is_root Whether this resident is the root, which talks to every owner; other residents talk to the root.
     * @param interval_ms Shortest time between two sends, in local milliseconds.
     */
    HistoryRouter(std::uint64_t mac, bool is_root, std::uint32_t interval_ms = 1000)
        : m_mac(mac), m_is_root(is_root), m_interval_ms(interval_ms) {}

    /**
     * @brief Starts a session's routing. Histories are linked when a full root commits them; in a partial-root session each
     * owner commits its own history, so history datagrams are neither sent nor accepted.
     */
    void open(std::uint64_t root, bool linked, std::uint32_t session = 0) {
        clear();
        m_root = root;
        m_linked = linked;
        m_session = session;
        m_open = true;
    }

    /// Destroys every history; call before the class code they borrow is released.
    void clear() {
        m_owners.clear();
        m_peer_heard.clear();
        m_linked = false;
        m_open = false;
        m_root_heard.reset();
    }

    OwnerSession& add(Owner owner) {
        if (!owner.history)
            throw std::runtime_error("owner-history provider returned no history");

        m_owners.push_back(std::move(owner));
        m_peer_heard.emplace_back();
        return *m_owners.back().history;
    }

    /// Adds a traffic class for the router's lifetime.
    void attach(TrafficClass& traffic) {
        if (m_traffic_count == max_traffic)
            throw std::runtime_error("history router traffic classes exhausted");

        m_traffic[m_traffic_count++] = &traffic;
    }

    /**
     * @brief Delivers a frame from its original sender. `now` is session time, called only when a history takes the
     * frame, as reading it can throw.
     *
     * A history datagram addressed to one of this resident's linked histories is consumed, and dropped unless it comes
     * from the expected sender; a carried datagram for one of them is consumed as if it came from that sender. Every
     * other frame is offered to the traffic classes, in order.
     * @return Whether the frame was consumed.
     */
    template <class Now>
    bool receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms, Now&& now) {
        heard(sender, local_ms);

        if (m_is_root && m_linked && route_uplink(bytes, now))
            return true;

        if (const auto frame = LinkEnvelope<>::decode(bytes);
            frame && m_linked && route(sender, frame->address, bytes, now))
            return true;

        if (m_linked && route_carried(bytes, now))
            return true;

        for (std::size_t i = 0; i < m_traffic_count; ++i) {
            if (m_traffic[i]->receive(sender, bytes, local_ms))
                return true;
        }

        return false;
    }

    /// Notes the sender of a frame, also of one that went elsewhere (session control, cache), so this resident and its
    /// traffic classes learn who is in reach.
    void heard(std::uint64_t sender, std::uint64_t local_ms) {
        if (!m_open)
            return;

        if (!m_is_root && sender == m_root)
            m_root_heard = local_ms;

        for (std::size_t i = 0; i < m_owners.size() && m_is_root; ++i) {
            if (m_owners[i].mac == sender)
                m_peer_heard[i] = local_ms;
        }

        for (std::size_t i = 0; i < m_traffic_count; ++i)
            m_traffic[i]->heard(sender, local_ms);
    }

    /**
     * @brief Sends the next packet any source has, if the budget allows. `now` is session time, read only when a
     * history is polled.
     */
    template <class Now> void poll(std::uint64_t local_ms, Now&& now) {
        const auto sent = transmit(local_ms, m_packet, now);
        if (!sent)
            return;

        const auto& out = sent->nearby ? send_nearby : send;

        if (out)
            out(std::vector<std::uint8_t>(m_packet.begin(), m_packet.begin() + sent->bytes));
    }

    /**
     * @brief Writes the next packet any source has into `output`, if the budget allows; the resident's `Airtime` sends
     * it. `now` is session time, read only when a history is polled.
     */
    template <class Now>
    std::optional<Airtime::Frame> transmit(std::uint64_t local_ms, std::span<std::uint8_t> output, Now&& now) {
        const auto histories = m_linked ? m_owners.size() : 0;

        if (!(histories + m_traffic_count) || local_ms < m_next_send)
            return std::nullopt;

        // Histories and traffic classes alternate; each group keeps its own round-robin order.
        for (const bool history_turn : {m_history_turn, !m_history_turn}) {
            const auto sent =
                history_turn ? poll_histories(histories, local_ms, output, now) : poll_traffic(local_ms, output);

            if (!sent)
                continue;

            m_history_turn = !history_turn;
            m_next_send = local_ms + m_interval_ms;
            return sent;
        }

        return std::nullopt;
    }

    /// On a resident: whether the root has not been heard for `peer_silence_ms`, so what goes to it streams for
    /// relaying residents.
    bool root_silent(std::uint64_t local_ms) const {
        return !m_root_heard || local_ms - *m_root_heard > peer_silence_ms;
    }

    /// The history this resident may write for `owner`: the root writes to any owner, a resident only to its own.
    OwnerSession* writable(std::uint32_t owner) {
        for (auto& entry : m_owners) {
            if (entry.id == owner && (m_is_root || entry.mac == m_mac))
                return entry.history.get();
        }

        return nullptr;
    }

    const OwnerSession* find(std::uint32_t owner) const {
        const auto* found = entry(owner);
        return found ? found->history.get() : nullptr;
    }

    const Owner* entry(std::uint32_t owner) const {
        for (const auto& entry : m_owners) {
            if (entry.id == owner)
                return &entry;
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
    std::uint32_t m_session = 0;
    bool m_linked = false;
    bool m_open = false;
    std::optional<std::uint64_t> m_root_heard; ///< Local time a frame the root sent itself last arrived.
    std::vector<Owner> m_owners;
    std::vector<std::optional<std::uint64_t>> m_peer_heard; ///< On the root: when each owner's resident was last heard.
    std::array<TrafficClass*, max_traffic> m_traffic{};
    std::size_t m_traffic_count = 0;
    std::size_t m_next_history = 0; ///< History asked first at its group's next turn.
    std::size_t m_next_traffic = 0; ///< Traffic class asked first at its group's next turn.
    bool m_history_turn = true;     ///< Whether the histories are asked first at the next send.
    std::uint64_t m_next_send = 0;
    std::array<std::uint8_t, link_datagram_bytes> m_packet{};

    /// The root hears each owner from the owner's resident; a resident hears its history only from the bound root. A
    /// carried datagram comes from a relaying resident and is taken as from the expected sender (see
    /// docs/radio.md). Returns whether the address is one of this resident's histories.
    template <class Now>
    bool route(std::uint64_t sender, LinkAddress address, std::span<const std::uint8_t> bytes, Now&& now,
               bool carried = false) {
        for (auto& owner : m_owners) {
            if (owner.id != address.owner || owner.class_id != address.class_id)
                continue;

            if (!carried && sender != (m_is_root ? owner.mac : m_root))
                return true;

            owner.history->receive(m_is_root ? owner.id : 1, now(), bytes);
            return true;
        }

        return false;
    }

    /**
     * Root: an uplink frame names its resident by MAC, which maps to the history of that resident's owner number, so it
     * is taken from any sender, like a carried datagram. Its events are admitted in sequence order; the first beyond
     * what the history holds plus one, or one it refuses, ends the frame.
     */
    template <class Now> bool route_uplink(std::span<const std::uint8_t> bytes, Now&& now) {
        if (bytes.empty() || bytes[0] != UplinkFrame::tag)
            return false;

        const auto frame = UplinkFrame::read(bytes);

        if (!frame || frame->session != m_session)
            return true;

        // A device the root admitted again, with another class, plays its newest history.
        for (auto& owner : std::views::reverse(m_owners)) {
            if (owner.mac != frame->owner)
                continue;

            auto& history = *owner.history;
            bool duplicate = false;

            for (std::size_t i = 0; i < frame->count; ++i) {
                const auto sequence = frame->first + static_cast<std::uint32_t>(i);
                const auto holds = history.holds();

                if (sequence <= holds) {
                    duplicate = true;
                    continue;
                }

                if (sequence > holds + 1)
                    break;

                const auto result = history.deliver(now(), frame->events[i]);

                if (!result || (*result != Result::Applied && *result != Result::Duplicate))
                    break;
            }

            if (on_uplink)
                on_uplink(owner.mac, history.holds(), duplicate);

            break;
        }

        return true;
    }

    /// The root takes datagrams carried up, a resident those carried down, when addressed to one of its histories.
    template <class Now> bool route_carried(std::span<const std::uint8_t> bytes, Now&& now) {
        const auto expected = static_cast<std::uint8_t>(m_is_root ? Carried::Up : Carried::Down);

        if (bytes.empty() || bytes[0] != expected)
            return false;

        const auto inner = bytes.subspan(carried_header_bytes);
        const auto frame = LinkEnvelope<>::decode(inner);
        return frame && route(0, frame->address, inner, now, true);
    }

    /// A history whose peer is out of reach streams ahead of acknowledgments, for relaying residents to carry.
    template <class Now>
    std::optional<Airtime::Frame> poll_histories(std::size_t histories, std::uint64_t local_ms,
                                                 std::span<std::uint8_t> output, Now&& now) {
        if (!histories)
            return std::nullopt;

        const auto time = now();

        for (std::size_t offset = 0; offset < histories; ++offset) {
            const auto index = (m_next_history + offset) % histories;
            const auto& heard = m_is_root ? m_peer_heard[index] : m_root_heard;
            auto& history = *m_owners[index].history;
            history.stream(!heard || local_ms - *heard > peer_silence_ms);

            if (const auto packet = history.poll(time, output)) {
                m_next_history = (index + 1) % histories;
                return Airtime::Frame{.bytes = packet->bytes, .nearby = false};
            }
        }

        return std::nullopt;
    }

    std::optional<Airtime::Frame> poll_traffic(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        for (std::size_t offset = 0; offset < m_traffic_count; ++offset) {
            const auto index = (m_next_traffic + offset) % m_traffic_count;

            if (const auto bytes = m_traffic[index]->poll(local_ms, output)) {
                m_next_traffic = (index + 1) % m_traffic_count;
                return Airtime::Frame{.bytes = *bytes, .nearby = m_traffic[index]->nearby()};
            }
        }

        return std::nullopt;
    }
};

/// A history's values as its publications read them: its view, its stable ledger and its revisions.
class HistoryValues final : public PublicationTraffic::Values {
  public:
    explicit HistoryValues(const OwnerSession& history) : m_history(history) {}

    bool current() const override {
        return m_history.replica().current();
    }

    std::uint32_t revision() const override {
        return m_history.replica().publication_revision();
    }

    std::uint32_t committed() const override {
        return m_history.replica().committed_count();
    }

    std::uint64_t value(const PublicationTraffic::Field& field) const override {
        const auto& replica = m_history.replica();

        if (!field.target)
            return load_value(replica.view(), field.place);

        if (field.kind != PublicationTraffic::Kind::Environment)
            return replica.stable_value(field.index).value_or(0);

        // A component excludes the start value and other histories; it sums both writers of this history.
        std::uint64_t sum = 0;

        for (Origin origin = 0; origin < 2; ++origin)
            sum += replica.stable_component(field.index, origin).value_or(0);

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

  private:
    const OwnerSession& m_history;
};

} // namespace bricks::tet::bayou
