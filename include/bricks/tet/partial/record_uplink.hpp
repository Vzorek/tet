#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/radio/uplink.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A device's records sent to a full root in the default mode: every game record but a `P`, in journal order,
 * each one event of its `Uplink`.
 *
 * Each record sent has an upload number, counting the run's sent records from 1 with no gaps, so the root's cumulative
 * ack names a prefix of them. The records stay in flash: `appended` counts one more, `write` reads it back, and an ack
 * marks the acknowledged records synced, oldest first, so a power cut leaves the synced records a prefix and the rest
 * go out again after a restart. RAM holds only where the oldest unacknowledged record and the last one read are. A `P`
 * snapshot carries the count sent before it (`LocalRecords::Snapshot::uploads`), so the count survives reclaiming: as
 * the journal's `Records` policy, it releases a record that is acknowledged and older than the newest `P`, which boot
 * replays from (`discardable`). See tet/docs/neighborhood-interactions.md#the-device-records-and-the-outbox.
 */
template <chronicler::Journal Log>
class BasicRecordUplink final : public Airtime::Source,
                                public BasicDeviceJournal<Log>::Records,
                                private Uplink::Events {
  public:
    using DeviceJournal = BasicDeviceJournal<Log>;

    /// Each record the root acknowledged, oldest first.
    std::function<void(std::span<const std::uint8_t>)> on_acknowledged;

    /// Whether a record of `kind` is sent: a game record but a `P`.
    static bool sent(std::uint8_t kind) {
        return kind != LocalRecords::snapshot_kind && kind != DeviceJournal::start_kind &&
               kind != DeviceJournal::control_kind && kind != DeviceJournal::clock_kind &&
               kind != DeviceJournal::increment_kind;
    }

    /// Starts a run for `owner` from `journal`'s current run: the records it holds are made, the synced ones acked.
    void open(std::uint32_t run, DeviceId owner, DeviceJournal& journal) {
        m_journal = &journal;
        m_buffer.resize(journal.max_record_size() + 1);

        const auto unsynced = journal.log().get_unsynced();
        std::uint32_t present = 0, synced = 0, before = 0;
        std::optional<std::uint32_t> counted;
        m_oldest.reset();
        m_snapshot.reset();

        journal.records([&](const typename DeviceJournal::Entry& entry, std::span<const std::uint8_t> bytes,
                            std::size_t index) {
            if (bytes[0] == LocalRecords::snapshot_kind) {
                counted = LocalRecords::snapshot(bytes).uploads;
                before = present;
                m_snapshot = entry.handle.entry_id;
                return true;
            }

            ++present;

            if (!unsynced || index < *unsynced)
                ++synced;
            else if (!m_oldest)
                m_oldest = Place{.number = 0, .entry_id = entry.handle.entry_id};

            return true;
        });

        // Records synced before the newest snapshot may have been reclaimed; it counted them.
        const auto reclaimed = counted ? *counted - before : 0;
        m_made = reclaimed + present;

        if (m_oldest)
            m_oldest->number = reclaimed + synced + 1;

        m_cursor = m_oldest;
        m_uplink.open(run, owner, *this, reclaimed + synced);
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

    /// A `P` snapshot was journaled with id `entry_id`: boot replays from it.
    void snapshotted(std::uint32_t entry_id) {
        m_snapshot = entry_id;
    }

    /// A record acknowledged and older than the newest `P` may be overwritten.
    bool discardable(const typename DeviceJournal::Entry& entry, std::span<const std::uint8_t>) const override {
        const auto id = entry.handle.entry_id;
        return m_snapshot && id < *m_snapshot && (!m_oldest || id < m_oldest->entry_id);
    }

    /// Takes an ack frame; false if it is not one.
    bool receive(std::span<const std::uint8_t> bytes) {
        return m_uplink.receive(bytes);
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        return m_uplink.poll(now, output);
    }

    /// Records sent in this run, acknowledged or not.
    std::uint32_t made() const override {
        return m_made;
    }

    /// Records the root acknowledged.
    std::uint32_t acked() const {
        return m_uplink.acked();
    }

    /// Where to report a frame sent again because the last went unacknowledged.
    void report(FloodTtl& flood) {
        m_uplink.report(flood);
    }

  private:
    /// A sent record: its upload number and journal entry id.
    struct Place {
        std::uint32_t number = 0;
        std::uint32_t entry_id = 0;
    };

    DeviceJournal* m_journal = nullptr;
    Uplink m_uplink;
    std::uint32_t m_made = 0;
    std::optional<Place> m_oldest;         ///< The oldest record not acknowledged.
    std::optional<std::uint32_t> m_snapshot; ///< Entry id of the newest `P`.
    mutable std::optional<Place> m_cursor; ///< The record last read, where the next read starts.
    mutable std::vector<std::uint8_t> m_buffer;

    /**
     * Calls `visit(number, index, bytes)` for each sent record from `from` on, in order, until it returns false. Ids,
     * not indices, find it: reclaiming shifts the indices.
     */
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

    /// The run's index of the record with `entry_id`: entry ids grow with the index.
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

    /// Record `sequence` as an uplink event: its bytes.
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

    /// Marks the records up to `sequence` synced, oldest first.
    void acknowledged(std::uint32_t sequence) override {
        if (!m_oldest)
            return;

        std::optional<Place> next;

        scan(*m_oldest, [&](std::uint32_t number, std::size_t index, std::span<const std::uint8_t> bytes) {
            if (number > sequence) {
                next = Place{.number = number, .entry_id = m_journal->log().entry_id(index)};
                return false;
            }

            m_journal->log().mark_synced(index);

            if (on_acknowledged)
                on_acknowledged(bytes);

            return true;
        });

        m_oldest = next;
    }
};

using RecordUplink = BasicRecordUplink<chronicler::Chronicler>;

} // namespace bricks::tet::partial
