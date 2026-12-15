#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/radio/uplink.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's game records but `P`, `H`, `W` and `A`, sent to a full root from flash in journal order, numbered from 1
 * for a cumulative ack. A transaction's part is one record, its ending, so the root sees it whole.
 * See docs/storage.md. A device with nothing to send still
 * sends the root a sign of life now and then (docs/radio.md).
 */
template <chronicler::Journal Log>
class BasicRecordUplink final : public Airtime::Source,
                                public BasicDeviceJournal<Log>::Records,
                                private Uplink::Events {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;

    /// After a frame, a sign of life is due in at least this, and at most as much longer, at random.
    static constexpr std::uint32_t alive_ms = 180'000;
    static constexpr std::uint32_t alive_spread_ms = 60'000;

    static bool sent(std::uint8_t kind) {
        return kind != LocalRecords::snapshot_kind && kind != LocalRecords::held_kind &&
               kind != LocalRecords::write_kind &&
               kind != LocalRecords::answer_kind && kind != DeviceJournal::start_kind &&
               kind != DeviceJournal::control_kind && kind != DeviceJournal::clock_kind &&
               kind != DeviceJournal::increment_kind && kind != DeviceJournal::admission_kind;
    }

    /// Starts a session for `owner` from `journal`'s current session: the records it holds are made, the synced ones acked.
    /// `random` spreads the devices' signs of life. `epoch` is the owner number the root admitted it with; until it has
    /// one (0), nothing is sent.
    void open(std::uint32_t session, DeviceId owner, DeviceJournal& journal, std::uint64_t random,
              std::uint32_t epoch = 0) {
        m_journal = &journal;
        m_buffer.resize(journal.max_record_size() + 1);

        const auto unsynced = journal.log().get_unsynced();
        std::uint32_t present = 0, synced = 0, before = 0;
        std::optional<std::uint32_t> uploads;
        std::optional<std::pair<std::uint32_t, shared::WriteNumber>> answer; ///< The first page's entry id, and its counter.
        m_oldest.reset();
        m_snapshot.reset();
        m_answer = 0;
        m_counted = 0;
        m_owner = owner;

        journal.records([&](const typename DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes,
                            std::size_t index) {
            if (bytes[0] == LocalRecords::snapshot_kind) {
                uploads = LocalRecords::snapshot_uploads(bytes);
                before = present;
                m_snapshot = entry.handle.entry_id;
                return true;
            }

            // An answer's pages are consecutive records: it counts from its first once its last is there.
            if (bytes[0] == LocalRecords::answer_kind) {
                const auto page = LocalRecords::answer(bytes);

                if (page.page == 0)
                    answer = {entry.handle.entry_id, 0};

                if (answer)
                    answer->second = std::max(answer->second, page.answer.counted(owner));

                if (answer && page.page + 1 == page.pages)
                    answered(answer->first, answer->second);
            }

            if (!sent(bytes[0]))
                return true;

            ++present;

            if (!unsynced || index < *unsynced)
                ++synced;
            else if (!m_oldest)
                m_oldest = Place{.number = 0, .entry_id = entry.handle.entry_id};

            return true;
        });

        const auto reclaimed = uploads ? *uploads - before : 0;
        m_made = reclaimed + present;

        if (m_oldest)
            m_oldest->number = reclaimed + synced + 1;

        m_cursor = m_oldest;
        m_uplink.open(session, owner, *this, reclaimed + synced, epoch, true);
        m_alive_ms.reset();
        m_random = static_cast<std::uint32_t>(random);
    }

    /// The root admitted this device, again or for the first time, as owner `epoch`.
    void readmitted(std::uint32_t epoch) {
        m_uplink.readmitted(epoch);
    }

    void close() {
        m_uplink.close();
        m_journal = nullptr;
    }

    /// A record to send was journaled with id `entry_id`.
    void appended(std::uint32_t entry_id) {
        ++m_made;

        if (!m_oldest)
            m_oldest = Place{.number = m_made, .entry_id = entry_id};

        m_uplink.sooner();
    }

    void snapshotted(std::uint32_t entry_id) {
        m_snapshot = entry_id;
    }

    /// An `A` was journaled, which says that the root has counted this device's writes up to `counted`.
    void answered(std::uint32_t entry_id, shared::WriteNumber counted) {
        m_answer = entry_id;
        m_counted = counted;
    }

    /// A record acknowledged and older than the newest `P` may be overwritten; so may a `W` older than it which the
    /// newest `A` says the root has counted, and every other `A`.
    bool discardable(const typename DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes) const override {
        const auto id = entry.handle.entry_id;

        if (bytes[0] == LocalRecords::answer_kind)
            return id < m_answer;

        if (!m_snapshot || id >= *m_snapshot)
            return false;

        if (bytes[0] == LocalRecords::write_kind)
            return LocalRecords::write(bytes, m_owner).number <= m_counted;

        return (!m_oldest || id < m_oldest->entry_id);
    }

    bool receive(std::span<const std::uint8_t> bytes) {
        return m_uplink.receive(bytes);
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        auto frame = m_uplink.poll(now, output);

        if (!frame && m_alive_ms && now >= *m_alive_ms)
            frame = m_uplink.alive(output);

        if (frame || !m_alive_ms) {
            m_random = m_random * 1'664'525 + 1'013'904'223; // Numerical Recipes' generator; its high bits are good.
            m_alive_ms = now + alive_ms + (m_random >> 16) % alive_spread_ms;
        }

        return frame;
    }

    /// Records journaled to be sent in this session.
    std::uint32_t journaled() const {
        return m_made;
    }

    std::uint32_t made() const override {
        return m_made;
    }

    std::uint32_t acked() const {
        return m_uplink.acked();
    }

    /// Lets shared values go first (`Uplink::give_way`).
    void give_way(bool on) {
        m_uplink.give_way(on);
    }

    /// Where to report a frame sent again because the last went unacknowledged.
    void report(FloodTtl& flood) {
        m_uplink.report(flood);
    }

  private:
    struct Place {
        std::uint32_t number = 0;
        std::uint32_t entry_id = 0;
    };

    DeviceJournal* m_journal = nullptr;
    DeviceId m_owner = 0;
    Uplink m_uplink;
    std::uint32_t m_made = 0;
    std::optional<std::uint64_t> m_alive_ms; ///< When a sign of life is due.
    std::uint32_t m_random = 0;
    std::optional<Place> m_oldest;         ///< The oldest record not acknowledged.
    std::optional<std::uint32_t> m_snapshot; ///< Entry id of the newest `P`.
    std::uint32_t m_answer = 0;  ///< Entry id of the first `A` of the newest answer,
    shared::WriteNumber m_counted = 0; ///< and how many of this device's writes it says are counted.
    mutable std::optional<Place> m_cursor; ///< The record last read, where the next read starts.
    mutable std::vector<std::uint8_t> m_buffer;

    /// Calls `visit(number, index, bytes)` for each record from `from` on until it returns false; ids find it.
    template <class Visit> void scan(const Place& from, Visit&& visit) const {
        auto& log = m_journal->log();
        auto number = from.number;

        for (auto i = position(from.entry_id); i < log.size(); ++i) {
            const auto size = log.read(i, m_buffer);

            if (size == 0 || !sent(m_buffer[0]))
                continue;

            if (!visit(number, i, std::span<const std::uint8_t>(m_buffer).first(size)))
                return;

            ++number;
        }
    }

    std::size_t position(std::uint32_t entry_id) const {
        auto& log = m_journal->log();
        std::size_t low = 0, high = log.size();

        while (low < high) {
            const auto middle = low + (high - low) / 2;

            if (log.entry_id(middle) < entry_id)
                low = middle + 1;
            else
                high = middle;
        }

        return low;
    }

    std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
        if (!m_journal || !m_oldest || sequence < m_oldest->number)
            return std::nullopt;

        if (!m_cursor || m_cursor->number > sequence || m_cursor->number < m_oldest->number)
            m_cursor = m_oldest;

        std::optional<std::size_t> out;

        scan(*m_cursor, [&](std::uint32_t number, std::size_t index, std::span<const std::uint8_t> bytes) {
            if (number < sequence)
                return true;

            m_cursor = Place{.number = number, .entry_id = m_journal->log().entry_id(index)};

            if (bytes.size() <= output.size()) {
                std::ranges::copy(bytes, output.begin());
                out = bytes.size();
            }

            return false;
        });

        return out;
    }

    void acknowledged(std::uint32_t sequence) override {
        if (!m_oldest)
            return;

        std::optional<Place> next;

        scan(*m_oldest, [&](std::uint32_t number, std::size_t index, std::span<const std::uint8_t>) {
            if (number > sequence) {
                next = Place{.number = number, .entry_id = m_journal->log().entry_id(index)};
                return false;
            }

            m_journal->log().mark_synced(index);
            return true;
        });

        m_oldest = next;
    }
};

using RecordUplink = BasicRecordUplink<chronicler::Chronicler>;

} // namespace bricks::tet::partial
