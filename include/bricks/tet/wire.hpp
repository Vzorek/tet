#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet::detail {

/**
 * @brief Append an unsigned integer, little endian.
 */
inline void put(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

/**
 * @brief Bounds-checked little-endian reader.
 */
struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset = 0;

    std::size_t remaining() const {
        return bytes.size() - offset;
    }

    /**
     * @throws std::runtime_error On truncated input.
     */
    std::uint64_t get(unsigned width) {
        if (remaining() < width)
            throw std::runtime_error("truncated Tet data");

        std::uint64_t value = 0;

        for (unsigned i = 0; i < width; ++i)
            value |= static_cast<std::uint64_t>(bytes[offset++]) << (8 * i);

        return value;
    }

    /**
     * @brief Read a string prefixed by its length in `width` bytes.
     * @throws std::runtime_error On truncated input.
     */
    std::string get_string(unsigned width) {
        const auto size = get(width);

        if (remaining() < size)
            throw std::runtime_error("truncated Tet data");

        std::string out(reinterpret_cast<const char*>(bytes.data() + offset), size);
        offset += size;

        return out;
    }
};

} // namespace bricks::tet::detail
