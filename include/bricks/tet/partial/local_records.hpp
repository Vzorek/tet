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
 * @brief A device's records in the device journal: `E` events, `N` notices applied, `R` requests and `P` snapshots.
 *
 * An `E` holds an event's code and recorded words, an `N` a notice's number, type, the device's game time when it
 * applied it, and its data; neither carries a word count, their words run to the record's end. An `R` holds one
 * request (sequence, type, data) and is the only record pushed with `should_sync`. A `P` holds the device's own play
 * (counters and state words, no LVar table). See tet/docs/partial-root-games.md#local-state-and-journal.
 */
struct LocalRecords {
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t notice_kind = 'N';
    static constexpr std::uint8_t request_kind = 'R';
    static constexpr std::uint8_t snapshot_kind = 'P';
    static constexpr std::uint8_t snapshot_version = 1;
    static constexpr std::size_t state_words = 64;
    static constexpr std::size_t max_record_bytes = frame_bytes;
    /// Kind, sequence, type, then the data as they travel.
    static constexpr std::size_t max_request_bytes = 1 + 5 + 1 + Outbox::max_data_bytes;
    /// Kind, version, four counters, a count and 64 state words.
    static constexpr std::size_t max_snapshot_bytes = 2 + 4 * 5 + 1 + state_words * 5;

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

    struct Snapshot {
        std::uint32_t next_sequence = 1; ///< The next local event's sequence.
        std::uint32_t notices = 0;       ///< Notices applied.
        std::uint32_t made = 0;          ///< Requests made.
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
                    writer.number(snapshot.made) && writer.byte(snapshot.state_count);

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
                  reader.number(out.notices) && reader.number(out.made) && reader.byte(out.state_count) &&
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
