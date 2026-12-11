#pragma once
#include "esp_err.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <span>
#include <vector>
using esp_partition_type_t = int;
using esp_partition_subtype_t = int;
struct esp_flash_t {};
struct esp_partition_t {
    esp_flash_t* flash_chip = nullptr;
    esp_partition_type_t type = 0;
    esp_partition_subtype_t subtype = 0;
    std::size_t address = 0;
    std::size_t size;
    char label[17] = "tet-simulated";
    bool encrypted = false;
    bool readonly = false;
    std::vector<std::uint8_t> bytes;
    int writes_until_failure = -1;
    int erases_until_failure = -1;
    std::size_t bytes_written = 0; ///< Bytes every successful write passed, to measure flash wear.
    mutable std::size_t reads = 0; ///< To measure what finding records costs.
    /// A power cut: once it returns true for a write's bytes, that write and every later one fail.
    std::function<bool(std::span<const std::uint8_t>)> cut_before;
    bool cut = false;
    explicit esp_partition_t(std::size_t capacity = 64 * 4096) : size(capacity), bytes(capacity, 0xFF) {}
};
inline esp_err_t esp_partition_read(const esp_partition_t* p, std::size_t offset, void* out, std::size_t size) {
    if (offset > p->size || size > p->size - offset)
        return ESP_FAIL;

    ++p->reads;
    std::memcpy(out, p->bytes.data() + offset, size);
    return ESP_OK;
}

inline esp_err_t esp_partition_write(const esp_partition_t* partition, std::size_t offset, const void* input,
                                     std::size_t size) {
    auto* p = const_cast<esp_partition_t*>(partition);
    if (p->readonly || offset > p->size || size > p->size - offset || p->writes_until_failure == 0)
        return ESP_FAIL;

    const auto* bytes = static_cast<const std::uint8_t*>(input);

    if (p->cut || (p->cut_before && p->cut_before({bytes, size}))) {
        p->cut = true;
        return ESP_FAIL;
    }

    if (p->writes_until_failure > 0)
        --p->writes_until_failure;

    p->bytes_written += size;
    for (std::size_t i = 0; i < size; ++i)
        p->bytes[offset + i] &= bytes[i];

    return ESP_OK;
}

inline esp_err_t esp_partition_erase_range(const esp_partition_t* partition, std::size_t offset, std::size_t size) {
    auto* p = const_cast<esp_partition_t*>(partition);
    if (p->readonly || offset % 4096 || size % 4096 || offset > p->size || size > p->size - offset ||
        p->erases_until_failure == 0)
        return ESP_FAIL;

    if (p->erases_until_failure > 0)
        --p->erases_until_failure;

    std::fill(p->bytes.begin() + offset, p->bytes.begin() + offset + size, 0xFF);
    return ESP_OK;
}
