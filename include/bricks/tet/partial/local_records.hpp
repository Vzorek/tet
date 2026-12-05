#pragma once

#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/outbox.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>

namespace bricks::tet::partial {

/**
 * @brief A device's records in the device journal: `E` events, `C` merged runs of tick firings, `N` notices applied,
 * `R` requests and `P` snapshots.
 *
 * An `E` holds an event's code and recorded words, an `N` a notice's number, type, the device's game time when it
 * applied it, and its data; neither carries a word count, their words run to the record's end. A `C` holds the session
 * clock when it closed (it is a clock save), the periods it merged and one period's firings, each a code, a word count
 * and its recorded words. An `R` holds one request (sequence, type, data) and is the only record pushed with
 * `should_sync`. A `P` holds the device's own play (counters, the newest `C`'s clock and state words, no LVar table).
 * See tet/docs/partial-root-games.md#local-state-and-journal and tet/docs/neighborhood-interactions.md#tick-merging.
 */
struct LocalRecords {
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t notice_kind = 'N';
    static constexpr std::uint8_t request_kind = 'R';
    static constexpr std::uint8_t snapshot_kind = 'P';
    static constexpr std::uint8_t run_kind = 'C';
    static constexpr std::uint8_t snapshot_version = 2;
    static constexpr std::size_t state_words = 64;
    static constexpr std::size_t max_record_bytes = frame_bytes;
    /// Kind, sequence, type, then the data as they travel.
    static constexpr std::size_t max_request_bytes = 1 + 5 + 1 + Outbox::max_data_bytes;
    /// Kind, version, four counters, the clock, a count and 64 state words.
    static constexpr std::size_t max_snapshot_bytes = 2 + 5 * 5 + 1 + state_words * 5;

    struct Event {
        std::uint8_t code = 0;
        std::span<const std::uint32_t> words{};
    };

    struct Notice {
        std::uint32_t number = 0;
        std::uint8_t type = 0;
        std::uint32_t game_time = 0;
        std::span<const std::uint32_t> data{};
    };

    /// One firing of a merged run: its tick's code and recorded words.
    struct Firing {
        std::uint8_t code = 0;
        std::span<const std::uint32_t> words{};
    };

    /// A merged run: `count` periods, each the same `firings` in order.
    struct Run {
        std::uint32_t clock = 0; ///< The session clock when it closed, a clock save; 0 if unknown.
        std::uint32_t count = 0;
        std::span<const Firing> firings{};
    };

    struct Snapshot {
        std::uint32_t next_sequence = 1; ///< The next local event's sequence.
        std::uint32_t notices = 0;       ///< Notices applied.
        std::uint32_t made = 0;          ///< Requests made.
        std::uint32_t clock = 0;         ///< The newest `C` record's clock before it, 0 if none.
        std::uint8_t state_count = 0;
        std::array<std::uint32_t, state_words> state{};
    };

    using Bytes = std::array<std::uint8_t, max_snapshot_bytes>;

    /// An event's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const Event& event, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        bool fits = writer.byte(event_kind) && writer.byte(event.code);

        for (const auto word : event.words)
            fits = fits && writer.number(word);

        return done(fits, out, writer.size());
    }

    /// A run's bytes, into `out`; nothing if it exceeds one frame.
    static std::optional<std::span<const std::uint8_t>> encode(const Run& run, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        bool fits = run.firings.size() <= 255 && writer.byte(run_kind) && writer.number(run.clock) &&
                    writer.number(run.count) && writer.byte(static_cast<std::uint8_t>(run.firings.size()));

        for (const auto& firing : run.firings) {
            fits = fits && firing.words.size() <= 255 && writer.byte(firing.code) &&
                   writer.byte(static_cast<std::uint8_t>(firing.words.size()));

            for (const auto word : firing.words)
                fits = fits && writer.number(word);
        }

        if (!fits)
            return std::nullopt;

        return std::span<const std::uint8_t>(out).first(writer.size());
    }

    /// A notice's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const Notice& notice, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        bool fits = writer.byte(notice_kind) && writer.number(notice.number) && writer.byte(notice.type) &&
                    writer.number(notice.game_time);

        for (const auto word : notice.data)
            fits = fits && writer.number(word);

        return done(fits, out, writer.size());
    }

    /// A request's bytes, into `out`.
    template <class Request> static std::span<const std::uint8_t> encode(const Request& request, Bytes& out) {
        bayou::detail::PacketWriter writer(out);
        bool fits = writer.byte(request_kind) && writer.number(request.sequence) && writer.byte(request.type);

        for (std::size_t i = 0; i < request.bytes; ++i)
            fits = fits && writer.byte(request.data[i]);

        return done(fits, out, writer.size());
    }

    static std::span<const std::uint8_t> encode(const Snapshot& snapshot, Bytes& out) {
        bayou::detail::PacketWriter writer(out);
        bool fits = writer.byte(snapshot_kind) && writer.byte(snapshot_version) &&
                    writer.number(snapshot.next_sequence) && writer.number(snapshot.notices) &&
                    writer.number(snapshot.made) && writer.number(snapshot.clock) && writer.byte(snapshot.state_count);

        for (std::size_t i = 0; i < snapshot.state_count; ++i)
            fits = fits && writer.number(snapshot.state[i]);

        return done(fits, out, writer.size());
    }

    /// An `E` record's event; its words go into `words`. @throws std::runtime_error If malformed.
    static Event event(std::span<const std::uint8_t> bytes, std::span<std::uint32_t> words) {
        bayou::detail::PacketReader reader(body(bytes, event_kind));
        Event out;

        if (!reader.byte(out.code))
            throw std::runtime_error("malformed event record");

        out.words = rest(reader, words);
        return out;
    }

    /**
     * A `C` record's run: its firings go into `firings`, their words into `words`.
     * @throws std::runtime_error If malformed or larger than the spans.
     */
    static Run run(std::span<const std::uint8_t> bytes, std::span<Firing> firings, std::span<std::uint32_t> words) {
        bayou::detail::PacketReader reader(body(bytes, run_kind));
        Run out;
        std::uint8_t count = 0;
        bool ok = reader.number(out.clock) && reader.number(out.count) && reader.byte(count) && count <= firings.size() &&
                  out.count != 0 && count != 0;
        std::size_t used = 0;

        for (std::size_t i = 0; ok && i < count; ++i) {
            std::uint8_t length = 0;
            ok = reader.byte(firings[i].code) && reader.byte(length) && used + length <= words.size();

            for (std::size_t w = 0; ok && w < length; ++w)
                ok = reader.number(words[used + w]);

            if (!ok)
                break;

            firings[i].words = words.subspan(used, length);
            used += length;
        }

        if (!ok || !reader.done())
            throw std::runtime_error("malformed run record");

        out.firings = firings.first(count);
        return out;
    }

    /// An `N` record's notice; its data go into `words`. @throws std::runtime_error If malformed.
    static Notice notice(std::span<const std::uint8_t> bytes, std::span<std::uint32_t> words) {
        bayou::detail::PacketReader reader(body(bytes, notice_kind));
        Notice out;

        if (!reader.number(out.number) || !reader.byte(out.type) || !reader.number(out.game_time))
            throw std::runtime_error("malformed notice record");

        out.data = rest(reader, words);
        return out;
    }

    /// An `R` record's request (an outbox's, on any journal), without its handle. @throws std::runtime_error If
    /// malformed.
    template <class Request = Outbox::Request> static Request request(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, request_kind));
        std::uint32_t sequence = 0;
        std::uint8_t type = 0;
        std::array<std::uint32_t, max_record_bytes> words{};

        if (!reader.number(sequence) || !reader.byte(type))
            throw std::runtime_error("malformed request record");

        auto out = Request::make(type, rest(reader, words));

        if (!out)
            throw std::runtime_error("malformed request record");

        out->sequence = sequence;
        return *out;
    }

    /// A `P` record's snapshot. @throws std::runtime_error If malformed.
    static Snapshot snapshot(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, snapshot_kind));
        Snapshot out;
        std::uint8_t version = 0;
        bool ok = reader.byte(version) && version == snapshot_version && reader.number(out.next_sequence) &&
                  reader.number(out.notices) && reader.number(out.made) && reader.number(out.clock) &&
                  reader.byte(out.state_count) &&
                  out.state_count <= state_words;

        for (std::size_t i = 0; ok && i < out.state_count; ++i)
            ok = reader.number(out.state[i]);

        if (!ok || !reader.done())
            throw std::runtime_error("malformed device snapshot");

        return out;
    }

  private:
    static std::span<const std::uint8_t> done(bool fits, const Bytes& out, std::size_t size) {
        if (!fits)
            throw std::runtime_error("partial-root record exceeds its bound");

        return std::span(out).first(size);
    }

    static std::span<const std::uint8_t> body(std::span<const std::uint8_t> bytes, std::uint8_t kind) {
        if (bytes.empty() || bytes[0] != kind)
            throw std::runtime_error("unexpected partial-root journal record");

        return bytes.subspan(1);
    }

    static std::span<const std::uint32_t> rest(bayou::detail::PacketReader& reader, std::span<std::uint32_t> words) {
        std::size_t count = 0;

        while (!reader.done()) {
            if (count == words.size() || !reader.number(words[count++]))
                throw std::runtime_error("malformed partial-root journal record");
        }

        return words.first(count);
    }
};

} // namespace bricks::tet::partial
