#pragma once

// Keep the regular fake partition and override only its two mutation functions.
#define esp_partition_write original_partition_write
#define esp_partition_erase_range original_partition_erase_range
#include "../../host_flash/esp_partition.h"
#undef esp_partition_write
#undef esp_partition_erase_range

#include <cstdlib>

inline std::size_t injected_prefix(const char* variable, std::size_t size) {
    const auto* setting = std::getenv(variable);
    return setting ? std::min<std::size_t>(size, std::strtoul(setting, nullptr, 10)) : 0;
}

inline esp_err_t esp_partition_write(const esp_partition_t* partition, std::size_t offset, const void* input,
                                     std::size_t size) {
    if (partition->writes_until_failure != 0)
        return original_partition_write(partition, offset, input, size);

    if (partition->readonly || offset > partition->size || size > partition->size - offset)
        return ESP_FAIL;

    auto& bytes = const_cast<esp_partition_t*>(partition)->bytes;
    const auto* source = static_cast<const std::uint8_t*>(input);
    const auto prefix = injected_prefix("BAYOU_TORN_WRITE", size);
    for (std::size_t i = 0; i < prefix; ++i)
        bytes[offset + i] &= source[i];

    return ESP_FAIL;
}

inline esp_err_t esp_partition_erase_range(const esp_partition_t* partition, std::size_t offset, std::size_t size) {
    if (partition->erases_until_failure != 0)
        return original_partition_erase_range(partition, offset, size);

    if (partition->readonly || offset % 4096 || size % 4096 || offset > partition->size ||
        size > partition->size - offset)
        return ESP_FAIL;

    auto& bytes = const_cast<esp_partition_t*>(partition)->bytes;
    const auto prefix = injected_prefix("BAYOU_TORN_ERASE", size);
    std::fill_n(bytes.begin() + offset, prefix, 0xFF);
    return ESP_FAIL;
}
