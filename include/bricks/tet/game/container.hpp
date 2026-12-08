#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

/**
 * Container fields of a class's local state (tet/docs/state-layout.md#containers): `capacity` elements of `bits` bits,
 * packed from bit 0 of the container's first byte, little endian, element 0 first. The all-ones pattern at the element
 * width marks an empty slot; elements fill the slots from index 0, so the size is the count of slots before the first
 * empty one. A freed slot, and the padding bits of the last byte, are ones. The build calls each function only on the
 * kinds it is for.
 */
namespace bricks::tet::bayou {

/// A ring drops its oldest element when full, a stack refuses an append, an array is always full.
enum class ContainerKind : std::uint8_t { Ring, Stack, Array };

struct ContainerLayout {
    ContainerKind kind = ContainerKind::Ring;
    std::uint8_t capacity = 0;
    std::uint8_t bits = 0; ///< 1 to 32 for numbers, 48 for device ids.
    std::uint8_t offset = 0;
    std::uint32_t min = 0;
    std::uint32_t fill = 0; ///< An array's every element at first.
    std::uint64_t max = 0;  ///< Below the all-ones pattern.

    std::size_t bytes() const {
        return (std::size_t{capacity} * bits + 7) / 8;
    }

    std::uint64_t empty() const {
        return (std::uint64_t{1} << bits) - 1;
    }
};

namespace container {

    inline std::uint64_t element(std::span<const std::uint8_t> state, const ContainerLayout& layout, std::size_t index) {
        const std::size_t first = std::size_t{layout.offset} * 8 + index * layout.bits;
        std::uint64_t value = 0;
        for (std::size_t bit = 0; bit < layout.bits; ++bit) {
            const auto at = first + bit;
            value |= std::uint64_t{(state[at / 8] >> (at % 8)) & 1u} << bit;
        }

        return value;
    }

    inline void store(std::span<std::uint8_t> state, const ContainerLayout& layout, std::size_t index, std::uint64_t value) {
        const std::size_t first = std::size_t{layout.offset} * 8 + index * layout.bits;
        for (std::size_t bit = 0; bit < layout.bits; ++bit) {
            const auto at = first + bit;
            const auto mask = static_cast<std::uint8_t>(1u << (at % 8));
            state[at / 8] = (value >> bit) & 1u ? state[at / 8] | mask : state[at / 8] & ~mask;
        }
    }

    inline std::size_t size(std::span<const std::uint8_t> state, const ContainerLayout& layout) {
        std::size_t count = 0;
        while (count < layout.capacity && element(state, layout, count) != layout.empty())
            ++count;

        return count;
    }

    inline bool has(std::span<const std::uint8_t> state, const ContainerLayout& layout, std::uint64_t value) {
        const auto count = size(state, layout);
        for (std::size_t i = 0; i < count; ++i) {
            if (element(state, layout, i) == value)
                return true;
        }

        return false;
    }

    /// A ring or stack empty, padding included; an array full of its `fill`.
    inline void clear(std::span<std::uint8_t> state, const ContainerLayout& layout) {
        std::fill_n(state.begin() + layout.offset, layout.bytes(), 0xff);
        for (std::size_t i = 0; layout.kind == ContainerKind::Array && i < layout.capacity; ++i)
            store(state, layout, i, layout.fill);
    }

    /// Appends `value`: false for a value out of range, or a full stack. A full ring drops its oldest element.
    inline bool append(std::span<std::uint8_t> state, const ContainerLayout& layout, std::uint64_t value) {
        const auto count = size(state, layout);
        if (value < layout.min || value > layout.max ||
            (count == layout.capacity && layout.kind == ContainerKind::Stack))
            return false;

        for (std::size_t i = 1; count == layout.capacity && i < count; ++i)
            store(state, layout, i - 1, element(state, layout, i));

        store(state, layout, std::min<std::size_t>(count, layout.capacity - 1), value);
        return true;
    }

    /// Drops the newest element: false when there is none.
    inline bool pop(std::span<std::uint8_t> state, const ContainerLayout& layout) {
        const auto count = size(state, layout);
        if (count == 0)
            return false;

        store(state, layout, count - 1, layout.empty());
        return true;
    }

    /// Sets an array's element `index`: false for an index past it or a value out of range.
    inline bool put(std::span<std::uint8_t> state, const ContainerLayout& layout, std::size_t index, std::uint64_t value) {
        if (index >= layout.capacity || value < layout.min || value > layout.max)
            return false;

        store(state, layout, index, value);
        return true;
    }

} // namespace container

} // namespace bricks::tet::bayou
