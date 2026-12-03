#pragma once

#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/journal.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::mini {

/**
 * @brief The root's append-only journal in a mini game: requests, root events and checkpoints, never discarded.
 *
 * A `Q` record is one request the root consumed (applied or refused), a `E` record one root event; each holds the LVar
 * values its rule read, whether it applied, the notification count after it and the notification it emitted, if any,
 * so the notification list is part of the journal. A `C` checkpoint follows every 32 of them. Recovery replays from the newest
 * checkpoint; a notice index keeps the record of every 16th notification for fetches. See
 * tet/docs/mini-root-games.md#4-root-runtime.
 */
class RootLog {
  public:
    static constexpr std::uint8_t request_kind = 'Q';
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t checkpoint_kind = 'C';
    static constexpr std::size_t checkpoint_every = 32;
    static constexpr std::size_t notice_stride = 16;
    static constexpr std::size_t max_record_bytes = 4000;

    /// An LVar value a rule read: the package's LVar slot and the value.
    struct Read {
        std::uint8_t slot = 0;
        std::uint32_t value = 0;
        bool operator==(const Read&) const = default;
    };

    struct Notice {
        std::uint32_t number = 0;
        std::uint8_t type = 0;
        std::vector<std::uint32_t> data{};
        bool operator==(const Notice&) const = default;
    };

    /// A `Q` or `E` record. `code` is the request type or the root event's code; `owner` and `sequence` only for `Q`.
    struct Record {
        std::uint8_t kind = request_kind;
        std::uint32_t owner = 0;
        std::uint32_t sequence = 0;
        std::uint8_t code = 0;
        std::vector<std::uint32_t> words{};
        std::vector<Read> reads{};
        bool applied = false;          ///< Whether its rule applied; a root event's always did.
        std::uint32_t notices = 0;     ///< Notifications emitted so far, this record's included.
        std::optional<Notice> emitted{}; ///< Its number is `notices`.
    };

    struct Checkpoint {
        std::vector<std::uint32_t> state{};
        std::vector<std::pair<std::uint32_t, std::uint32_t>> owners{}; ///< Per owner, the last request sequence applied.
        std::vector<Read> floors{};                                     ///< Per LVar slot, the largest value read.
        std::uint32_t notices = 0;
        std::uint32_t events = 0; ///< Root events applied; seeds their random captures.
    };

    RootLog(chronicler::Chronicler& log, chronicler::PartitionHandle flash) : m_journal(log, flash) {}

    /**
     * Rebuilds the notice index from every record, then calls `on_checkpoint(Checkpoint)` for the newest checkpoint and
     * `on_record(Record)` for each record after it.
     * @throws std::runtime_error If a record is malformed.
     */
    template <class OnCheckpoint, class OnRecord> void recover(OnCheckpoint&& on_checkpoint, OnRecord&& on_record) {
        const auto size = m_journal.size();
        std::optional<std::size_t> newest;
        m_index.clear();

        for (std::size_t i = 0; i < size; ++i) {
            const auto bytes = m_journal.at(i);

            if (bytes.empty())
                throw std::runtime_error("empty root journal record");

            if (bytes[0] == checkpoint_kind) {
                newest = i;
                continue;
            }

            index(i, decode_record(bytes));
        }

        m_since = 0;

        for (std::size_t i = newest.value_or(0); i < size; ++i) {
            const auto bytes = m_journal.at(i);

            if (bytes[0] == checkpoint_kind) {
                on_checkpoint(decode_checkpoint(bytes));
                m_since = 0;
                continue;
            }

            on_record(decode_record(bytes));
            ++m_since;
        }
    }

    /// Journals a record durably; false if the journal is full or the record exceeds `max_record_bytes`.
    bool append(const Record& record) {
        if (!write(encode(record)))
            return false;

        index(m_journal.size() - 1, record);
        ++m_since;
        return true;
    }

    /// Journals a checkpoint durably; false if the journal is full or the checkpoint exceeds `max_record_bytes`.
    bool checkpoint(const Checkpoint& checkpoint) {
        if (!write(encode(checkpoint)))
            return false;

        m_since = 0;
        return true;
    }

    /// Records since the newest checkpoint.
    std::size_t since() const {
        return m_since;
    }

    /// Notification `number`, read back from the record that emitted it.
    std::optional<Notice> notice(std::uint32_t number) const {
        const auto slot = number == 0 ? m_index.size() : (number - 1) / notice_stride;

        if (slot >= m_index.size())
            return std::nullopt;

        for (std::size_t i = m_index[slot]; i < m_journal.size(); ++i) {
            const auto bytes = m_journal.at(i);

            if (bytes[0] == checkpoint_kind)
                continue;

            const auto record = decode_record(bytes);

            if (record.emitted && record.notices == number)
                return record.emitted;

            if (record.notices > number)
                break;
        }

        return std::nullopt;
    }

  private:
    Journal m_journal;
    std::vector<std::uint32_t> m_index; ///< Record of notification 1, 17, 33, …
    std::size_t m_since = 0;

    void index(std::size_t position, const Record& record) {
        if (record.emitted && (record.notices - 1) % notice_stride == 0 && (record.notices - 1) / notice_stride == m_index.size())
            m_index.push_back(static_cast<std::uint32_t>(position));
    }

    bool write(const std::optional<std::vector<std::uint8_t>>& bytes) {
        if (!bytes || !m_journal.can_append(bytes->size()))
            return false;

        m_journal.append(*bytes);
        return true;
    }

    class Writer {
      public:
        Writer() : m_bytes(max_record_bytes), m_writer(m_bytes) {}

        bool byte(std::uint8_t value) {
            return m_ok = m_ok && m_writer.byte(value);
        }

        bool number(std::uint32_t value) {
            return m_ok = m_ok && m_writer.number(value);
        }

        /// A u8 count; more than 255 cannot be written.
        void count(std::size_t value) {
            byte(static_cast<std::uint8_t>(value));

            if (value > 255)
                m_ok = false;
        }

        void words(std::span<const std::uint32_t> values) {
            count(values.size());

            for (const auto value : values)
                number(value);
        }

        /// The bytes, or nothing if they exceed `max_record_bytes` or a count exceeds 255.
        std::optional<std::vector<std::uint8_t>> done() {
            if (!m_ok)
                return std::nullopt;

            m_bytes.resize(m_writer.size());
            return std::move(m_bytes);
        }

      private:
        std::vector<std::uint8_t> m_bytes;
        bayou::detail::PacketWriter m_writer;
        bool m_ok = true;
    };

    class Reader {
      public:
        explicit Reader(std::span<const std::uint8_t> bytes) : m_reader(bytes) {}

        std::uint8_t byte() {
            std::uint8_t out = 0;
            m_ok = m_ok && m_reader.byte(out);
            return out;
        }

        std::uint32_t number() {
            std::uint32_t out = 0;
            m_ok = m_ok && m_reader.number(out);
            return out;
        }

        std::vector<std::uint32_t> words() {
            std::vector<std::uint32_t> out(byte());

            for (auto& value : out)
                value = number();

            return out;
        }

        void finish() const {
            if (!m_ok || !m_reader.done())
                throw std::runtime_error("malformed root journal record");
        }

      private:
        bayou::detail::PacketReader m_reader;
        bool m_ok = true;
    };

    static constexpr std::uint8_t applied_flag = 1;
    static constexpr std::uint8_t emitted_flag = 2;

    static std::optional<std::vector<std::uint8_t>> encode(const Record& record) {
        Writer out;
        out.byte(record.kind);

        if (record.kind == request_kind) {
            out.number(record.owner);
            out.number(record.sequence);
        }

        out.byte(record.code);
        out.words(record.words);
        out.count(record.reads.size());

        for (const auto& read : record.reads) {
            out.byte(read.slot);
            out.number(read.value);
        }

        out.number(record.notices);
        out.byte((record.applied ? applied_flag : 0) | (record.emitted ? emitted_flag : 0));

        if (record.emitted) {
            out.byte(record.emitted->type);
            out.words(record.emitted->data);
        }

        return out.done();
    }

    static Record decode_record(std::span<const std::uint8_t> bytes) {
        Reader in(bytes);
        Record out{.kind = in.byte()};

        if (out.kind != request_kind && out.kind != event_kind)
            throw std::runtime_error("unknown root journal record");

        if (out.kind == request_kind) {
            out.owner = in.number();
            out.sequence = in.number();
        }

        out.code = in.byte();
        out.words = in.words();
        out.reads.resize(in.byte());

        for (auto& read : out.reads) {
            read.slot = in.byte();
            read.value = in.number();
        }

        out.notices = in.number();
        const auto flags = in.byte();
        out.applied = flags & applied_flag;

        if (flags & ~(applied_flag | emitted_flag))
            throw std::runtime_error("malformed root journal record");

        if (flags & emitted_flag) {
            out.emitted = Notice{.number = out.notices, .type = in.byte()};
            out.emitted->data = in.words();
        }

        in.finish();
        return out;
    }

    static std::optional<std::vector<std::uint8_t>> encode(const Checkpoint& checkpoint) {
        Writer out;
        out.byte(checkpoint_kind);
        out.words(checkpoint.state);
        out.number(static_cast<std::uint32_t>(checkpoint.owners.size()));

        for (const auto& [owner, sequence] : checkpoint.owners) {
            out.number(owner);
            out.number(sequence);
        }

        out.number(static_cast<std::uint32_t>(checkpoint.floors.size()));

        for (const auto& floor : checkpoint.floors) {
            out.byte(floor.slot);
            out.number(floor.value);
        }

        out.number(checkpoint.notices);
        out.number(checkpoint.events);
        return out.done();
    }

    static Checkpoint decode_checkpoint(std::span<const std::uint8_t> bytes) {
        Reader in(bytes.subspan(1));
        Checkpoint out{.state = in.words()};
        const auto owners = in.number();

        for (std::uint32_t i = 0; i < owners && i < 0x10000; ++i) {
            const auto owner = in.number();
            out.owners.emplace_back(owner, in.number());
        }

        const auto floors = in.number();

        for (std::uint32_t i = 0; i < floors && i < 256; ++i) {
            const auto slot = in.byte();
            out.floors.push_back({slot, in.number()});
        }

        out.notices = in.number();
        out.events = in.number();
        in.finish();
        return out;
    }
};

} // namespace bricks::tet::mini
