#pragma once

#include "bricks/tet/bayou_journal.hpp"
#include "bricks/tet/mini/frames.hpp"
#include "bricks/tet/mini/lvar_table.hpp"
#include "bricks/tet/mini/outbox.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::mini {

/**
 * @brief A board's durable journal in a mini game: its events and the notices it applied, after a checkpoint.
 *
 * Records are framed in `BayouJournal`. An `E` record holds an event's code and recorded words, an `N` record a
 * notice's number, type, the board's game time when it applied it, and its data. A checkpoint holds the counters, the
 * class state words (scalar fields and its own LVar components), the LVar table and the outbox; acks are not
 * journaled. See tet/docs/mini-root-games.md#local-state-and-journal.
 */
class LocalLog {
  public:
    static constexpr std::uint8_t event_kind = 'E';
    static constexpr std::uint8_t notice_kind = 'N';
    static constexpr std::uint8_t checkpoint_version = 1;
    static constexpr std::size_t state_words = 64;
    static constexpr std::size_t max_record_bytes = frame_bytes;
    /// Header, 64 state words, 256 LVar entries, 8 requests at their largest.
    static constexpr std::size_t max_checkpoint_bytes = (1 + 4 * 5) + (1 + state_words * 5) +
                                                        (2 + LvarTable::capacity * (owner_bytes + 1 + 5)) +
                                                        (1 + Outbox::capacity * (5 + 3 + Outbox::max_data_bytes));
    static_assert(max_checkpoint_bytes <= 4079 - 7, "a checkpoint fits one Chronicler record");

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

    /// What a checkpoint holds; large, so a board keeps one and reuses it.
    struct Checkpoint {
        std::uint32_t next_sequence = 1; ///< The next local event's sequence.
        std::uint32_t notices = 0;       ///< Notices applied.
        std::uint32_t made = 0;          ///< Requests made.
        std::uint32_t acked = 0;         ///< Requests the root had acknowledged.
        std::uint8_t state_count = 0;
        std::array<std::uint32_t, state_words> state{};
        std::uint16_t lvar_count = 0;
        std::array<LvarTable::Entry, LvarTable::capacity> lvars{};
        std::uint8_t outbox_count = 0;
        std::array<Outbox::Request, Outbox::capacity> outbox{};
    };

    explicit LocalLog(chronicler::Chronicler& log) : m_journal(log, {max_record_bytes, max_checkpoint_bytes}) {}

    /**
     * Streams the newest checkpoint into `checkpoint` and calls `on_checkpoint()`, then each later record:
     * `on_event(Event)` and `on_notice(Notice)`. A fresh log calls none of them.
     * @throws std::runtime_error If a record is malformed.
     */
    template <class OnCheckpoint, class OnEvent, class OnNotice>
    void recover(Checkpoint& checkpoint, OnCheckpoint&& on_checkpoint, OnEvent&& on_event, OnNotice&& on_notice) {
        m_journal.recover([&](bool is_checkpoint, std::span<const std::uint8_t> bytes) {
            if (is_checkpoint) {
                decode(bytes, checkpoint);
                on_checkpoint();
                m_records = 0;
                return;
            }

            std::array<std::uint32_t, max_record_bytes> words{};
            bayou::detail::PacketReader reader(bytes.subspan(std::min<std::size_t>(bytes.size(), 1)));
            ++m_records;

            if (bytes.empty())
                throw std::runtime_error("empty mini journal record");

            if (bytes[0] == event_kind) {
                std::uint8_t code = 0;

                if (!reader.byte(code))
                    throw std::runtime_error("malformed event record");

                on_event(Event{.code = code, .words = rest(reader, words)});
                return;
            }

            Notice notice;

            if (bytes[0] != notice_kind || !reader.number(notice.number) || !reader.byte(notice.type) ||
                !reader.number(notice.game_time))
                throw std::runtime_error("malformed notice record");

            notice.data = rest(reader, words);
            on_notice(notice);
        });
    }

    /// Journals an event durably. @throws BayouJournal::CapacityError If the log is full: checkpoint, then retry.
    void append(const Event& event) {
        std::array<std::uint8_t, max_record_bytes> bytes{};
        bayou::detail::PacketWriter writer(bytes);
        bool fits = writer.byte(event_kind) && writer.byte(event.code);

        for (const auto word : event.words)
            fits = fits && writer.number(word);

        write(fits, bytes, writer.size());
    }

    /// Journals an applied notice durably. @throws BayouJournal::CapacityError If the log is full.
    void append(const Notice& notice) {
        std::array<std::uint8_t, max_record_bytes> bytes{};
        bayou::detail::PacketWriter writer(bytes);
        bool fits = writer.byte(notice_kind) && writer.number(notice.number) && writer.byte(notice.type) &&
                    writer.number(notice.game_time);

        for (const auto word : notice.data)
            fits = fits && writer.number(word);

        write(fits, bytes, writer.size());
    }

    /// Writes a checkpoint, which supersedes every earlier record.
    void checkpoint(const Checkpoint& checkpoint) {
        std::vector<std::uint8_t> bytes(max_checkpoint_bytes);
        bayou::detail::PacketWriter writer(bytes);
        bool fits = writer.byte(checkpoint_version) && writer.number(checkpoint.next_sequence) &&
                    writer.number(checkpoint.notices) && writer.number(checkpoint.made) &&
                    writer.number(checkpoint.acked) && writer.byte(checkpoint.state_count);

        for (std::size_t i = 0; i < checkpoint.state_count; ++i)
            fits = fits && writer.number(checkpoint.state[i]);

        fits = fits && writer.number(checkpoint.lvar_count);

        for (std::size_t i = 0; i < checkpoint.lvar_count; ++i) {
            const auto& entry = checkpoint.lvars[i];
            fits = fits && writer.number(entry.owner) && writer.byte(entry.slot) && writer.number(entry.value);
        }

        fits = fits && writer.byte(checkpoint.outbox_count);

        for (std::size_t i = 0; i < checkpoint.outbox_count; ++i) {
            const auto& request = checkpoint.outbox[i];
            fits = fits && writer.number(request.sequence) && writer.byte(request.type) &&
                   writer.byte(request.words) && writer.byte(request.bytes);

            for (std::size_t j = 0; j < request.bytes; ++j)
                fits = fits && writer.byte(request.data[j]);
        }

        if (!fits)
            throw std::runtime_error("mini checkpoint exceeds its bound");

        m_journal.checkpoint(std::span(bytes).first(writer.size()));
        m_records = 0;
    }

    /// Records since the last checkpoint.
    std::size_t records() const {
        return m_records;
    }

  private:
    BayouJournal m_journal;
    std::size_t m_records = 0;

    void write(bool fits, std::span<const std::uint8_t> bytes, std::size_t size) {
        if (!fits)
            throw std::runtime_error("mini record exceeds one frame");

        m_journal.append(bytes.first(size));
        ++m_records;
    }

    static std::span<const std::uint32_t> rest(bayou::detail::PacketReader& reader,
                                               std::span<std::uint32_t> words) {
        std::size_t count = 0;

        while (!reader.done()) {
            if (count == words.size() || !reader.number(words[count++]))
                throw std::runtime_error("malformed mini journal record");
        }

        return words.first(count);
    }

    static void decode(std::span<const std::uint8_t> bytes, Checkpoint& out) {
        bayou::detail::PacketReader reader(bytes);
        std::uint8_t version = 0;
        std::uint32_t count = 0;
        bool ok = reader.byte(version) && version == checkpoint_version && reader.number(out.next_sequence) &&
                  reader.number(out.notices) && reader.number(out.made) && reader.number(out.acked) &&
                  reader.byte(out.state_count) && out.state_count <= state_words;

        for (std::size_t i = 0; ok && i < out.state_count; ++i)
            ok = reader.number(out.state[i]);

        ok = ok && reader.number(count) && count <= LvarTable::capacity;
        out.lvar_count = static_cast<std::uint16_t>(count);

        for (std::size_t i = 0; ok && i < out.lvar_count; ++i) {
            auto& entry = out.lvars[i];
            ok = reader.number(entry.owner) && reader.byte(entry.slot) && reader.number(entry.value);
        }

        ok = ok && reader.byte(out.outbox_count) && out.outbox_count <= Outbox::capacity;

        for (std::size_t i = 0; ok && i < out.outbox_count; ++i) {
            auto& request = out.outbox[i];
            ok = reader.number(request.sequence) && reader.byte(request.type) && reader.byte(request.words) &&
                 reader.byte(request.bytes) && request.bytes <= Outbox::max_data_bytes;

            for (std::size_t j = 0; ok && j < request.bytes; ++j)
                ok = reader.byte(request.data[j]);
        }

        if (!ok || !reader.done())
            throw std::runtime_error("malformed mini checkpoint");
    }
};

} // namespace bricks::tet::mini
