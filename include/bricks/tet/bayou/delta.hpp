#pragma once

#include "bricks/tet/bayou/codec.hpp"

#include <type_traits>

namespace bricks::tet::bayou {

struct DeltaTiming {
    std::uint32_t minimum_ms = 1000;
    std::uint32_t heartbeat_ms = 30'000;
    std::uint32_t jitter_ms = 250;
};

/**
 * Bounded, serialized anti-entropy for the existing radio transport. The
 * caller supplies the compiled roster index for each connected peer and the
 * packet scratch. Accepted records remain in the durable store; the scheduler
 * keeps counters only, including across duplicate and reordered datagrams.
 */
template <std::size_t Members, std::size_t PayloadBytes, std::size_t PeerSlots = 4> class DeltaScheduler {
    static_assert(PeerSlots > 0 && PeerSlots <= 8);
    using Codec = PacketCodec<Members, PayloadBytes>;
    static constexpr Origin no_peer = 0xff;

    struct Peer {
        Origin origin = no_peer;
        std::uint8_t age = 0;
        Progress<Members> progress{};
        std::array<std::uint32_t, Members> streamed{}; ///< Last operation sent ahead of `progress`, per origin.
        std::uint32_t streamed_commit = 0;             ///< Next commit position to send ahead of `progress`.
        std::size_t next_operation = 0;
        std::size_t next_seal = 0;
        std::size_t next_kind = 0;
        std::optional<std::uint32_t> progress_at;
        bool ack_pending = false;
        bool last_was_progress = false;
    };

  public:
    static constexpr auto max_packet_bytes = Codec::max_packet_bytes;
    using StableResolver = typename Codec::StableResolver;

    struct Datagram {
        Origin peer;
        std::size_t bytes;
    };

    DeltaScheduler(std::uint32_t epoch, Origin local, DeltaTiming timing = {}, StableResolver resolver = nullptr)
        : m_codec(epoch, resolver), m_timing(timing), m_local(local),
          m_random(0x9e37'79b9u ^ epoch ^ (std::uint32_t{local} + 1u) * 0x85eb'ca6bu) {}

    bool valid() const {
        return m_local < Members && m_timing.minimum_ms != 0 && m_timing.heartbeat_ms >= m_timing.minimum_ms &&
               m_timing.jitter_ms <= std::numeric_limits<std::uint32_t>::max() - m_timing.minimum_ms;
    }

    /**
     * @brief Sends operations ahead of the peer's acknowledgments while on.
     *
     * Off, the next operation or commit offered is always the first one the peer has not acknowledged, so an
     * unanswered peer hears the same record again (stop and wait). On, each send moves an optimistic cursor to the
     * next record, and it goes back to the first unacknowledged one after the last (go back N). Used while the peer
     * is out of reach and another resident may carry the stream: see tet/docs/relays.md.
     */
    void optimistic(bool on) {
        m_optimistic = on;
    }

    /**
     * @brief Leaves this origin's own operations to the resident's uplink (tet/docs/radio.md#uplink): never offers
     * them.
     *
     * Seals, commits, the peer's operations and progress still go through the scheduler.
     */
    void uplinked(bool on) {
        m_uplinked = on;
    }

    /// The highest operation of `origin` the peer `peer` has acknowledged in its progress.
    std::uint32_t peer_received(Origin peer, Origin origin) const {
        for (const auto& slot : m_peers) {
            if (slot.origin == peer && origin < Members)
                return slot.progress.received[origin];
        }

        return 0;
    }

    /// Encodes operation `id` from `store`; nothing if it is not held or does not fit.
    template <class Store>
    std::optional<std::size_t> encode_operation(const Store& store, OperationId id, std::span<std::uint8_t> output) const {
        const auto* record = store.operation(id);
        return record ? m_codec.encode(*record, output) : std::nullopt;
    }

    /// Admits one encoded operation of `peer` into `store`, as the uplink delivers it; nothing if it is not one. The
    /// peer holds what it sent, which counts as its progress.
    template <class Store>
    auto deliver(Store& store, Origin peer, std::uint32_t now, std::span<const std::uint8_t> bytes)
        -> std::optional<decltype(store.receive(std::declval<const typename Codec::Record&>(), now))> {
        if (!known(peer) || now < m_last_time)
            return std::nullopt;

        const auto packet = m_codec.decode(bytes);
        const auto* record = packet ? std::get_if<typename Codec::Record>(&*packet) : nullptr;

        if (!record || record->id.origin != peer)
            return std::nullopt;

        m_last_time = now;
        const auto result = store.receive(*record, now);

        // The peer made the operation, so it holds it: its commit may go back without waiting for the peer's progress.
        if (result == decltype(result)::Applied || result == decltype(result)::Duplicate) {
            auto& received = remember(peer).progress.received[peer];
            received = std::max(received, record->id.sequence);
        }

        return result;
    }

    /** Feed existing link discovery into the bounded peer table. */
    bool observe(Origin peer) {
        if (!known(peer))
            return false;

        remember(peer);
        return true;
    }

    template <class Store>
    bool receive(Store& store, Origin peer, std::uint32_t now, std::span<const std::uint8_t> bytes) {
        if (!known(peer) || now < m_last_time)
            return false;

        const auto packet = m_codec.decode(bytes);
        if (!packet)
            return false;

        m_last_time = now;

        if (const auto* progress = std::get_if<Progress<Members>>(&*packet)) {
            auto& current = remember(peer).progress;
            current.committed = std::max(current.committed, progress->committed);
            for (std::size_t i = 0; i < Members; ++i) {
                current.received[i] = std::max(current.received[i], progress->received[i]);
                current.sealed[i] = std::max(current.sealed[i], progress->sealed[i]);
            }

            return true;
        }

        const bool admitted = std::visit(
            [&](const auto& value) {
                if constexpr (std::is_same_v<std::decay_t<decltype(value)>, Progress<Members>>) {
                    return false;
                } else {
                    // Capacity refusals and temporarily unusable prefix hints do
                    // not schedule an acknowledgment.
                    auto result = store.receive(value, now);
                    if (result == decltype(result)::Applied || result == decltype(result)::Duplicate)
                        return true;

                    // An evicted position is below the durable compacted frontier.
                    // Advertise that frontier, without claiming payload equality
                    // for a historical record no longer held by this device.
                    if constexpr (requires { decltype(result)::Obsolete; })
                        return result == decltype(result)::Obsolete;

                    return false;
                }
            },
            *packet);
        if (admitted)
            remember(peer).ack_pending = true;

        return admitted;
    }

    template <class Store>
    std::optional<Datagram> poll(const Store& store, std::uint32_t now, std::span<std::uint8_t> output) {
        if (!valid() || now < m_last_time)
            return std::nullopt;

        m_last_time = now;
        if (m_last_send && now - *m_last_send < m_send_interval)
            return std::nullopt;

        const auto local = store.progress();
        for (std::size_t offset = 0; offset < PeerSlots; ++offset) {
            const auto index = (m_next_peer + offset) % PeerSlots;
            auto& peer = m_peers[index];
            if (peer.origin == no_peer)
                continue;

            const auto size = send(store, peer, local, now, output);
            if (!size)
                continue;

            m_next_peer = (index + 1) % PeerSlots;
            m_last_send = now;
            m_send_interval = m_timing.minimum_ms + jitter();
            return Datagram{peer.origin, *size};
        }

        return std::nullopt;
    }

  private:
    Codec m_codec;
    DeltaTiming m_timing;
    Origin m_local;
    std::uint32_t m_random;
    std::uint32_t m_last_time = 0;
    std::optional<std::uint32_t> m_last_send;
    std::uint32_t m_send_interval = 0;
    std::size_t m_next_peer = 0;
    std::array<Peer, PeerSlots> m_peers{};
    bool m_optimistic = false;
    bool m_uplinked = false;

    bool known(Origin peer) const {
        return valid() && peer < Members && peer != m_local;
    }

    Peer& remember(Origin origin) {
        Peer* slot = nullptr;
        for (auto& peer : m_peers) {
            if (peer.origin == origin) {
                slot = &peer;
                break;
            }

            if (!slot || peer.origin == no_peer || (slot->origin != no_peer && peer.age > slot->age))
                slot = &peer;
        }

        const unsigned prior_age = slot->origin == no_peer ? PeerSlots : slot->age;
        for (auto& peer : m_peers)
            if (&peer != slot && peer.origin != no_peer && peer.age < prior_age)
                ++peer.age;

        if (slot->origin != origin) {
            *slot = Peer{};
            slot->origin = origin;
        }

        slot->age = 0;
        return *slot;
    }

    std::uint32_t jitter() {
        if (m_timing.jitter_ms == 0)
            return 0;

        if (m_random == 0)
            m_random = 1;

        m_random ^= m_random << 13;
        m_random ^= m_random >> 17;
        m_random ^= m_random << 5;
        return m_random % (m_timing.jitter_ms + 1);
    }

    template <class Store>
    std::optional<std::size_t> send(const Store& store, Peer& peer, const Progress<Members>& local, std::uint32_t now,
                                    std::span<std::uint8_t> output) const {
        const bool progress_due =
            peer.ack_pending || !peer.progress_at || now - *peer.progress_at >= m_timing.heartbeat_ms;
        if (progress_due && !peer.last_was_progress)
            if (const auto sent = send_progress(peer, local, now, output))
                return sent;

        for (std::size_t offset = 0; offset < 3; ++offset) {
            const auto kind = (peer.next_kind + offset) % 3;
            std::optional<std::size_t> sent;
            switch (kind) {
            case 0:
                sent = send_operation(store, peer, local, output);
                break;
            case 1:
                sent = send_seal(store, peer, local, output);
                break;
            case 2:
                sent = send_commit(store, peer, local, output);
                break;
            }

            if (sent) {
                peer.next_kind = (kind + 1) % 3;
                peer.last_was_progress = false;
                return sent;
            }
        }

        return progress_due ? send_progress(peer, local, now, output) : std::nullopt;
    }

    std::optional<std::size_t> send_progress(Peer& peer, const Progress<Members>& local, std::uint32_t now,
                                             std::span<std::uint8_t> output) const {
        const auto sent = m_codec.encode(local, output);
        if (sent) {
            peer.progress_at = now;
            peer.ack_pending = false;
            peer.last_was_progress = true;
        }

        return sent;
    }

    template <class Store>
    std::optional<std::size_t> send_operation(const Store& store, Peer& peer, const Progress<Members>& local,
                                              std::span<std::uint8_t> output) const {
        for (std::size_t offset = 0; offset < Members; ++offset) {
            const auto origin = (peer.next_operation + offset) % Members;
            if (peer.progress.received[origin] >= local.received[origin] || (m_uplinked && origin == m_local))
                continue;

            const auto acknowledged = peer.progress.received[origin];
            auto& streamed = peer.streamed[origin];

            if (streamed < acknowledged || streamed >= local.received[origin])
                streamed = acknowledged;

            const auto sequence = (m_optimistic ? streamed : acknowledged) + 1;
            const auto* record = store.operation({static_cast<Origin>(origin), sequence});
            if (!record)
                continue;

            const auto sent = m_codec.encode(*record, output);
            if (!sent)
                continue;

            if (m_optimistic)
                streamed = sequence;

            peer.next_operation = (origin + 1) % Members;
            return sent;
        }

        return std::nullopt;
    }

    template <class Store>
    std::optional<std::size_t> send_seal(const Store& store, Peer& peer, const Progress<Members>& local,
                                         std::span<std::uint8_t> output) const {
        for (std::size_t offset = 0; offset < Members; ++offset) {
            const auto origin = (peer.next_seal + offset) % Members;
            if (peer.progress.sealed[origin] >= local.sealed[origin])
                continue;

            const auto seal = store.latest_seal(static_cast<Origin>(origin));
            if (!seal)
                continue;

            const auto sent = m_codec.encode(*seal, output);
            if (!sent)
                continue;

            peer.next_seal = (origin + 1) % Members;
            return sent;
        }

        return std::nullopt;
    }

    template <class Store>
    std::optional<std::size_t> send_commit(const Store& store, Peer& peer, const Progress<Members>& local,
                                           std::span<std::uint8_t> output) const {
        if (peer.progress.committed >= local.committed)
            return std::nullopt;

        auto& streamed = peer.streamed_commit;

        if (streamed < peer.progress.committed || streamed >= local.committed)
            streamed = peer.progress.committed;

        const auto position = m_optimistic ? streamed : peer.progress.committed;
        const auto commit = store.committed(position);
        if (!commit || commit->id.origin >= Members || commit->id.sequence > peer.progress.received[commit->id.origin])
            return std::nullopt;

        const auto sent = m_codec.encode(*commit, output);

        if (sent && m_optimistic)
            streamed = position + 1;

        return sent;
    }
};

} // namespace bricks::tet::bayou
