#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/format.hpp"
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
 * @brief Brings a device the objects it needs from the root in its reach.
 *
 * A device asks for the objects it needs until the root, one hop away, sends all their chunks. Only the root serves
 * objects; devices pass none on. A game is stored only once its hash matches, a setup under the number it was asked for
 * and with the hash the register names. A stored setup whose hash is not the one wanted is fetched again. See
 * docs/sessions.md.
 *
 * Wire formats, little endian:
 * Advertise 'A', u8 version, u64 mac, str8 device_type, u8 root, str8 identifier (empty: none), u8 marked (0 or 1),
 * [u8 colour, u16 marking] if marked.
 * Want 'W', u8 version, u64 id, u32 size (0 if unknown), u8 length, bitmap of missing chunks;
 * Chunk 'K', u8 version, u64 id, u32 size, u16 index, bytes.
 *
 * Every frame goes out through the resident's `Airtime` as its transfer source (`Airtime::Priority::Transfer`), which
 * gets the tokens session traffic leaves and at least one in four. Each goes to neighbours only.
 */
class Replicator final : public Airtime::Source {
  public:
    static constexpr std::uint8_t advertise_magic = 'A';
    static constexpr std::uint8_t want_magic = 'W';
    static constexpr std::uint8_t chunk_magic = 'K';
    /// Every device advertises itself this often, with up to a quarter more at random.
    static constexpr std::uint64_t advertise_period_ms = 2000;

    /**
     * @brief A device heard from.
     */
    struct Peer {
        std::string device_type;
        bool is_root;
        std::uint64_t heard_ms;
        std::string identifier{};
        std::optional<Marker> marker{};
    };

    std::map<std::uint64_t, Peer> _peers; ///< By MAC.

    /**
     * @param mac Identity of this device.
     * @param limit Largest packet the transport can carry; the same on all devices.
     * @param is_root Only a root serves objects.
     * @param random Source of random numbers, for jitter.
     */
    Replicator(Library& library, std::uint64_t mac, std::string device_type, std::size_t limit, bool is_root,
               std::function<std::uint64_t()> random)
        : m_library(library), m_mac(mac), m_device_type(std::move(device_type)), m_limit(limit), m_is_root(is_root),
          m_random(std::move(random)) {
        if (limit < s_chunk_header + 32 || m_device_type.size() > 64 || limit < 14 + 3 + m_device_type.size())
            throw std::runtime_error("transport packets are too small");
    }

    /// Sets the persistent name this device advertises (docs/sessions.md); empty: none.
    void set_identifier(std::string identifier) {
        if (!valid_device_identifier(identifier))
            throw std::invalid_argument("identifier must be at most 12 ASCII letters, digits, '-' or '_'");

        if (identifier == m_identifier)
            return;

        if (14 + 3 + m_device_type.size() + 1 + identifier.size() > m_limit)
            throw std::invalid_argument("identifier does not fit the discovery frame");

        m_identifier = std::move(identifier);
        m_next_advertise_ms = 0;
    }

    const std::string& identifier() const { return m_identifier; }

    /// Sets the colour and marking this device advertises (docs/devices.md#colour-and-marking); none: unset.
    void set_marker(const std::optional<Marker>& marker) {
        if (marker == m_marker)
            return;

        m_marker = marker;
        m_next_advertise_ms = 0;
    }

    const std::optional<Marker>& marker() const { return m_marker; }

    /// Whether a root advertised itself at or after `since_ms`.
    bool heard_root(std::uint64_t since_ms) const {
        return std::any_of(_peers.begin(), _peers.end(),
                           [&](const auto& peer) { return peer.second.is_root && peer.second.heard_ms >= since_ms; });
    }

    /// An object this device needs: its id, and the hash of its bytes if the id does not name its contents.
    struct Required {
        std::uint64_t id = 0;
        std::optional<std::uint64_t> hash{};
    };

    /**
     * @brief Objects this device needs, most important first.
     */
    void require(std::vector<Required> objects) {
        m_required = std::move(objects);
        m_unstored.clear();
        m_full.clear();
    }

    /// Why the library refused an object this device fetched, as it had no room for it; empty if it refused none since
    /// the last `require`. The object is not fetched again until then (docs/storage.md#the-library).
    const std::string& full() const {
        return m_full;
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
            if (version != s_version)
                return;

            if (magic == advertise_magic)
                receive_advertise(in, now);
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
    void update(std::uint64_t) {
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
            m_next_advertise_ms = now + advertise_period_ms + jitter(advertise_period_ms / 4);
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

    /// The low byte of the format version: a device fetches no objects from one of another (docs/storage.md#format-version).
    static constexpr std::uint8_t s_version = static_cast<std::uint8_t>(format_version);
    static constexpr std::size_t s_chunk_header = 1 + 1 + 8 + 4 + 2;
    static constexpr std::uint64_t s_want_period_ms = 300;
    static constexpr std::uint64_t s_max_want_period_ms = 3000;
    static constexpr std::uint64_t s_full_retry_ms = 10'000;
    static constexpr std::uint64_t s_serve_jitter_ms = 60;
    static constexpr std::size_t s_max_assemblies = 2; ///< Objects fetched at once, as they are assembled in RAM.
    static constexpr std::size_t s_max_rejected = 64;

    Library& m_library;
    std::uint64_t m_mac;
    std::string m_device_type;
    std::string m_identifier;
    std::optional<Marker> m_marker;
    std::size_t m_limit;
    bool m_is_root;
    std::function<std::uint64_t()> m_random;
    std::vector<Required> m_required;
    std::map<std::uint64_t, Assembly> m_assemblies;
    std::set<std::uint64_t> m_rejected; ///< Intact objects this firmware cannot read.
    std::set<std::uint64_t> m_unstored; ///< Objects the library had no room for, since the last `require`.
    std::string m_full;                 ///< `full`.
    std::vector<Pending> m_pending;
    std::uint64_t m_next_advertise_ms = 0;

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

    /// Who this device is. A device that wants an object asks the root for it, so the advert lists none.
    std::vector<std::uint8_t> advertise() const {
        std::vector<std::uint8_t> out{advertise_magic, s_version};
        detail::put(out, m_mac, 8);
        detail::put_string(out, m_device_type, 1);
        detail::put(out, m_is_root, 1);
        detail::put_string(out, m_identifier, 1);
        detail::put(out, m_marker.has_value(), 1);

        if (m_marker) {
            detail::put(out, m_marker->colour, 1);
            detail::put(out, m_marker->marking, 2);
        }

        return out;
    }

    void receive_advertise(detail::Reader& in, std::uint64_t now) {
        const auto mac = in.get(8);
        auto device_type = in.get_string(1);
        const bool is_root = in.get(1) != 0;
        auto identifier = in.get_string(1);
        const auto marked = in.get(1);
        std::optional<Marker> marker;

        if (marked == 1)
            marker = Marker{.colour = static_cast<std::uint8_t>(in.get(1)), .marking = static_cast<std::uint16_t>(in.get(2))};

        if (!valid_device_identifier(identifier) || !valid_device_type(device_type) || marked > 1)
            return;

        if (in.remaining() != 0)
            return;

        _peers[mac] = {.device_type = std::move(device_type),
                       .is_root = is_root,
                       .heard_ms = now,
                       .identifier = std::move(identifier),
                       .marker = marker};
    }

    std::vector<std::uint64_t> wanted() const {
        std::vector<std::uint64_t> out;

        for (const auto& [id, hash] : m_required) {
            const auto stored = hash ? m_library.contains(id, *hash) : m_library.contains(id);

            if (id != 0 && !stored && !m_rejected.contains(id) && !m_unstored.contains(id))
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
        if (!m_is_root)
            return;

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

        // Damaged on the way, or not what was asked for, so start over.
        try {
            const auto wanted = std::ranges::find(m_required, id, &Required::id);

            if (stored_id(bytes) != id || (wanted != m_required.end() && wanted->hash && object_id(bytes) != *wanted->hash))
                return;
        } catch (const std::exception&) {
            return;
        }

        try {
            validate_object(bytes);
        } catch (const std::exception&) {
            if (m_rejected.size() == s_max_rejected)
                m_rejected.clear();

            m_rejected.insert(id);
            return;
        }

        assembly.next_want_ms = now + s_full_retry_ms;

        // A library with no room keeps refusing it: it is not fetched again until something changes.
        try {
            m_library.put(bytes);
        } catch (const std::runtime_error& error) {
            m_unstored.insert(id);
            m_full = std::string(object_kind(bytes) == ObjectKind::Setup ? "setup" : "game") + " not stored: " + error.what();
        }

        m_assemblies.erase(id);
    }
};

} // namespace bricks::tet
