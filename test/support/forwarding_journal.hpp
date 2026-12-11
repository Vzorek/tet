#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/chronicler/journal.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace bricks::tet::test {

/**
 * @brief A `chronicler::Journal` that is not `Chronicler`: it forwards the concept's API, and only that, to one.
 *
 * Code that reaches past the concept fails to compile against it; tests that run on it show the device journal and
 * the partial-root runtime need nothing else. See the journal of Chronicler, in bricks.
 */
class ForwardingJournal {
  public:
    using Partition = chronicler::PartitionHandle;
    using EntryHandle = chronicler::Chronicler::EntryHandle;
    using IterationEntry = chronicler::Chronicler::IterationEntry;
    using IterationScope = chronicler::Chronicler::IterationScope;
    using IterationOrder = chronicler::Chronicler::IterationOrder;
    using IterateCallback = chronicler::Chronicler::IterateCallback;

    static std::optional<ForwardingJournal> load(Partition partition, std::uint8_t session, bool dispose) {
        auto log = chronicler::Chronicler::load(partition, session, dispose);

        if (!log)
            return std::nullopt;

        return ForwardingJournal(std::move(*log));
    }

    static ForwardingJournal create(Partition partition, std::uint8_t session, bool dispose) {
        return ForwardingJournal(chronicler::Chronicler::create(partition, session, dispose));
    }

    static std::size_t data_sector_count(Partition partition) {
        return chronicler::Chronicler::data_sector_count(partition);
    }

    std::optional<EntryHandle> push_preserving(std::span<const std::uint8_t> bytes, bool should_sync,
                                               std::size_t reserve, IterateCallback may_discard, void* context) {
        return m_log.push_preserving(bytes, should_sync, reserve, may_discard, context);
    }

    std::size_t iterate(IterateCallback callback, void* context, IterationScope scope, IterationOrder order) const {
        return m_log.iterate(callback, context, scope, order);
    }

    bool mark_synced(EntryHandle handle) {
        return m_log.mark_synced(handle);
    }

    void mark_synced(std::size_t index) {
        m_log.mark_synced(index);
    }

    bool is_synced(std::size_t index) const {
        return m_log.is_synced(index);
    }

    std::optional<std::size_t> get_unsynced() const {
        return m_log.get_unsynced();
    }

    std::size_t read(std::size_t index, std::span<std::uint8_t> out) const {
        return m_log.read(index, out);
    }

    std::uint32_t entry_id(std::size_t index) const {
        return m_log.entry_id(index);
    }

    std::uint8_t session_id() const {
        return m_log.session_id();
    }

    std::size_t size() const {
        return m_log.size();
    }

    std::size_t max_record_size() const {
        return m_log.max_record_size();
    }

  private:
    explicit ForwardingJournal(chronicler::Chronicler log) : m_log(std::move(log)) {}

    chronicler::Chronicler m_log;
};

static_assert(chronicler::Journal<ForwardingJournal>);

} // namespace bricks::tet::test
