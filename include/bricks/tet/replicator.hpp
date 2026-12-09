#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief Spreads library objects between neighbours.
 *
 * A device asks for the objects it needs until a neighbour sends all their chunks. Every device
 * serves every object it holds, so objects cross the network hop by hop. An object is stored only
 * once its hash matches.
 *
 * Wire formats, little endian:
 * Advertise 'A', u8 version, u64 mac, str8 device_type, u8 root, [str8 identifier for v2],
 * u8 count x {u8 kind, u64 id}; an empty identifier emits v1; receivers accept both.
 * Want 'W', u8 version, u64 id, u32 size (0 if unknown), u8 length, bitmap of missing chunks;
 * Chunk 'K', u8 version, u64 id, u32 size, u16 index, bytes.
 *
 * Every frame goes out through the resident's `Airtime` as its transfer source (`Airtime::Priority::Transfer`), which
 * gets the tokens session traffic leaves and at least one in four; see tet/docs/distribution.md#replication.
 */
class Replicator final : public Airtime::Source {
  public:
    static constexpr std::uint8_t advertise_magic = 'A';
    static constexpr std::uint8_t want_magic = 'W';
    static constexpr std::uint8_t chunk_magic = 'K';

    /**
     * @brief A device heard from.
     */
    struct Peer {
        std::string device_type;
        bool is_root;
        std::uint64_t heard_ms;
        std::string identifier{};
    };

    std::map<std::uint64_t, Peer> _peers; ///< By MAC.

    /**
     * @param mac Identity of this device.
     * @param limit Largest packet the transport can carry; the same on all devices.
     * @param is_root A root keeps every object it hears of, other devices only setups and what they need.
     * @param random Source of random numbers, for jitter.
     */
    Replicator(Library& library, std::uint64_t mac, std::string device_type, std::size_t limit, bool is_root,
               std::function<std::uint64_t()> random)
        : m_library(library), m_mac(mac), m_device_type(std::move(device_type)), m_limit(limit), m_is_root(is_root),
          m_random(std::move(random)) {
        if (limit < s_chunk_header + 32 || m_device_type.size() > 64 || limit < 13 + m_device_type.size())
            throw std::runtime_error("transport packets are too small");
    }

    void set_identifier(std::string identifier) {
        if (!valid_device_identifier(identifier))
            throw std::invalid_argument("identifier must be at most 12 ASCII letters, digits, '-' or '_'");
        if (identifier == m_identifier)
            return;
        // Both discovery versions must fit before computing the object count.
        if (13 + m_device_type.size() + (identifier.empty() ? 0 : 1 + identifier.size()) > m_limit)
            throw std::invalid_argument("identifier does not fit the discovery frame");
        m_identifier = std::move(identifier);
        m_next_advertise_ms = 0;
    }

    const std::string& identifier() const { return m_identifier; }

    /// Resolve a current, unique alias. Missing/stale aliases return none; duplicates are errors.
    std::optional<std::uint64_t> linkDeviceByIdentifier(std::string_view identifier, std::uint64_t now) const {
        if (identifier.empty() || !valid_device_identifier(identifier))
            throw std::invalid_argument("link needs a nonempty valid device identifier");
        std::optional<std::uint64_t> found;
        if (identifier == m_identifier)
            found = m_mac;
        for (const auto& [mac, peer] : _peers) {
            if (mac == m_mac || peer.identifier != identifier || now < peer.heard_ms || now - peer.heard_ms > 30'000)
                continue;
            if (found && *found != mac)
                throw std::runtime_error("duplicate device identifier: " + std::string(identifier));
            found = mac;
        }
        return found;
    }

    /**
     * @brief Objects this device needs, most important first.
     */
    void require(std::vector<std::uint64_t> ids) {
        m_required = std::move(ids);
    }

    static bool handles(std::uint8_t magic) {
        return magic == advertise_magic || magic == want_magic || magic == chunk_magic;
    }

    /**
     * @brief Handle a packet. Malformed ones are ignored.
     */
    void receive(std::span<const std::uint8_t> bytes, std::uint64_t now) {
        try {
            detail::Reader in{.bytes = bytes};
            const auto magic = in.get(1);

            const auto version = in.get(1);
            if (version != s_version && !(magic == advertise_magic && version == 2))
                return;

            if (magic == advertise_magic)
                receive_advertise(in, now, version);
            else if (magic == want_magic)
                receive_want(in, now);
            else if (magic == chunk_magic)
                receive_chunk(in, now);
        } catch (const std::runtime_error&) {
        }
    }

    /**
     * @brief Forget stale offers and start or drop assemblies for what is wanted now.
     */
    void update(std::uint64_t now) {
        std::erase_if(m_offers, [&](const auto& offer) {
            return m_library.contains(offer.first) || now > offer.second + s_offer_timeout_ms;
        });

        const auto ids = wanted();

        std::erase_if(m_assemblies,
                      [&](const auto& entry) { return std::find(ids.begin(), ids.end(), entry.first) == ids.end(); });

        for (const auto id : ids)
            m_assemblies.try_emplace(id);
    }

    /**
     * @brief One frame when a token is free: an advert when due, else a want for a missing object, else a chunk
     * another device asked for.
     */
    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (now >= m_next_advertise_ms) {
            m_next_advertise_ms = now + s_advertise_period_ms + jitter(s_advertise_period_ms / 4);
            return write(advertise(), output);
        }

        if (auto frame = ask(now))
            return write(*frame, output);

        if (auto frame = serve(now))
            return write(*frame, output);

        return std::nullopt;
    }

  private:
    struct Assembly {
        std::size_t size = 0; ///< 0 until the first chunk.
        std::vector<std::uint8_t> bytes;
        std::vector<bool> missing;
        std::uint64_t next_want_ms = 0;
        std::uint64_t retry_ms = s_want_period_ms;
    };

    struct Pending {
        std::uint64_t id;
        std::uint16_t index;
        std::uint64_t due_ms;
    };

    static constexpr std::uint8_t s_version = 1;
    static constexpr std::size_t s_chunk_header = 1 + 1 + 8 + 4 + 2;
    static constexpr std::uint64_t s_advertise_period_ms = 2000;
    static constexpr std::uint64_t s_offer_timeout_ms = 30'000;
    static constexpr std::uint64_t s_want_period_ms = 300;
    static constexpr std::uint64_t s_max_want_period_ms = 3000;
    static constexpr std::uint64_t s_full_retry_ms = 10'000;
    static constexpr std::uint64_t s_serve_jitter_ms = 60;
    static constexpr std::size_t s_max_assemblies = 2; ///< Objects fetched at once, as they are assembled in RAM.
    static constexpr std::size_t s_max_offers = 64;
    static constexpr std::size_t s_max_rejected = 64;

    Library& m_library;
    std::uint64_t m_mac;
    std::string m_device_type;
    std::string m_identifier;
    std::size_t m_limit;
    bool m_is_root;
    std::function<std::uint64_t()> m_random;
    std::vector<std::uint64_t> m_required;
    std::map<std::uint64_t, std::uint64_t> m_offers; ///< Advertised objects worth fetching, and when last heard.
    std::map<std::uint64_t, Assembly> m_assemblies;
    std::set<std::uint64_t> m_rejected; ///< Intact objects this firmware cannot read.
    std::vector<Pending> m_pending;
    std::uint64_t m_next_advertise_ms = 0;
    std::size_t m_advertise_cursor = 0;

    std::uint64_t jitter(std::uint64_t range) {
        return m_random() % range;
    }

    std::size_t chunk_size() const {
        return m_limit - s_chunk_header;
    }

    std::size_t chunk_count(std::size_t size) const {
        return (size + chunk_size() - 1) / chunk_size();
    }

    static std::optional<Airtime::Frame> write(const std::vector<std::uint8_t>& bytes, std::span<std::uint8_t> output) {
        if (bytes.size() > output.size())
            throw std::runtime_error("cache frame exceeds the airtime frame");

        std::copy(bytes.begin(), bytes.end(), output.begin());
        return Airtime::Frame{.bytes = bytes.size(), .nearby = true};
    }

    /// One packet's worth of objects at a time, in turn.
    std::vector<std::uint8_t> advertise() {
        std::vector<std::uint8_t> out{advertise_magic, static_cast<std::uint8_t>(m_identifier.empty() ? 1 : 2)};
        detail::put(out, m_mac, 8);
        detail::put_string(out, m_device_type, 1);
        detail::put(out, m_is_root, 1);
        if (!m_identifier.empty())
            detail::put_string(out, m_identifier, 1);

        const auto& items = m_library.items();
        const auto room = std::min<std::size_t>((m_limit - out.size() - 1) / 9, 255);
        const auto count = std::min(room, items.size());
        detail::put(out, count, 1);

        for (std::size_t i = 0; i < count; ++i) {
            const auto& item = items[m_advertise_cursor++ % items.size()];
            detail::put(out, static_cast<std::uint8_t>(item.kind), 1);
            detail::put(out, item.id, 8);
        }

        return out;
    }

    void receive_advertise(detail::Reader& in, std::uint64_t now, std::uint64_t version) {
        const auto mac = in.get(8);
        auto device_type = in.get_string(1);
        const bool is_root = in.get(1) != 0;
        auto identifier = version == 2 ? in.get_string(1) : std::string{};
        if (!valid_device_identifier(identifier) || (version == 2 && identifier.empty()))
            return;
        const auto count = in.get(1);

        if (in.remaining() != count * 9)
            return;

        _peers[mac] = {.device_type = std::move(device_type), .is_root = is_root, .heard_ms = now, .identifier = std::move(identifier)};

        for (std::uint64_t i = 0; i < count; ++i) {
            const auto kind = static_cast<ObjectKind>(in.get(1));
            const auto id = in.get(8);
            const bool worth = kind == ObjectKind::Setup || m_is_root;
            const bool room = m_offers.size() < s_max_offers || m_offers.contains(id);

            if (worth && room && !m_library.contains(id) && !m_rejected.contains(id))
                m_offers[id] = now;
        }
    }

    std::vector<std::uint64_t> wanted() const {
        std::vector<std::uint64_t> out;

        for (const auto id : m_required) {
            if (id != 0 && !m_library.contains(id) && !m_rejected.contains(id))
                out.push_back(id);
        }

        for (const auto& [id, heard] : m_offers) {
            if (std::find(out.begin(), out.end(), id) == out.end())
                out.push_back(id);
        }

        if (out.size() > s_max_assemblies)
            out.resize(s_max_assemblies);

        return out;
    }

    /// A want for the most important object whose next want is due.
    std::optional<std::vector<std::uint8_t>> ask(std::uint64_t now) {
        for (const auto id : wanted()) {
            const auto it = m_assemblies.find(id);

            if (it == m_assemblies.end() || now < it->second.next_want_ms)
                continue;

            auto& assembly = it->second;
            assembly.next_want_ms = now + assembly.retry_ms + jitter(assembly.retry_ms / 2);
            assembly.retry_ms = std::min(assembly.retry_ms * 2, s_max_want_period_ms);
            return want(id, assembly);
        }

        return std::nullopt;
    }

    static std::vector<std::uint8_t> want(std::uint64_t id, const Assembly& assembly) {
        std::vector<std::uint8_t> out{want_magic, s_version};
        detail::put(out, id, 8);
        detail::put(out, assembly.size, 4);

        std::vector<std::uint8_t> bitmap((assembly.missing.size() + 7) / 8);

        for (std::size_t i = 0; i < assembly.missing.size(); ++i) {
            if (assembly.missing[i])
                bitmap[i / 8] |= static_cast<std::uint8_t>(1U << (i % 8));
        }

        detail::put(out, bitmap.size(), 1);
        out.insert(out.end(), bitmap.begin(), bitmap.end());
        return out;
    }

    /// Answers are delayed at random, so that usually only one holder sends a chunk.
    void receive_want(detail::Reader& in, std::uint64_t now) {
        const auto id = in.get(8);
        const auto size = in.get(4);
        const auto length = in.get(1);

        if (in.remaining() != length)
            return;

        const auto* item = m_library.find(id);

        if (!item || (size != 0 && size != item->size))
            return;

        const auto bitmap = in.bytes.subspan(in.offset);
        const auto count = chunk_count(item->size);

        for (std::size_t i = 0; i < count; ++i) {
            const bool missing = size == 0 || (i / 8 < length && (bitmap[i / 8] >> (i % 8) & 1) != 0);
            const bool queued = std::any_of(m_pending.begin(), m_pending.end(),
                                            [&](const Pending& p) { return p.id == id && p.index == i; });

            if (missing && !queued)
                m_pending.push_back(
                    {.id = id, .index = static_cast<std::uint16_t>(i), .due_ms = now + jitter(s_serve_jitter_ms)});
        }
    }

    /// A chunk that is due, or nothing.
    std::optional<std::vector<std::uint8_t>> serve(std::uint64_t now) {
        while (true) {
            const auto is_due = [&](const Pending& p) { return p.due_ms <= now; };
            const auto due = std::count_if(m_pending.begin(), m_pending.end(), is_due);

            if (due == 0)
                return std::nullopt;

            // At random, so that several holders share the work instead of all sending the same chunk.
            auto skipped = static_cast<std::ptrdiff_t>(m_random() % static_cast<std::uint64_t>(due));
            const auto it = std::find_if(m_pending.begin(), m_pending.end(),
                                         [&](const Pending& p) { return is_due(p) && skipped-- == 0; });
            const auto pending = *it;
            m_pending.erase(it);
            const auto* item = m_library.find(pending.id);

            if (!item)
                continue;

            std::vector<std::uint8_t> out{chunk_magic, s_version};
            detail::put(out, pending.id, 8);
            detail::put(out, item->size, 4);
            detail::put(out, pending.index, 2);

            const auto bytes = m_library.read(pending.id, pending.index * chunk_size(), chunk_size());
            out.insert(out.end(), bytes.begin(), bytes.end());
            return out;
        }
    }

    void receive_chunk(detail::Reader& in, std::uint64_t now) {
        const auto id = in.get(8);
        const auto size = in.get(4);
        const auto index = in.get(2);
        const auto bytes = in.bytes.subspan(in.offset);

        // Another holder answered.
        std::erase_if(m_pending, [&](const Pending& p) { return p.id == id && p.index == index; });

        const auto it = m_assemblies.find(id);

        if (it == m_assemblies.end() || size == 0 || size > Library::max_object_size || index >= chunk_count(size))
            return;

        const auto offset = index * chunk_size();
        auto& assembly = it->second;

        if (bytes.size() != std::min<std::size_t>(chunk_size(), size - offset))
            return;

        if (assembly.size == 0) {
            assembly.size = size;
            assembly.bytes.resize(size);
            assembly.missing.assign(chunk_count(size), true);
        }

        if (assembly.size != size || !assembly.missing[index])
            return;

        std::copy(bytes.begin(), bytes.end(), assembly.bytes.begin() + static_cast<std::ptrdiff_t>(offset));
        assembly.missing[index] = false;

        // Ask again only once the chunks stop coming.
        assembly.retry_ms = s_want_period_ms;
        assembly.next_want_ms = now + s_want_period_ms + jitter(s_want_period_ms / 2);

        if (std::find(assembly.missing.begin(), assembly.missing.end(), true) == assembly.missing.end())
            finish(id, assembly, now);
    }

    void finish(std::uint64_t id, Assembly& assembly, std::uint64_t now) {
        const auto bytes = std::move(assembly.bytes);
        assembly = {};
        assembly.next_want_ms = now + s_want_period_ms;

        // Damaged on the way, so start over.
        if (object_id(bytes) != id)
            return;

        try {
            validate_object(bytes);
        } catch (const std::exception&) {
            if (m_rejected.size() == s_max_rejected)
                m_rejected.clear();

            m_rejected.insert(id);
            m_offers.erase(id);
            return;
        }

        assembly.next_want_ms = now + s_full_retry_ms;
        m_library.put(bytes);
        m_assemblies.erase(id);
    }
};

} // namespace bricks::tet
