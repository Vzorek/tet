#pragma once

#include "bricks/tet/bayou/card_report.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace bricks::tet::test {

/// A value of a test payload and its width in bytes.
struct Value {
    std::uint64_t value = 0;
    std::uint8_t width = 4;
};

/// Bytes `head`, then `values` at their widths, little endian, then zeros.
template <std::size_t Bytes>
std::array<std::uint8_t, Bytes> pack(std::initializer_list<std::uint8_t> head, std::initializer_list<Value> values) {
    std::array<std::uint8_t, Bytes> out{};
    std::size_t at = 0;

    for (const auto byte : head)
        out.at(at++) = byte;

    for (const auto& [value, width] : values) {
        for (std::size_t i = 0; i < width; ++i)
            out.at(at++) = static_cast<std::uint8_t>(value >> (8 * i));
    }

    return out;
}

/// `values` at their widths, little endian: a record's or a request's values.
inline std::vector<std::uint8_t> bytes(std::initializer_list<Value> values) {
    std::vector<std::uint8_t> out;

    for (const auto& [value, width] : values) {
        for (std::size_t i = 0; i < width; ++i)
            out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }

    return out;
}

/// A full root's event payload (tet/docs/state-layout.md#payloads): its code, the event mark, then its values.
template <class Payload> Payload event_payload(std::uint8_t code, std::initializer_list<Value> values = {}) {
    return pack<std::tuple_size_v<Payload>>({code, static_cast<std::uint8_t>(bayou::PayloadMark::Event)}, values);
}

} // namespace bricks::tet::test
