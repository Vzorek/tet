#pragma once

#include "bricks/tet/hardware.hpp"

#include "esp_partition.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bricks::tet {

/**
 * @brief Why the device stopped, kept across restarts on a small raw partition that `wipe` does not erase.
 *
 * Fixed-size records are written into erased flash in turn, each numbered one above the last. Once the log is full, the next
 * record erases the oldest flash sector and takes its place: those records are dropped, and `dropped` counts them from the
 * oldest number left. A record is written only when a hard error stops a session, at most once per session and code, and
 * writing allocates nothing. See docs/storage.md.
 */
class FailureLog {
  public:
    static constexpr std::size_t record_size = 64;
    static constexpr std::size_t sector_size = 4096;
    static constexpr std::size_t detail_size = record_size - 18;

    struct Failure {
        Error error{};
        std::uint64_t session = 0;
        std::uint32_t uptime_ms = 0;
        std::uint32_t number = 0;               ///< From 1, one more each record, across restarts.
        std::array<char, detail_size> detail{}; ///< The problem's first bytes, zero-padded.
    };

    /// Finds the newest record and the slot after it; reads only.
    explicit FailureLog(const esp_partition_t* partition)
        : m_partition(partition), m_slots(partition->size / record_size) {
        for (std::size_t slot = 0; slot < m_slots; ++slot) {
            const auto number = written(slot);

            if (number && *number >= m_number) {
                m_number = *number + 1;
                m_next = (slot + 1) % m_slots;
            }
        }
    }

    std::size_t capacity() const {
        return m_slots;
    }

    /// Slots written, torn ones included.
    std::size_t used() const {
        std::size_t out = 0;

        for (std::size_t slot = 0; slot < m_slots; ++slot)
            out += written(slot).has_value();

        return out;
    }

    /// Records overwritten since the partition was erased: the number of the oldest left, less one.
    std::uint32_t dropped() const {
        std::optional<std::uint32_t> oldest;

        for (std::size_t slot = 0; slot < m_slots; ++slot) {
            if (const auto number = written(slot); number && (!oldest || *number < *oldest))
                oldest = number;
        }

        return oldest ? *oldest - 1 : 0;
    }

    /**
     * Writes a failure, unless the newest record already holds this session and code (a cause that persists across
     * restarts is logged once). A full log first erases its oldest sector. False if the flash refused.
     */
    bool record(Error error, std::uint64_t session, std::uint32_t uptime_ms, std::string_view detail) {
        if (const auto last = newest(); last && last->error == error && last->session == session)
            return true;

        // The slots after the newest are free up to the sector that holds the oldest records.
        if (written(m_next) &&
            esp_partition_erase_range(m_partition, m_next / per_sector * sector_size, sector_size) != ESP_OK)
            return false;

        std::array<std::uint8_t, record_size> bytes;
        bytes.fill(0);
        bytes[1] = static_cast<std::uint8_t>(error);

        for (std::size_t i = 0; i < 8; ++i)
            bytes[2 + i] = static_cast<std::uint8_t>(session >> (8 * i));

        for (std::size_t i = 0; i < 4; ++i) {
            bytes[10 + i] = static_cast<std::uint8_t>(uptime_ms >> (8 * i));
            bytes[14 + i] = static_cast<std::uint8_t>(m_number >> (8 * i));
        }

        std::copy_n(detail.begin(), std::min(detail.size(), detail_size), bytes.begin() + 18);

        // The body first, then the commit byte: a power cut leaves a torn slot that reads as no failure.
        const auto offset = m_next * record_size;
        m_next = (m_next + 1) % m_slots;
        ++m_number;

        if (esp_partition_write(m_partition, offset + 1, bytes.data() + 1, record_size - 1) != ESP_OK)
            return false;

        return esp_partition_write(m_partition, offset, &committed, 1) == ESP_OK;
    }

    /// The newest committed failure.
    std::optional<Failure> newest() const {
        for (std::size_t back = 1; back <= m_slots; ++back) {
            if (auto failure = read((m_next + m_slots - back) % m_slots))
                return failure;
        }

        return std::nullopt;
    }

    /// Calls `visit(failure)` for each committed failure, oldest first.
    template <class Visit> void each(Visit&& visit) const {
        for (std::size_t i = 0; i < m_slots; ++i) {
            if (const auto failure = read((m_next + i) % m_slots))
                visit(*failure);
        }
    }

  private:
    static constexpr std::uint8_t committed = 0xA5;
    static constexpr std::size_t per_sector = sector_size / record_size;

    const esp_partition_t* m_partition;
    std::size_t m_slots;
    std::size_t m_next = 0;
    std::uint32_t m_number = 1; ///< The next record's.

    /// The number of the record in `slot`, committed or torn; none if the slot is erased.
    std::optional<std::uint32_t> written(std::size_t slot) const {
        std::array<std::uint8_t, record_size> bytes;
        esp_partition_read(m_partition, slot * record_size, bytes.data(), bytes.size());

        if (std::all_of(bytes.begin(), bytes.end(), [](std::uint8_t byte) { return byte == 0xFF; }))
            return std::nullopt;

        std::uint32_t number = 0;

        for (std::size_t i = 0; i < 4; ++i)
            number |= std::uint32_t{bytes[14 + i]} << (8 * i);

        return number;
    }

    std::optional<Failure> read(std::size_t slot) const {
        std::array<std::uint8_t, record_size> bytes;

        if (esp_partition_read(m_partition, slot * record_size, bytes.data(), bytes.size()) != ESP_OK ||
            bytes[0] != committed || bytes[1] > static_cast<std::uint8_t>(Error::Internal))
            return std::nullopt;

        Failure out{.error = static_cast<Error>(bytes[1])};

        for (std::size_t i = 0; i < 8; ++i)
            out.session |= std::uint64_t{bytes[2 + i]} << (8 * i);

        for (std::size_t i = 0; i < 4; ++i) {
            out.uptime_ms |= std::uint32_t{bytes[10 + i]} << (8 * i);
            out.number |= std::uint32_t{bytes[14 + i]} << (8 * i);
        }

        std::copy_n(bytes.begin() + 18, detail_size, out.detail.begin());
        return out;
    }
};

} // namespace bricks::tet
