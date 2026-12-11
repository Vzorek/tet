#pragma once

#include "bricks/tet/bayou/history_router.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief Fixed RAM ring of history datagrams a relaying resident carries, oldest first.
 *
 * Entries are variable-sized and packed in one byte array of `Bytes`; storing a new entry drops those worth least until
 * it fits. Identical datagrams travelling the same way are stored once. Nothing is written to flash. See
 * tet/docs/relays.md for the size.
 */
template <std::size_t Bytes> class RelayRing {
  public:
    using Carried = HistoryRouter::Carried;

    /// What is known of one stored datagram.
    struct Entry {
        Carried direction;
        std::uint32_t owner;  ///< Owner id from the datagram's address.
        std::uint32_t hash;   ///< FNV-1a of the datagram, for deduplication.
        std::uint32_t stored; ///< Local time it was stored, modulo 2^32.
        std::uint32_t due;    ///< Local time it may next be sent, modulo 2^32.
        std::uint8_t sends;   ///< How often it was sent on, up to 127.
        bool delayed;         ///< Put off since its last send, as another resident sent the same.
        std::uint16_t bytes;  ///< Datagram size.
        std::size_t position; ///< Offset of its header in the ring, valid until the next change.
    };

    enum class Push : std::uint8_t { Stored, Duplicate, TooLarge };

    static constexpr std::size_t header_bytes = 20;
    static constexpr std::size_t max_datagram_bytes = link_datagram_bytes;

    static std::uint32_t hash(std::span<const std::uint8_t> bytes) {
        std::uint32_t value = 0x811c9dc5u;

        for (const auto byte : bytes)
            value = (value ^ byte) * 0x01000193u;

        return value;
    }

    /// Stores a datagram as the newest entry. While it does not fit, drops the entry of the smallest `worth(const
    /// Entry&)`, of equal ones the oldest.
    template <class Worth>
    Push push(Carried direction, std::uint32_t owner, std::span<const std::uint8_t> datagram, std::uint64_t local_ms,
              Worth&& worth) {
        if (datagram.empty() || datagram.size() > max_datagram_bytes || header_bytes + datagram.size() > Bytes)
            return Push::TooLarge;

        const auto digest = hash(datagram);
        bool duplicate = false;

        each([&](const Entry& entry) {
            duplicate = duplicate || (entry.direction == direction && entry.hash == digest &&
                                      entry.bytes == datagram.size() && entry.owner == owner);
        });

        if (duplicate)
            return Push::Duplicate;

        while (m_used + header_bytes + datagram.size() > Bytes) {
            std::optional<std::pair<std::uint64_t, std::size_t>> least;

            each([&](const Entry& entry) {
                const std::uint64_t value = worth(entry);

                if (!least || value < least->first)
                    least = {value, entry.position};
            });

            erase(least->second);
            ++_evicted;
        }

        write_header({.direction = direction,
                      .owner = owner,
                      .hash = digest,
                      .stored = static_cast<std::uint32_t>(local_ms),
                      .due = static_cast<std::uint32_t>(local_ms),
                      .sends = 0,
                      .delayed = false,
                      .bytes = static_cast<std::uint16_t>(datagram.size()),
                      .position = m_used});
        std::memcpy(m_bytes.data() + m_used + header_bytes, datagram.data(), datagram.size());
        m_used += header_bytes + datagram.size();
        ++m_count;
        return Push::Stored;
    }

    /// Calls `visit(const Entry&)` for every entry, oldest first.
    template <class Visit> void each(Visit&& visit) const {
        for (std::size_t position = 0; position < m_used;) {
            const auto entry = read_header(position);
            visit(entry);
            position += header_bytes + entry.bytes;
        }
    }

    /// Removes every entry for which `drop(const Entry&)` holds, keeping the order of the rest.
    template <class Drop> std::size_t erase_if(Drop&& drop) {
        std::size_t removed = 0;

        for (std::size_t position = 0; position < m_used;) {
            const auto entry = read_header(position);

            if (!drop(entry)) {
                position += header_bytes + entry.bytes;
                continue;
            }

            erase(position);
            ++removed;
        }

        return removed;
    }

    std::span<const std::uint8_t> datagram(const Entry& entry) const {
        return {m_bytes.data() + entry.position + header_bytes, entry.bytes};
    }

    /// Keeps `entry`'s `due`, `sends` and `delayed`.
    void update(const Entry& entry) {
        write_header(entry);
    }

    void remove(const Entry& entry) {
        erase(entry.position);
    }

    void clear() {
        m_used = 0;
        m_count = 0;
    }

    std::size_t size() const {
        return m_count;
    }

    std::size_t used_bytes() const {
        return m_used;
    }

    std::size_t _evicted = 0; ///< Entries dropped for room, for diagnostics and tests.

  private:
    std::array<std::uint8_t, Bytes> m_bytes{};
    std::size_t m_used = 0;
    std::size_t m_count = 0;

    // Header: direction, datagram size's low byte, sends with `delayed` as the top bit, size's high byte, owner, hash,
    // stored, due (little-endian u32 each).
    void write_header(const Entry& entry) {
        auto* out = m_bytes.data() + entry.position;
        out[0] = static_cast<std::uint8_t>(entry.direction);
        out[1] = static_cast<std::uint8_t>(entry.bytes);
        out[2] = static_cast<std::uint8_t>(entry.sends | (entry.delayed ? 0x80 : 0));
        out[3] = static_cast<std::uint8_t>(entry.bytes >> 8);
        write_u32(out + 4, entry.owner);
        write_u32(out + 8, entry.hash);
        write_u32(out + 12, entry.stored);
        write_u32(out + 16, entry.due);
    }

    Entry read_header(std::size_t position) const {
        const auto* in = m_bytes.data() + position;
        return {.direction = static_cast<Carried>(in[0]),
                .owner = read_u32(in + 4),
                .hash = read_u32(in + 8),
                .stored = read_u32(in + 12),
                .due = read_u32(in + 16),
                .sends = static_cast<std::uint8_t>(in[2] & 0x7f),
                .delayed = (in[2] & 0x80) != 0,
                .bytes = static_cast<std::uint16_t>(in[1] | in[3] << 8),
                .position = position};
    }

    void erase(std::size_t position) {
        const auto size = header_bytes + (m_bytes[position + 1] | m_bytes[position + 3] << 8);
        std::memmove(m_bytes.data() + position, m_bytes.data() + position + size, m_used - position - size);
        m_used -= size;
        --m_count;
    }

    static void write_u32(std::uint8_t* out, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            out[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }

    static std::uint32_t read_u32(const std::uint8_t* in) {
        std::uint32_t value = 0;

        for (unsigned i = 0; i < 4; ++i)
            value |= std::uint32_t{in[i]} << (8 * i);

        return value;
    }
};

/**
 * @brief Carries other owners' history datagrams and uplink frames between residents that do not hear each other at the same time.
 *
 * Open on every resident of a full-root session except the root: a traffic class of a `FullRun`'s `HistoryRouter`, or
 * part of a `PartialRun`. It stores an
 * owner's datagram or uplink frame it overhears while the root is out of its reach, and the root's datagram or ack
 * frame to an owner it carried for while that owner is out of reach, in a `RelayRing`; it sends each on when the
 * destination is in reach again, a history datagram wrapped as a carried frame, an uplink or ack frame unchanged, as
 * it names its owners itself. An uplink frame is kept, and sent again every few seconds, until an ack frame heard
 * covers it. See tet/docs/relays.md.
 */
class Relay final : public TrafficClass {
  public:
    using Carried = HistoryRouter::Carried;

    static constexpr std::size_t ring_bytes = 4096;
    static constexpr std::size_t max_clients = 16;

    struct Config {
        std::uint64_t reach_ms = 5000;      ///< A resident heard this recently is in reach.
        std::uint64_t max_age_ms = 600'000; ///< A stored datagram older than this is dropped.
        std::uint64_t client_ms = 600'000;  ///< Root datagrams are kept for an owner carried for this recently.
        std::uint8_t sends = 2;             ///< Times a history datagram or ack frame is sent on before it is dropped.
        std::uint64_t retry_ms = 4000;      ///< Time between two sends of an uplink frame, short enough for a brief visit.
        std::uint64_t resend_ms = 1000;     ///< Time between the sends of anything else.
        std::uint64_t put_off_ms = 2000;    ///< An uplink frame waits this long after another resident sent it.
    };

    Relay() {}
    explicit Relay(Config config) : m_config(config) {}

    /// One owner of the run and its resident.
    struct Member {
        std::uint32_t owner;
        std::uint64_t mac;
    };

    /**
     * Starts relaying for run `run`, whose root is `root`; uplink and ack frames of other runs are ignored. These name
     * residents by MAC, the ring keeps owners by their history's number, so the roster (`join`) maps one to the other;
     * an uplink frame is stored only from the resident it names: copies other residents send on are not stored again.
     */
    void open(std::uint64_t root, std::uint32_t run) {
        close();
        m_root = root;
        m_run = run;
        m_roster.clear();
        m_open = true;
    }

    /// A member of the run, also one that joins mid-run.
    void join(Member member) {
        m_roster.push_back(member);
    }

    void close() {
        m_open = false;
        m_root_heard.reset();
        m_clients = {};
        m_ring.clear();
    }

    /// Stores an overheard history datagram, uplink or ack frame of another resident while its destination is out of
    /// reach.
    bool receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t now) override {
        if (!m_open)
            return false;

        if (const auto uplink = UplinkFrame::read(bytes)) {
            const auto owner = owner_of(uplink->owner);

            // One without events is a sign of life, stale when carried.
            if (!owner || uplink->run != m_run || uplink->count == 0)
                return false;

            if (uplink->owner == sender)
                up(*owner, sender, bytes, now);
            else
                overheard(Carried::Up, *owner, bytes, now);

            return false;
        }

        if (const auto acks = AckFrame::read(bytes)) {
            if (acks->run != m_run)
                return false;

            for (const auto& entry : acks->entries()) {
                const auto owner = owner_of(entry.owner);

                if (owner)
                    acknowledged(*owner, entry.sequence);
            }

            for (const auto& entry : acks->entries()) {
                const auto owner = owner_of(entry.owner);

                if (!owner)
                    continue;

                if (sender != m_root)
                    overheard(Carried::Down, *owner, bytes, now);
                else if (down(*owner, bytes, now))
                    break;
            }

            return false;
        }

        const auto frame = LinkEnvelope<>::decode(bytes);

        if (!frame || bytes.size() + HistoryRouter::carried_header_bytes > link_datagram_bytes)
            return false;

        if (sender == m_root)
            down(frame->address.owner, bytes, now);
        else
            up(frame->address.owner, sender, bytes, now);

        return false;
    }

    void heard(std::uint64_t sender, std::uint64_t now) override {
        if (!m_open)
            return;

        if (sender == m_root) {
            m_root_heard = now;
            return;
        }

        for (auto& client : m_clients) {
            if (client.owner && client.mac == sender)
                client.heard = now;
        }
    }

    /// Sends on the oldest stored datagram that is due and whose destination is in reach, preferring those sent least
    /// often.
    std::optional<std::size_t> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!m_open)
            return std::nullopt;

        _expired += m_ring.erase_if([&](const auto& entry) { return age(entry, now) > m_config.max_age_ms; });

        std::optional<Ring::Entry> chosen;

        // The root admits an owner's events in order, so of its uplink frames sent as often the earliest goes first.
        m_ring.each([&](const Ring::Entry& entry) {
            if (!due(entry, now) || !reachable(entry, now))
                return;

            if (!chosen || entry.sends < chosen->sends || (entry.sends == chosen->sends && earlier(entry, *chosen)))
                chosen = entry;
        });

        if (!chosen)
            return std::nullopt;

        // History datagrams go wrapped, which tells the receiver who they are from; uplink and ack frames name it.
        const auto datagram = m_ring.datagram(*chosen);
        const auto header = is_history(datagram) ? HistoryRouter::carried_header_bytes : 0;
        const auto size = header + chosen->bytes;

        if (output.size() < size)
            return std::nullopt;

        if (header)
            output[0] = static_cast<std::uint8_t>(chosen->direction);

        std::copy(datagram.begin(), datagram.end(), output.begin() + header);
        chosen->delayed = false;
        spent(*chosen, now);
        ++(chosen->direction == Carried::Up ? _sent_up : _sent_down);
        return size;
    }

    std::size_t stored() const {
        return m_ring.size();
    }

    std::size_t used_bytes() const {
        return m_ring.used_bytes();
    }

    std::size_t evicted() const {
        return m_ring._evicted;
    }

    /// Counters for diagnostics and tests.
    std::size_t _stored_up = 0, _stored_down = 0, _sent_up = 0, _sent_down = 0, _expired = 0;
    std::size_t _acknowledged = 0; ///< Stored uplink frames dropped because the root acknowledged their events.
    std::size_t _delayed = 0;      ///< Sends put off or left out because another resident sent the same frame.

  private:
    using Ring = RelayRing<ring_bytes>;

    /// An owner this relay carries for.
    struct Client {
        std::uint32_t owner = 0; ///< Zero for a free slot.
        std::uint64_t mac = 0;
        std::uint64_t heard = 0;
        std::uint64_t carried = 0; ///< When this relay last stored a datagram of it.
    };

    Config m_config;
    std::uint64_t m_root = 0;
    std::uint32_t m_run = 0;
    std::vector<Member> m_roster;
    bool m_open = false;
    std::optional<std::uint64_t> m_root_heard;
    std::array<Client, max_clients> m_clients{};
    Ring m_ring;

    bool in_reach(std::optional<std::uint64_t> heard, std::uint64_t now) const {
        return heard && now - *heard <= m_config.reach_ms;
    }

    /// Stored times are kept modulo 2^32 ms (49 days), far longer than an entry lives.
    static std::uint64_t age(const Ring::Entry& entry, std::uint64_t now) {
        return static_cast<std::uint32_t>(static_cast<std::uint32_t>(now) - entry.stored);
    }

    static bool due(const Ring::Entry& entry, std::uint64_t now) {
        return static_cast<std::int32_t>(static_cast<std::uint32_t>(now) - entry.due) >= 0;
    }

    /// What an entry is worth keeping when the ring is full: the less the more recently its owner was heard, as an owner
    /// left behind needs carrying most; least if it was sent on already, but for an uplink frame, which may not have
    /// arrived.
    std::uint64_t worth(const Ring::Entry& entry, std::uint64_t now) const {
        if (entry.sends && !is_uplink(entry))
            return 0;

        const auto* client = find(entry.owner);
        return 1 + (client ? now - client->heard : age(entry, now));
    }

    bool reachable(const Ring::Entry& entry, std::uint64_t now) const {
        if (entry.direction == Carried::Up)
            return in_reach(m_root_heard, now);

        const auto* client = find(entry.owner);
        return client && in_reach(client->heard, now);
    }

    /// An owner's datagram or uplink frame toward the root, stored while the root is out of reach.
    void up(std::uint32_t owner, std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t now) {
        heard(sender, now);

        if (in_reach(m_root_heard, now))
            return;

        remember(owner, sender, now);
        store(Carried::Up, owner, bytes, now);
    }

    /// The root's datagram or ack frame for an owner this relay carried for, while the owner is out of reach.
    bool down(std::uint32_t owner, std::span<const std::uint8_t> bytes, std::uint64_t now) {
        const auto* client = find(owner);

        if (!client || now - client->carried > m_config.client_ms || in_reach(client->heard, now))
            return false;

        store(Carried::Down, owner, bytes, now);
        return true;
    }

    /// The root holds `owner`'s events up to `sequence`: stored uplink frames of nothing newer have arrived.
    void acknowledged(std::uint32_t owner, std::uint32_t sequence) {
        _acknowledged += m_ring.erase_if([&](const Ring::Entry& entry) {
            if (entry.direction != Carried::Up || entry.owner != owner)
                return false;

            const auto stored = UplinkFrame::read(m_ring.datagram(entry));
            return stored && stored->first + stored->count <= sequence + 1;
        });
    }

    /// Counts a send of `entry`. The last one drops it, but never an uplink frame: only the root's ack shows that one
    /// arrived.
    void spent(Ring::Entry entry, std::uint64_t now) {
        if (entry.sends + 1 >= m_config.sends && !is_uplink(entry)) {
            m_ring.remove(entry);
            return;
        }

        entry.due = static_cast<std::uint32_t>(now + (is_uplink(entry) ? m_config.retry_ms : m_config.resend_ms));
        entry.sends = static_cast<std::uint8_t>(std::min(entry.sends + 1, 127));
        m_ring.update(entry);
    }

    /// Another resident sent on a frame stored here too. An uplink frame is put off a little, once between two sends, as
    /// the other may be out of the root's reach; an ack frame, which the root sends again, counts as sent if its owner
    /// is in reach here too.
    void overheard(Carried direction, std::uint32_t owner, std::span<const std::uint8_t> bytes, std::uint64_t now) {
        const auto digest = Ring::hash(bytes);
        std::optional<Ring::Entry> copy;

        m_ring.each([&](const Ring::Entry& entry) {
            if (entry.direction == direction && entry.owner == owner && entry.hash == digest &&
                entry.bytes == bytes.size())
                copy = entry;
        });

        if (!copy || copy->delayed)
            return;

        if (!is_uplink(*copy)) {
            if (reachable(*copy, now)) {
                spent(*copy, now);
                ++_delayed;
            }

            return;
        }

        const auto later = now + m_config.put_off_ms;

        if (!due(*copy, later))
            return;

        copy->delayed = true;
        copy->due = static_cast<std::uint32_t>(later);
        m_ring.update(*copy);
        ++_delayed;
    }

    /// A newer acknowledgment from the same resident supersedes an older one, and a newer uplink frame of an owner
    /// every stored one whose events it holds. Anything else is kept.
    void store(Carried direction, std::uint32_t owner, std::span<const std::uint8_t> bytes, std::uint64_t now) {
        if (is_progress(bytes)) {
            m_ring.erase_if([&](const Ring::Entry& entry) {
                return entry.direction == direction && entry.owner == owner && is_progress(m_ring.datagram(entry));
            });
        }

        if (const auto uplink = UplinkFrame::read(bytes)) {
            m_ring.erase_if([&](const Ring::Entry& entry) {
                const auto stored = UplinkFrame::read(m_ring.datagram(entry));
                return entry.owner == owner && stored && stored->first >= uplink->first &&
                       stored->first + stored->count <= uplink->first + uplink->count;
            });
        }

        const auto pushed =
            m_ring.push(direction, owner, bytes, now, [&](const Ring::Entry& entry) { return worth(entry, now); });

        if (pushed == Ring::Push::Stored)
            ++(direction == Carried::Up ? _stored_up : _stored_down);
    }

    /// The inner Bayou record of a history datagram is an acknowledgment (`Progress`, tag 0xb0).
    static bool is_progress(std::span<const std::uint8_t> datagram) {
        return is_history(datagram) && datagram.size() > LinkEnvelope<>::header_bytes &&
               datagram[LinkEnvelope<>::header_bytes] == 0xb0;
    }

    /// The owner whose resident is `mac` in the roster, if it has one.
    std::optional<std::uint32_t> owner_of(DeviceId mac) const {
        for (const auto& member : m_roster) {
            if (member.mac == mac)
                return member.owner;
        }

        return std::nullopt;
    }

    /// Both are uplink frames of the same owner, and `entry` starts at an earlier event.
    bool earlier(const Ring::Entry& entry, const Ring::Entry& than) const {
        const auto a = UplinkFrame::read(m_ring.datagram(entry));
        const auto b = UplinkFrame::read(m_ring.datagram(than));
        return a && b && entry.owner == than.owner && a->first < b->first;
    }

    bool is_uplink(const Ring::Entry& entry) const {
        return m_ring.datagram(entry)[0] == UplinkFrame::tag;
    }

    static bool is_history(std::span<const std::uint8_t> datagram) {
        return LinkEnvelope<>::decode(datagram).has_value();
    }


    const Client* find(std::uint32_t owner) const {
        for (const auto& client : m_clients) {
            if (client.owner && client.owner == owner)
                return &client;
        }

        return nullptr;
    }

    Client* find(std::uint32_t owner) {
        return const_cast<Client*>(std::as_const(*this).find(owner));
    }

    /// The owner's slot: a free one, one not carried for lately, or that of the owner heard last, as one left behind
    /// needs carrying most.
    void remember(std::uint32_t owner, std::uint64_t mac, std::uint64_t now) {
        auto* slot = find(owner);

        if (!slot) {
            const auto spare = [&](const Client& client) {
                if (!client.owner || now - client.carried > m_config.client_ms)
                    return std::numeric_limits<std::uint64_t>::max();

                return client.heard;
            };
            slot = &*std::ranges::max_element(m_clients, {}, spare);
        }

        *slot = Client{.owner = owner, .mac = mac, .heard = now, .carried = now};
    }
};

} // namespace bricks::tet::bayou
