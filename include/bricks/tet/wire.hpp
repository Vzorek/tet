#pragma once

#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet::detail {

/// `value` in hexadecimal, at least `digits` long.
inline std::string hex_number(std::uint64_t value, int digits = 1) {
    char text[17];
    std::snprintf(text, sizeof(text), "%0*llx", digits, static_cast<unsigned long long>(value));
    return text;
}

/**
 * @brief Append an unsigned integer, little endian.
 */
inline void put(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

/**
 * @brief Append a string prefixed by its length in `width` bytes.
 * @throws std::runtime_error If it is too long.
 */
inline void put_string(std::vector<std::uint8_t>& out, const std::string& text, unsigned width) {
    if (text.size() >> (8 * width) != 0)
        throw std::runtime_error("string too long");

    put(out, text.size(), width);
    out.insert(out.end(), text.begin(), text.end());
}

/**
 * @brief Append a 16-bit element count.
 * @throws std::runtime_error If it is too large.
 */
inline void put_count(std::vector<std::uint8_t>& out, std::size_t count) {
    if (count > 0xFFFF)
        throw std::runtime_error("list too long");

    put(out, count, 2);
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
