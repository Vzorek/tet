#pragma once

#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/transactions.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's records in the device journal: `E` events, `B` events that begin a transaction, `C` merged runs of
 * tick firings, `L` timeline events applied, `A` a responder's answer to a transaction's offer, `O` an initiator's
 * outcome of one, `F` a responder's close of one, `D` a boot that abandoned the open transactions, `R` requests and `P`
 * snapshots.
 *
 * An `E` holds an event's code and recorded words, an `L` a timeline event's number, type, the device's game time when
 * it applied it, and its data; neither carries a word count, their words run to the record's end. A `B` is an `E` that
 * also names the transaction its event begins, after the code: type, the event's sequence, counterpart and a u8 count of
 * data words. A `C` holds the session clock when it closed (it is a clock save), the periods it merged and one period's
 * firings, each a code, a word count and its recorded words. An `A` holds the offer (initiator, sequence, type, give-up
 * time), the verdict, the responder's own give-up time and the rule's words (the data, then the physical values it
 * read); an `O` the initiator's sequence and its `Ending`; an `F` the transaction and its `Ending`; a `D` only its kind.
 * So the records that open and end escrows (`B`, `A`, `O`, `F`, `D`) name them without replaying an event, and a boot
 * finds the escrows open at a `P` from the records before it. An `R` holds one request (sequence, type, data) and is
 * the only record pushed with `should_sync`. A `P` holds the device's own play (counters, the newest `C`'s clock and
 * state words: the apparent state, with no transaction tables, which are RAM only, and no LVar table). See
 * tet/docs/partial-root-games.md#local-state-and-journal, tet/docs/neighborhood-interactions.md#tick-merging and
 * #the-transaction-protocol.
 */
struct LocalRecords {
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t timeline_event_kind = 'L';
    static constexpr std::uint8_t request_kind = 'R';
    static constexpr std::uint8_t snapshot_kind = 'P';
    static constexpr std::uint8_t run_kind = 'C';
    static constexpr std::uint8_t answer_kind = 'A';
    static constexpr std::uint8_t outcome_kind = 'O';
    static constexpr std::uint8_t close_kind = 'F';
    static constexpr std::uint8_t abandon_kind = 'D';
    static constexpr std::uint8_t begin_kind = 'B';
    static constexpr std::uint8_t snapshot_version = 4;
    static constexpr std::size_t state_words = 64;
    /// A record holds what one datagram carries; Chronicler's records may be larger (about 4 KiB on 4 KiB sectors).
    static constexpr std::size_t max_record_bytes = frame_bytes;
    /// Words one record decodes to after its fixed fields; `device_limits::record_words`, which the build checks.
    static constexpr std::size_t max_record_words = bayou::device_limits::record_words;
    /// Kind, sequence, type, then the data as they travel.
    static constexpr std::size_t max_request_bytes = 1 + 5 + 1 + Outbox::max_data_bytes;
    /// Kind, version, five counters, the clock, a count and 64 state words.
    static constexpr std::size_t max_snapshot_bytes = 2 + 6 * 5 + 1 + state_words * 5;
    /// One record's bytes: the largest of a frame's and a snapshot's.
    static constexpr std::size_t buffer_bytes = std::max(max_record_bytes, max_snapshot_bytes);

    /// The transaction an event begins, as its escrow names it.
    struct Begin {
        std::uint8_t type = 0;
        std::uint32_t sequence = 0; ///< The event's own sequence, which names the transaction.
        std::uint32_t counterpart = 0;
        std::span<const std::uint32_t> data{};
    };

    /// An `E` record, or a `B` record when the event begins a transaction.
    struct Event {
        std::uint8_t code = 0;
        std::span<const std::uint32_t> words{};
        std::optional<Begin> begin{};
    };

    struct TimelineEvent {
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

    /// A responder's answer to an offer: accepted or why not, and the words its rule ran with.
    struct Answer {
        std::uint32_t initiator = 0;
        std::uint32_t sequence = 0;
        std::uint8_t type = 0;
        std::uint32_t give_up = 0;  ///< The offer's: the initiator's game time to give up.
        Verdict verdict = Verdict::Accepted;
        std::uint32_t deadline = 0; ///< The responder's game time to give up its escrow.
        std::span<const std::uint32_t> words{};
    };

    /// How an initiator's transaction `sequence` ended.
    struct Outcome {
        std::uint32_t sequence = 0;
        Ending ending = Ending::Settled;
    };

    /// How a responder's escrow of transaction (`initiator`, `sequence`) ended.
    struct Close {
        std::uint32_t initiator = 0;
        std::uint32_t sequence = 0;
        Ending ending = Ending::Settled;
    };

    struct Snapshot {
        std::uint32_t next_sequence = 1; ///< The next local event's sequence.
        std::uint32_t timeline_events = 0; ///< Timeline events applied.
        std::uint32_t made = 0;          ///< Requests made.
        std::uint32_t clock = 0;         ///< The newest `C` record's clock before it, 0 if none.
        std::uint32_t exchanges = 0;     ///< `A`, `O` and `F` records applied.
        std::uint8_t state_count = 0;
        std::array<std::uint32_t, state_words> state{};
    };

    using Bytes = std::array<std::uint8_t, buffer_bytes>;

    /// An event's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const Event& event, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        bool fits = writer.byte(event.begin ? begin_kind : event_kind) && writer.byte(event.code);

        if (const auto& begin = event.begin) {
            fits = fits && begin->data.size() <= 255 && writer.byte(begin->type) && writer.number(begin->sequence) &&
                   writer.number(begin->counterpart) && writer.byte(static_cast<std::uint8_t>(begin->data.size()));

            for (const auto word : begin->data)
                fits = fits && writer.number(word);
        }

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

    /// An answer's bytes, into `out`; nothing if it exceeds one frame.
    static std::optional<std::span<const std::uint8_t>> encode(const Answer& answer, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        bool fits = writer.byte(answer_kind) && writer.number(answer.initiator) && writer.number(answer.sequence) &&
                    writer.byte(answer.type) && writer.number(answer.give_up) &&
                    writer.byte(static_cast<std::uint8_t>(answer.verdict)) && writer.number(answer.deadline);

        for (const auto word : answer.words)
            fits = fits && writer.number(word);

        if (!fits)
            return std::nullopt;

        return std::span<const std::uint8_t>(out).first(writer.size());
    }

    static std::span<const std::uint8_t> encode(const Outcome& outcome, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        const auto fits = writer.byte(outcome_kind) && writer.number(outcome.sequence) &&
                          writer.byte(static_cast<std::uint8_t>(outcome.ending));
        return done(fits, out, writer.size());
    }

    static std::span<const std::uint8_t> encode(const Close& close, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        const auto fits = writer.byte(close_kind) && writer.number(close.initiator) && writer.number(close.sequence) &&
                          writer.byte(static_cast<std::uint8_t>(close.ending));
        return done(fits, out, writer.size());
    }

    /// A timeline event's bytes, into `out`. @throws std::runtime_error If it exceeds one frame.
    static std::span<const std::uint8_t> encode(const TimelineEvent& timeline_event, Bytes& out) {
        bayou::detail::PacketWriter writer{std::span(out).first(max_record_bytes)};
        bool fits = writer.byte(timeline_event_kind) && writer.number(timeline_event.number) &&
                    writer.byte(timeline_event.type) && writer.number(timeline_event.game_time);

        for (const auto word : timeline_event.data)
            fits = fits && writer.number(word);

        return done(fits, out, writer.size());
    }

    /// A request's bytes, into `out`.
    template <class Request> static std::span<const std::uint8_t> encode(const Request& request, Bytes& out) {
        bayou::detail::PacketWriter writer(out);
        bool fits = writer.byte(request_kind) && writer.number(request.sequence) && writer.byte(request.type);

        for (const auto byte : request.data)
            fits = fits && writer.byte(byte);

        return done(fits, out, writer.size());
    }

    /// A snapshot's bytes, into `out`; nothing if they exceed it.
    static std::optional<std::span<const std::uint8_t>> encode(const Snapshot& snapshot, std::span<std::uint8_t> out) {
        bayou::detail::PacketWriter writer(out);
        bool fits = writer.byte(snapshot_kind) && writer.byte(snapshot_version) &&
                    writer.number(snapshot.next_sequence) && writer.number(snapshot.timeline_events) &&
                    writer.number(snapshot.made) && writer.number(snapshot.clock) &&
                    writer.number(snapshot.exchanges) && writer.byte(snapshot.state_count);

        for (std::size_t i = 0; i < snapshot.state_count; ++i)
            fits = fits && writer.number(snapshot.state[i]);

        if (!fits)
            return std::nullopt;

        return std::span<const std::uint8_t>(out).first(writer.size());
    }

    /**
     * An `E` or `B` record's event; a `B`'s transaction data go into `data`, the words into `words`.
     * @throws std::runtime_error If malformed.
     */
    static Event event(std::span<const std::uint8_t> bytes, std::span<std::uint32_t> words,
                       std::span<std::uint32_t> data = {}) {
        const auto begins = !bytes.empty() && bytes[0] == begin_kind;
        bayou::detail::PacketReader reader(body(bytes, begins ? begin_kind : event_kind));
        Event out;

        if (!reader.byte(out.code))
            throw std::runtime_error("malformed event record");

        if (begins) {
            Begin begin;
            std::uint8_t count = 0;

            if (!reader.byte(begin.type) || !reader.number(begin.sequence) || !reader.number(begin.counterpart) ||
                !reader.byte(count) || count > data.size())
                throw std::runtime_error("malformed begin record");

            for (std::size_t i = 0; i < count; ++i) {
                if (!reader.number(data[i]))
                    throw std::runtime_error("malformed begin record");
            }

            begin.data = data.first(count);
            out.begin = begin;
        }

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

    /// An `A` record's answer; its words go into `words`. @throws std::runtime_error If malformed.
    static Answer answer(std::span<const std::uint8_t> bytes, std::span<std::uint32_t> words) {
        bayou::detail::PacketReader reader(body(bytes, answer_kind));
        Answer out;
        std::uint8_t verdict = 0;

        if (!reader.number(out.initiator) || !reader.number(out.sequence) || !reader.byte(out.type) ||
            !reader.number(out.give_up) || !reader.byte(verdict) ||
            verdict > static_cast<std::uint8_t>(Verdict::Late) || !reader.number(out.deadline))
            throw std::runtime_error("malformed answer record");

        out.verdict = static_cast<Verdict>(verdict);
        out.words = rest(reader, words);
        return out;
    }

    /// An `O` record's outcome. @throws std::runtime_error If malformed.
    static Outcome outcome(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, outcome_kind));
        Outcome out;
        std::uint8_t ending = 0;

        if (!reader.number(out.sequence) || !reader.byte(ending) || ending > 3 || !reader.done())
            throw std::runtime_error("malformed outcome record");

        out.ending = static_cast<Ending>(ending);
        return out;
    }

    /// An `F` record's close. @throws std::runtime_error If malformed.
    static Close close(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, close_kind));
        Close out;
        std::uint8_t ending = 0;

        if (!reader.number(out.initiator) || !reader.number(out.sequence) || !reader.byte(ending) || ending > 3 ||
            !reader.done())
            throw std::runtime_error("malformed close record");

        out.ending = static_cast<Ending>(ending);
        return out;
    }

    /// An `L` record's timeline event; its data go into `words`. @throws std::runtime_error If malformed.
    static TimelineEvent timeline_event(std::span<const std::uint8_t> bytes, std::span<std::uint32_t> words) {
        bayou::detail::PacketReader reader(body(bytes, timeline_event_kind));
        TimelineEvent out;

        if (!reader.number(out.number) || !reader.byte(out.type) || !reader.number(out.game_time))
            throw std::runtime_error("malformed timeline event record");

        out.data = rest(reader, words);
        return out;
    }

    /// An `R` record's request (an outbox's, on any journal), without its handle. @throws std::runtime_error If
    /// malformed.
    template <class Request = Outbox::Request> static Request request(std::span<const std::uint8_t> bytes) {
        bayou::detail::PacketReader reader(body(bytes, request_kind));
        std::uint32_t sequence = 0;
        std::uint8_t type = 0;
        std::array<std::uint32_t, max_record_words> words{};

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
                  reader.number(out.timeline_events) && reader.number(out.made) && reader.number(out.clock) &&
                  reader.number(out.exchanges) && reader.byte(out.state_count) && out.state_count <= state_words;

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
