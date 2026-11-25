#pragma once

#include "bricks/chronicler.hpp"

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace bricks::tet {

/**
 * @brief Append-only record log on top of Chronicler.
 *
 * Keeps the full history: appends fail instead of overwriting old records.
 */
class Journal {
  public:
    using Geometry = chronicler::detail::Geometry;

    Journal(chronicler::Chronicler& storage, chronicler::PartitionHandle flash) : m_log(storage), m_partition(flash) {}

    /**
     * @brief Number of records.
     */
    std::size_t size() const {
        return m_log.size();
    }

    /**
     * @brief Read one record.
     * @throws std::runtime_error On a short read.
     */
    std::vector<std::uint8_t> at(std::size_t index) const {
        std::vector<std::uint8_t> bytes(m_log.entry_size(index));

        if (m_log.read(index, bytes) != bytes.size())
            throw std::runtime_error("short journal read");

        return bytes;
    }

    /**
     * @brief Read all records. For diagnostics and tests.
     */
    std::vector<std::vector<std::uint8_t>> records() const {
        return m_log.map_entries(
            [](const auto&, auto bytes) { return std::vector<std::uint8_t>(bytes.begin(), bytes.end()); });
    }

    /**
     * @brief Append a record and sync it to flash.
     * @throws std::runtime_error If the record is too large or the journal is full.
     */
    void append(const std::vector<std::uint8_t>& record) {
        if (!fits_in_sector(record.size()))
            throw std::runtime_error("journal record exceeds sector capacity");

        const Geometry geometry(m_partition);
        const auto metadata = chronicler::detail::Metadata::load(geometry, m_partition);

        if (!metadata || metadata->has_wrapped())
            throw std::runtime_error("journal history is not intact");

        const auto head = chronicler::detail::DataSector::load(geometry, m_partition, metadata->head());
        const auto used = chronicler::detail::collect_used_sector_indices(*metadata, geometry).size();

        if (!head.can_append(record.size()) && used >= geometry.data_sector_count)
            throw std::runtime_error("journal full; refusing to discard history");

        m_log.push(record, true);
    }

  private:
    chronicler::Chronicler& m_log;
    chronicler::PartitionHandle m_partition;

    bool fits_in_sector(std::size_t size) const {
        const auto capacity = m_partition.sector_size() - Geometry::sector_header_size;
        return size != 0 && size <= Geometry::max_entry_size && size + Geometry::record_overhead <= capacity;
    }
};

} // namespace bricks::tet
