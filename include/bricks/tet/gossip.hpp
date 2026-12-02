#pragma once

#include "bricks/tet/envelope.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief Local "what do you have" exchange between neighbours; nothing is forwarded.
 *
 * A device announces a short summary, ever more rarely while its neighbours agree (a Trickle timer).
 * Where summaries differ, devices list what they have, and whoever holds something the other lacks
 * sends it. A register that is older than the own one is answered with the own one.
 *
 * The summary is also the hello: a device that hears nobody says it often, so that whoever comes by
 * is noticed at once, and is answered with the register and the time if it lacks either.
 *
 * Wire formats, little endian:
 * Summary 'H', u8 version, u64 seq, u64 run, u8 has clock, u8 stores, u64 hash of all event ids;
 * List 'V', u8 version, u64 run, u64 hash, u64 first, u64 last origin covered,
 * u8 count x {u64 origin, u32 contiguous, u32 bitmap of the next 32}. Origins not listed have none.
 */
class Gossip {
  public:
    static constexpr std::uint8_t summary_magic = 'H';
    static constexpr std::uint8_t list_magic = 'V';

    /**
     * @brief What the device has.
     */
    struct View {
        std::uint64_t seq = 0; ///< Of the run-control register.
        std::uint64_t run = 0;
        bool has_clock = false;
        const std::set<Envelope::Id>* seen = nullptr;                       ///< Null if it stores no events.
        std::function<std::vector<std::uint8_t>(const Envelope::Id&)> find; ///< Empty if not held any more.
    };

    std::function<void(const std::vector<std::uint8_t>&)> send_nearby; ///< Broadcasts to neighbours; may be empty.
    std::function<void(std::uint64_t now)> send_register; ///< Sends register and time to neighbours; may be empty.

    /**
     * @param limit Largest packet the transport can carry.
     * @param random Source of random numbers, for jitter.
     */
    Gossip(std::size_t limit, std::function<std::uint64_t()> random) : m_limit(limit), m_random(std::move(random)) {
        if (limit < s_list_header + s_list_entry)
            throw std::runtime_error("transport packets are too small");
    }

    static bool handles(std::uint8_t magic) {
        return magic == summary_magic || magic == list_magic;
    }

    /**
     * @brief The device has something new.
     */
    void changed() {
        m_changed = true;
        m_list_period_ms = s_list_period_ms;
        m_list_allowed_ms = 0;
    }

    /**
     * @brief Somebody sent an event, so it need not be sent again.
     */
    void heard(const Envelope::Id& id) {
        std::erase_if(m_pending, [&](const Pending& p) { return p.id == id; });
    }

    /**
     * @brief Somebody sent a current register, so it need not be sent again.
     */
    void heard_register(bool with_time) {
        if (with_time || !m_register_needs_time)
            m_register_due_ms.reset();
    }

    /**
     * @brief Handle a summary or list. Malformed ones are ignored.
     */
    void receive(std::span<const std::uint8_t> bytes, std::uint64_t now, const View& view) {
        try {
            detail::Reader in{.bytes = bytes};
            const auto magic = in.get(1);

            if (in.get(1) != s_version)
                return;

            if (magic == summary_magic)
                receive_summary(in, now, view);
            else if (magic == list_magic)
                receive_list(in, now, view);
        } catch (const std::runtime_error&) {
        }
    }

    void poll(std::uint64_t now, const View& view) {
        if (m_changed) {
            m_changed = false;
            restart_timer(now, s_min_interval_ms);
        }

        if (m_fire_ms && now >= *m_fire_ms) {
            m_fire_ms.reset();

            // A device that needs an answer, or that nobody may have heard yet, is never redundant.
            const bool needs_answer = view.seq != 0 && !view.has_clock;

            if (m_consistent < s_redundancy || needs_answer || is_lonely(now))
                send(summary(view));
        }

        if (now >= m_interval_end_ms)
            restart_timer(now, std::min(m_interval_ms * 2, is_lonely(now) ? s_lonely_interval_ms : s_max_interval_ms));

        if (m_register_due_ms && now >= *m_register_due_ms) {
            m_register_due_ms.reset();

            if (send_register)
                send_register(now);
        }

        if (m_list_due_ms && now >= *m_list_due_ms) {
            m_list_due_ms.reset();
            m_list_allowed_ms = now + m_list_period_ms;
            m_list_period_ms = std::min(m_list_period_ms * 2, s_max_list_period_ms);
            send_lists(view);
        }

        serve(now, view);
    }

  private:
    /// What one origin's events a device has: 1 to contiguous, and the set bits of the 32 after that.
    struct Extent {
        std::uint32_t contiguous = 0;
        std::uint32_t bitmap = 0;

        bool contains(std::uint64_t sequence) const {
            if (sequence <= contiguous)
                return true;

            const auto bit = sequence - contiguous - 1;
            return bit < 32 && (bitmap >> bit & 1U) != 0;
        }
    };

    struct Pending {
        Envelope::Id id;
        std::uint64_t due_ms;
    };

    using Seen = std::set<Envelope::Id>;

    static constexpr std::uint8_t s_version = 1;
    static constexpr std::size_t s_list_header = 1 + 1 + 8 + 8 + 8 + 8 + 1;
    static constexpr std::size_t s_list_entry = 8 + 4 + 4;
    static constexpr std::uint64_t s_min_interval_ms = 100;
    static constexpr std::uint64_t s_max_interval_ms = 2000;
    static constexpr std::uint64_t s_lonely_interval_ms = 250;
    static constexpr std::uint64_t s_lonely_after_ms = 5000; ///< Longer than neighbours are ever silent.
    static constexpr unsigned s_redundancy = 2;
    static constexpr std::uint64_t s_list_jitter_ms = 60;
    static constexpr std::uint64_t s_list_period_ms = 150;
    static constexpr std::uint64_t s_max_list_period_ms = 4000;
    static constexpr std::uint64_t s_register_jitter_ms = 120;
    static constexpr std::uint64_t s_serve_jitter_ms = 60;
    static constexpr std::size_t s_events_per_poll = 4;
    static constexpr std::size_t s_max_pending = 256;

    std::size_t m_limit;
    std::function<std::uint64_t()> m_random;
    std::uint64_t m_interval_ms = s_min_interval_ms;
    std::uint64_t m_interval_end_ms = 0;
    std::optional<std::uint64_t> m_fire_ms;
    unsigned m_consistent = 0; ///< Agreeing summaries heard in this interval.
    bool m_changed = true;
    std::optional<std::uint64_t> m_list_due_ms;
    std::uint64_t m_list_allowed_ms = 0;
    std::uint64_t m_list_period_ms = s_list_period_ms; ///< Grows while listing achieves nothing.
    std::optional<std::uint64_t> m_register_due_ms;
    bool m_register_needs_time = false; ///< Whether the pending register is for a device without a clock.
    std::optional<std::uint64_t> m_heard_ms;
    std::vector<Pending> m_pending;

    std::uint64_t jitter(std::uint64_t range) {
        return m_random() % range;
    }

    void send(const std::vector<std::uint8_t>& bytes) const {
        if (send_nearby)
            send_nearby(bytes);
    }

    bool is_lonely(std::uint64_t now) const {
        return !m_heard_ms || now > *m_heard_ms + s_lonely_after_ms;
    }

    void restart_timer(std::uint64_t now, std::uint64_t interval) {
        m_interval_ms = interval;
        m_interval_end_ms = now + interval;
        m_fire_ms = now + interval / 2 + jitter(interval / 2);
        m_consistent = 0;
    }

    void inconsistent(std::uint64_t now) {
        if (m_interval_ms > s_min_interval_ms)
            restart_timer(now, s_min_interval_ms);
    }

    /// The same for the same ids, in whatever order they arrived.
    static std::uint64_t hash(const View& view) {
        std::uint64_t out = 0;

        if (view.seen) {
            for (const auto& [origin, sequence] : *view.seen) {
                auto x = origin * 0x9e3779b97f4a7c15ULL ^ sequence;
                x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
                x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
                out += x ^ (x >> 31);
            }
        }

        return out;
    }

    static std::vector<std::uint8_t> summary(const View& view) {
        std::vector<std::uint8_t> out{summary_magic, s_version};
        detail::put(out, view.seq, 8);
        detail::put(out, view.run, 8);
        detail::put(out, view.has_clock, 1);
        detail::put(out, view.seen != nullptr, 1);
        detail::put(out, hash(view), 8);
        return out;
    }

    void receive_summary(detail::Reader& in, std::uint64_t now, const View& view) {
        const auto seq = in.get(8);
        const auto run = in.get(8);
        const bool has_clock = in.get(1) != 0;
        const bool stores = in.get(1) != 0;
        const auto their_hash = in.get(8);

        if (in.remaining() != 0)
            return;

        // Somebody came by: answer at once.
        if (is_lonely(now))
            inconsistent(now);

        m_heard_ms = now;

        const bool lacks_time = !has_clock && view.has_clock && seq <= view.seq;

        if (seq < view.seq || (lacks_time && seq != 0)) {
            m_register_needs_time = lacks_time;

            if (!m_register_due_ms)
                m_register_due_ms = now + jitter(s_register_jitter_ms);
        }

        if (seq != view.seq) {
            inconsistent(now);
            return;
        }

        if (lacks_time)
            return;

        if (run == view.run && stores && view.seen && their_hash != hash(view)) {
            inconsistent(now);
            want_list(now);
            return;
        }

        ++m_consistent;
    }

    void want_list(std::uint64_t now) {
        if (!m_list_due_ms)
            m_list_due_ms = std::max(now, m_list_allowed_ms) + jitter(s_list_jitter_ms);
    }

    static Extent extent(const Seen& seen, std::uint64_t origin) {
        Extent out;

        for (auto it = seen.lower_bound({origin, 0}); it != seen.end() && it->first == origin; ++it) {
            const auto sequence = it->second;

            if (out.bitmap == 0 && sequence == std::uint64_t{out.contiguous} + 1)
                ++out.contiguous;
            else if (sequence > out.contiguous && sequence - out.contiguous <= 32)
                out.bitmap |= 1U << (sequence - out.contiguous - 1);
            else
                break;
        }

        return out;
    }

    void send_lists(const View& view) {
        if (!view.seen)
            return;

        std::vector<std::uint64_t> origins;

        for (const auto& id : *view.seen) {
            if (origins.empty() || origins.back() != id.first)
                origins.push_back(id.first);
        }

        const auto room = std::min<std::size_t>((m_limit - s_list_header) / s_list_entry, 255);
        std::uint64_t first = 0;

        for (std::size_t begin = 0;;) {
            const auto end = std::min(begin + room, origins.size());
            const bool is_last = end == origins.size();
            const auto last = is_last ? ~std::uint64_t{0} : origins[end - 1];

            std::vector<std::uint8_t> out{list_magic, s_version};
            detail::put(out, view.run, 8);
            detail::put(out, hash(view), 8);
            detail::put(out, first, 8);
            detail::put(out, last, 8);
            detail::put(out, end - begin, 1);

            for (; begin < end; ++begin) {
                const auto held = extent(*view.seen, origins[begin]);
                detail::put(out, origins[begin], 8);
                detail::put(out, held.contiguous, 4);
                detail::put(out, held.bitmap, 4);
            }

            send(out);

            if (is_last)
                return;

            first = last + 1;
        }
    }

    void receive_list(detail::Reader& in, std::uint64_t now, const View& view) {
        const auto run = in.get(8);
        const auto their_hash = in.get(8);
        const auto first = in.get(8);
        const auto last = in.get(8);
        const auto count = in.get(1);

        if (in.remaining() != count * s_list_entry || first > last || run != view.run || !view.seen)
            return;

        // Somebody already said what this device would say.
        if (their_hash == hash(view)) {
            m_list_due_ms.reset();
            return;
        }

        std::vector<std::pair<std::uint64_t, Extent>> theirs;

        for (std::uint64_t i = 0; i < count; ++i) {
            const auto origin = in.get(8);
            const auto contiguous = static_cast<std::uint32_t>(in.get(4));
            const auto bitmap = static_cast<std::uint32_t>(in.get(4));

            if (origin < first || origin > last || (i != 0 && origin <= theirs.back().first))
                return;

            theirs.emplace_back(origin, Extent{.contiguous = contiguous, .bitmap = bitmap});
        }

        // What they lack.
        auto it = view.seen->lower_bound({first, 0});

        for (std::size_t i = 0; it != view.seen->end() && it->first <= last; ++it) {
            while (i < theirs.size() && theirs[i].first < it->first)
                ++i;

            const bool listed = i < theirs.size() && theirs[i].first == it->first;

            if (!listed || !theirs[i].second.contains(it->second))
                queue(*it, now);
        }
    }

    void queue(const Envelope::Id& id, std::uint64_t now) {
        const bool queued =
            std::any_of(m_pending.begin(), m_pending.end(), [&](const Pending& p) { return p.id == id; });

        if (!queued && m_pending.size() < s_max_pending)
            m_pending.push_back({.id = id, .due_ms = now + jitter(s_serve_jitter_ms)});
    }

    /// At random, so that several holders share the work instead of all sending the same event.
    void serve(std::uint64_t now, const View& view) {
        if (!view.seen) {
            m_pending.clear();
            return;
        }

        for (std::size_t sent = 0; sent < s_events_per_poll; ++sent) {
            const auto is_due = [&](const Pending& p) { return p.due_ms <= now; };
            const auto due = std::count_if(m_pending.begin(), m_pending.end(), is_due);

            if (due == 0)
                return;

            auto skipped = static_cast<std::ptrdiff_t>(m_random() % static_cast<std::uint64_t>(due));
            const auto it = std::find_if(m_pending.begin(), m_pending.end(),
                                         [&](const Pending& p) { return is_due(p) && skipped-- == 0; });
            const auto id = it->id;
            m_pending.erase(it);
            const auto bytes = view.find(id);

            if (!bytes.empty())
                send(bytes);
        }
    }
};

} // namespace bricks::tet
