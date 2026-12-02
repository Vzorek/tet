#pragma once

#include "bricks/tet/engine.hpp"
#include "bricks/tet/envelope.hpp"
#include "bricks/tet/journal.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/run_control.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet {

/**
 * @brief One device's replica of the game state.
 *
 * Journals each batch before committing it, pushes local ones, and rebuilds state from the journal on boot.
 */
class Runner {
  public:
    /**
     * @brief Outcome of receiving a gossiped batch.
     */
    enum class Receive {
        Accepted,
        Duplicate,
        Rejected,
    };

    std::function<void(const std::vector<std::uint8_t>&)> send; ///< Broadcasts a packet; may be empty.
    std::uint64_t _sequence = 0;                                ///< Last local batch sequence.
    std::set<Envelope::Id> _seen;
    bool _faulted = false; ///< Set after a journal write failure.
    std::size_t _recovery_batches = 0;
    bool _recovered_checkpoint = false;
    std::uint64_t _latest_time = 0; ///< Latest event time known, counted or not.

    /**
     * @brief Create the engine and recover state from the journal.
     * @param storage Journal of this device.
     * @param run_id Game run identity.
     * @param definition_id Game definition identity.
     * @param writer_id Stable identity of this device.
     * @param code Bundled JavaScript for this device.
     * @param configuration Device configuration JSON.
     * @param role Device class the code must register.
     * @param limit Largest packet the transport can carry.
     * @param paused_events Whether events made during a pause count.
     * @param timeline When the run was running, as far as this device knows.
     */
    Runner(Journal& storage, std::uint64_t run_id, std::uint64_t definition_id, std::uint64_t writer_id,
           const std::string& code, const std::string& configuration, const std::string& role, std::size_t limit,
           Package::PausedEvents paused_events, Timeline timeline = {})
        : m_engine(code, configuration, role), m_journal(storage), m_run(run_id), m_definition(definition_id),
          m_writer(writer_id), m_packet_limit(limit), m_discards(paused_events == Package::PausedEvents::Discard),
          m_timeline(std::move(timeline)) {
        recover();
    }

    /**
     * @brief Replay the journal from the newest valid checkpoint.
     */
    void recover() {
        m_engine.reset();
        _seen.clear();
        m_records.clear();
        _sequence = 0;
        _recovery_batches = 0;
        _recovered_checkpoint = false;
        _latest_time = 0;

        const auto count = m_journal.size();
        const auto start = index_journal();

        for (std::size_t i = start; i < count; ++i) {
            const auto record = decode(m_journal.at(i));

            if (record.kind == Envelope::Kind::Modifications)
                replay_batch(record);
            else if (i == start)
                restore_checkpoint(record);
        }
    }

    /**
     * @brief Learn when the run was running. May retract events made during a pause.
     */
    void set_timeline(Timeline timeline) {
        if (timeline == m_timeline)
            return;

        m_timeline = std::move(timeline);

        if (m_discards)
            recover();
    }

    /**
     * @brief Handle a local hardware event: run the handler, journal, commit, broadcast.
     * @param time Game clock, or 0 if unknown.
     * @throws std::runtime_error On handler or journal failure.
     */
    void input(const std::string& hardware_event, std::uint64_t time = 0) {
        if (_faulted)
            throw std::runtime_error("runner requires recovery after storage failure");

        auto modifications = m_engine.prepare(hardware_event, m_writer, m_discards);

        if (modifications.empty())
            return;

        if (_sequence == std::numeric_limits<std::uint64_t>::max())
            throw std::runtime_error("modification sequence exhausted");

        const Envelope record{.kind = Envelope::Kind::Modifications,
                              .run = m_run,
                              .definition = m_definition,
                              .origin = m_writer,
                              .sequence = _sequence + 1,
                              .schema = m_engine.schema_id(),
                              .modifications = std::move(modifications),
                              .seen = {},
                              .time = time};
        const auto bytes = encode(record);

        if (bytes.size() > m_packet_limit)
            throw std::runtime_error("handler batch exceeds transport payload");

        auto next = m_engine.stage(record.modifications, record.time);
        auto next_seen = _seen;
        next_seen.emplace(m_writer, record.sequence);

        append_or_fault(bytes);
        m_records[{m_writer, record.sequence}] = m_journal.size() - 1;
        _latest_time = std::max(_latest_time, record.time);

        if (counts(record))
            m_engine.commit(std::move(next));

        _seen.swap(next_seen);
        _sequence = record.sequence;

        if (send)
            send(bytes);
    }

    /**
     * @brief Handle a gossiped batch.
     * @param bytes Encoded Envelope.
     * @throws std::runtime_error Only if writing the journal fails.
     */
    Receive receive(std::span<const std::uint8_t> bytes) {
        if (_faulted || bytes.size() > m_packet_limit)
            return Receive::Rejected;

        Envelope record;
        std::vector<Engine::Field> next;
        try {
            record = decode(bytes);

            if (!is_acceptable(record))
                return Receive::Rejected;

            if (_seen.contains({record.origin, record.sequence}))
                return classify_known(record, bytes);

            if (record.origin == m_writer)
                return Receive::Rejected;

            next = m_engine.stage(record.modifications, record.time);
        } catch (const std::exception&) {
            return Receive::Rejected;
        }

        auto next_seen = _seen;
        next_seen.emplace(record.origin, record.sequence);

        append_or_fault(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
        m_records[{record.origin, record.sequence}] = m_journal.size() - 1;
        _latest_time = std::max(_latest_time, record.time);

        if (counts(record))
            m_engine.commit(std::move(next));

        _seen.swap(next_seen);
        return Receive::Accepted;
    }

    /**
     * @brief A journaled batch, or nothing if it is not held.
     */
    std::vector<std::uint8_t> find(const Envelope::Id& id) const {
        const auto it = m_records.find(id);
        return it == m_records.end() ? std::vector<std::uint8_t>{} : m_journal.at(it->second);
    }

    /**
     * @brief Journal a snapshot of the current state.
     */
    void checkpoint() {
        if (_faulted)
            throw std::runtime_error("runner requires recovery");

        Envelope record{.kind = Envelope::Kind::Checkpoint,
                        .run = m_run,
                        .definition = m_definition,
                        .origin = m_writer,
                        .sequence = _sequence,
                        .schema = m_engine.schema_id(),
                        .modifications = {},
                        .seen = _seen,
                        .time = _latest_time,
                        .boundaries = static_cast<std::uint16_t>(m_timeline._boundaries.size())};

        for (const auto& [modification, time] : m_engine.snapshot()) {
            record.modifications.push_back(modification);
            record.times.push_back(time);
        }

        append_or_fault(encode(record));
    }

    /**
     * @brief Render the device output from the current state.
     * @param now Game clock.
     */
    std::string render(bool paused = false, std::uint64_t now = 0) {
        return m_engine.render(paused, m_timeline, now);
    }

  private:
    Engine m_engine;
    Journal& m_journal;
    std::uint64_t m_run;
    std::uint64_t m_definition;
    std::uint64_t m_writer;
    std::size_t m_packet_limit;
    std::map<Envelope::Id, std::size_t> m_records; ///< Journal index of every batch.
    bool m_discards;
    Timeline m_timeline;

    /// Index every batch, and find the record that recovery starts from.
    std::size_t index_journal() {
        std::size_t start = 0;

        for (std::size_t i = 0; i < m_journal.size(); ++i) {
            const auto record = decode(m_journal.at(i));

            if (record.run != m_run || record.definition != m_definition || record.schema != m_engine.schema_id())
                throw std::runtime_error("journal belongs to another game run/definition");

            if (record.kind == Envelope::Kind::Modifications)
                m_records[{record.origin, record.sequence}] = i;
            else if (is_usable(record))
                start = i;
        }

        return start;
    }

    /// A boundary learned later, at or before an event the checkpoint covers, may change what counts.
    bool is_usable(const Envelope& checkpoint) const {
        const auto& boundaries = m_timeline._boundaries;
        return !m_discards || checkpoint.boundaries >= boundaries.size() ||
               boundaries[checkpoint.boundaries] > checkpoint.time;
    }

    bool counts(const Envelope& batch) const {
        return !m_discards || m_timeline.running_at(batch.time);
    }

    void restore_checkpoint(const Envelope& record) {
        if (record.origin != m_writer)
            throw std::runtime_error("checkpoint belongs to another device");

        for (std::size_t i = 0; i < record.modifications.size(); ++i)
            m_engine.commit(m_engine.stage({record.modifications[i]}, record.times[i]));

        _seen = record.seen;
        _sequence = record.sequence;
        _latest_time = record.time;
        _recovered_checkpoint = true;
    }

    void replay_batch(const Envelope& record) {
        if (record.sequence == 0)
            throw std::runtime_error("invalid journal modification identity");

        if (!has_valid_writers(record))
            throw std::runtime_error("invalid modification writer");

        if (counts(record))
            m_engine.commit(m_engine.stage(record.modifications, record.time));

        _latest_time = std::max(_latest_time, record.time);
        _seen.emplace(record.origin, record.sequence);

        if (record.origin == m_writer)
            _sequence = std::max(_sequence, record.sequence);

        ++_recovery_batches;
    }

    /// Amounts can be discarded one by one, which totals cannot; so each game uses only one of them.
    bool has_valid_writers(const Envelope& record) const {
        const auto kind = m_discards ? Modification::Kind::Add : Modification::Kind::Counter;

        return std::all_of(record.modifications.begin(), record.modifications.end(), [&](const Modification& m) {
            return (!m.has_writer() || m.writer == record.origin) && (!m.is_counter() || m.kind == kind);
        });
    }

    bool is_acceptable(const Envelope& record) const {
        return record.kind == Envelope::Kind::Modifications && record.run == m_run &&
               record.definition == m_definition && record.schema == m_engine.schema_id() && record.sequence != 0 &&
               !record.modifications.empty() && has_valid_writers(record);
    }

    // A known identity is a duplicate only if byte-identical to the journaled batch.
    Receive classify_known(const Envelope& record, std::span<const std::uint8_t> bytes) const {
        const auto previous = find({record.origin, record.sequence});
        const bool identical = std::equal(bytes.begin(), bytes.end(), previous.begin(), previous.end());
        return identical ? Receive::Duplicate : Receive::Rejected;
    }

    void append_or_fault(const std::vector<std::uint8_t>& bytes) {
        try {
            m_journal.append(bytes);
        } catch (...) {
            _faulted = true;
            throw;
        }
    }
};

} // namespace bricks::tet
