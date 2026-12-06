#pragma once

#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/device_id.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <variant>

namespace bricks::tet::bayou {

template <std::size_t Words> using WordPayload = std::array<std::uint32_t, Words>;

/// One datagram: ESP-NOW v2's 1470-byte payload (`ESP_NOW_MAX_DATA_LEN_V2`) less disnet's `EspNow` header (source,
/// target, sequence: 16) and `Flood` header (TTL, origin: 7), `Flood<EspNow>::max_payload_size` on the firmware. Every
/// tet frame fits it (tet/docs/radio.md#the-datagram).
inline constexpr std::size_t max_datagram_bytes = 1447;

namespace detail {

class PacketWriter {
  public:
    explicit PacketWriter(std::span<std::uint8_t> bytes) : m_bytes(bytes) {}

    bool byte(std::uint8_t value) {
        if (m_offset == m_bytes.size())
            return false;

        m_bytes[m_offset++] = value;
        return true;
    }

    bool number(std::uint32_t value) {
        while (value >= 128) {
            if (!byte(static_cast<std::uint8_t>((value & 127) | 128)))
                return false;

            value >>= 7;
        }

        return byte(static_cast<std::uint8_t>(value));
    }

    /// A device id as its six bytes, the first most significant; false for one past 48 bits.
    bool id(DeviceId value) {
        if (value > max_device_id)
            return false;

        for (std::size_t i = device_id_bytes; i-- > 0;) {
            if (!byte(static_cast<std::uint8_t>(value >> (8 * i))))
                return false;
        }

        return true;
    }

    std::size_t size() const {
        return m_offset;
    }

  private:
    std::span<std::uint8_t> m_bytes;
    std::size_t m_offset = 0;
};

class PacketReader {
  public:
    explicit PacketReader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {}

    bool byte(std::uint8_t& value) {
        if (m_offset == m_bytes.size())
            return false;

        value = m_bytes[m_offset++];
        return true;
    }

    bool number(std::uint32_t& value) {
        value = 0;
        for (unsigned shift = 0; shift <= 28; shift += 7) {
            std::uint8_t data = 0;
            if (!byte(data) || (shift == 28 && data > 15))
                return false;

            const auto part = static_cast<std::uint32_t>(data & 127);
            value |= part << shift;
            if (data < 128)
                return shift == 0 || part != 0;
        }

        return false;
    }

    bool id(DeviceId& value) {
        value = 0;
        for (std::size_t i = 0; i < device_id_bytes; ++i) {
            std::uint8_t part = 0;
            if (!byte(part))
                return false;

            value = value << 8 | part;
        }

        return true;
    }

    bool done() const {
        return m_offset == m_bytes.size();
    }

    std::size_t remaining() const {
        return m_bytes.size() - m_offset;
    }

  private:
    std::span<const std::uint8_t> m_bytes;
    std::size_t m_offset = 0;
};

} // namespace detail

/**
 * One complete record per datagram. The supplied epoch and fixed template
 * parameters are part of the deployed game configuration. A compiled stable
 * descriptor can be recovered from the operation payload in that same game.
 */
template <std::size_t Members, std::size_t Words> class PacketCodec {
    static_assert(Members > 0 && Members <= 8);

  public:
    using Record = Operation<WordPayload<Words>, Members>;
    using Packet = std::variant<Progress<Members>, Record, Commit, Watermark>;
    using StableResolver = std::optional<StableContribution> (*)(const WordPayload<Words>&);

    /// Bytes of the varint of `value`.
    static constexpr std::size_t number_bytes(std::size_t value) {
        std::size_t bytes = 1;
        for (; value >= 128; value >>= 7)
            ++bytes;

        return bytes;
    }

    // Each number is at most five bytes. Include the most expensive stable
    // authorization, the sparse dependencies' mask, the payload's word count and the epoch header.
    static constexpr std::size_t max_operation_bytes =
        6 + 6 + 5 + 1 + 5 * Members + number_bytes(Words) + 5 * Words + 1 + 1 + 1 + 5 + 1 + 5 + 5 + 1;
    static constexpr std::size_t max_watermark_bytes = 1 + 5 + 1 + 5 + 5;
    static constexpr std::size_t max_commit_bytes = 1 + 5 + 5 + 1 + 5;
    static constexpr std::size_t max_progress_bytes = 6 + 5 + 10 * Members;
    static constexpr std::size_t max_packet_bytes = std::max(max_operation_bytes, max_progress_bytes);
    static_assert(max_packet_bytes <= max_datagram_bytes, "Bayou record exceeds one radio datagram");

    explicit constexpr PacketCodec(std::uint32_t epoch, StableResolver resolver = nullptr)
        : m_epoch(epoch), m_resolve_stable(resolver) {}

    template <class Value> std::optional<std::size_t> encode(const Value& value, std::span<std::uint8_t> output) const {
        detail::PacketWriter writer(output.first(std::min(output.size(), max_datagram_bytes)));
        if (!writer.byte(tag(value)) || !writer.number(m_epoch) || !write(writer, value))
            return std::nullopt;

        return writer.size();
    }

    std::optional<Packet> decode(std::span<const std::uint8_t> bytes) const {
        if (bytes.size() > max_packet_bytes)
            return std::nullopt;

        detail::PacketReader reader(bytes);
        std::uint8_t kind = 0;
        std::uint32_t epoch = 0;
        if (!reader.byte(kind) || !reader.number(epoch) || epoch != m_epoch)
            return std::nullopt;

        switch (kind) {
        case tag(Progress<Members>{}):
            return read_packet<Progress<Members>>(reader);
        case tag(Record{}):
            return read_packet<Record>(reader);
        case tag(Commit{}):
            return read_packet<Commit>(reader);
        case tag(Watermark{}):
            return read_packet<Watermark>(reader);
        default:
            return std::nullopt;
        }
    }

  private:
    static constexpr std::uint8_t tag(const Progress<Members>&) {
        return 0xb0;
    }

    static constexpr std::uint8_t tag(const Record&) {
        return 0xb1;
    }

    static constexpr std::uint8_t tag(const Commit&) {
        return 0xb2;
    }

    static constexpr std::uint8_t tag(const Watermark&) {
        return 0xb3;
    }

    std::uint32_t m_epoch;
    StableResolver m_resolve_stable;

    static bool write_id(detail::PacketWriter& writer, OperationId id) {
        return id.origin < Members && id.sequence != 0 && writer.byte(id.origin) && writer.number(id.sequence);
    }

    static bool read_id(detail::PacketReader& reader, OperationId& id) {
        return reader.byte(id.origin) && id.origin < Members && reader.number(id.sequence) && id.sequence != 0;
    }

    static bool write(detail::PacketWriter& writer, const Progress<Members>& value) {
        if (!writer.number(value.committed))
            return false;

        for (std::size_t i = 0; i < Members; ++i)
            if (!writer.number(value.received[i]) || !writer.number(value.sealed[i]))
                return false;

        return true;
    }

    static bool read(detail::PacketReader& reader, Progress<Members>& value) {
        if (!reader.number(value.committed))
            return false;

        for (std::size_t i = 0; i < Members; ++i)
            if (!reader.number(value.received[i]) || !reader.number(value.sealed[i]))
                return false;

        return true;
    }

    static bool write_stable(detail::PacketWriter& writer, const StableContribution& stable) {
        if (!writer.byte(static_cast<std::uint8_t>(stable.authorization)))
            return false;

        if (stable.authorization == Authorization::None)
            return false;

        if (stable.target == no_target || !writer.byte(stable.target) || !writer.number(stable.value))
            return false;

        if (stable.authorization == Authorization::Unconditional)
            return stable.threshold == no_target && stable.threshold_value == 0 && stable.requires_id == OperationId{};

        if (stable.authorization != Authorization::Stable)
            return false;

        if (!writer.byte(stable.threshold))
            return false;

        if (stable.threshold == no_target) {
            if (stable.threshold_value != 0 || stable.requires_id.sequence == 0)
                return false;

        } else if (!writer.number(stable.threshold_value))
            return false;

        if (!writer.number(stable.requires_id.sequence))
            return false;

        if (stable.requires_id.sequence == 0)
            return stable.requires_id.origin == 0;

        return stable.requires_id.origin < Members && writer.byte(stable.requires_id.origin);
    }

    static bool read_stable(detail::PacketReader& reader, StableContribution& stable) {
        std::uint8_t authorization = 0;
        if (!reader.byte(authorization) || authorization > static_cast<std::uint8_t>(Authorization::Stable))
            return false;

        stable.authorization = static_cast<Authorization>(authorization);
        if (stable.authorization == Authorization::None)
            return false;

        if (!reader.byte(stable.target) || stable.target == no_target || !reader.number(stable.value))
            return false;

        if (stable.authorization == Authorization::Unconditional)
            return true;

        if (!reader.byte(stable.threshold))
            return false;

        if (stable.threshold != no_target && !reader.number(stable.threshold_value))
            return false;

        if (!reader.number(stable.requires_id.sequence))
            return false;

        if (stable.requires_id.sequence == 0)
            return stable.threshold != no_target;

        return reader.byte(stable.requires_id.origin) && stable.requires_id.origin < Members;
    }

    bool write(detail::PacketWriter& writer, const Record& value) const {
        if (!write_id(writer, value.id) || value.timestamp == 0 || !writer.number(value.timestamp))
            return false;

        std::uint8_t mask = 0;
        for (std::size_t i = 0; i < Members; ++i)
            if (value.dependencies[i] != 0)
                mask |= static_cast<std::uint8_t>(1u << i);

        if (!writer.byte(mask))
            return false;

        for (const auto dependency : value.dependencies)
            if (dependency != 0 && !writer.number(dependency))
                return false;

        // The payload as long as its content: its words up to the last that is not zero.
        std::size_t words = value.payload.size();
        while (words > 0 && value.payload[words - 1] == 0)
            --words;

        if (!writer.number(static_cast<std::uint32_t>(words)))
            return false;

        for (std::size_t i = 0; i < words; ++i)
            if (!writer.number(value.payload[i]))
                return false;

        if (m_resolve_stable) {
            const auto stable = m_resolve_stable(value.payload);
            if (!stable || *stable != value.stable)
                return false;

            return writer.byte(*stable == StableContribution{} ? 0 : 2);
        }

        if (value.stable == StableContribution{})
            return writer.byte(0);

        return writer.byte(1) && write_stable(writer, value.stable);
    }

    bool read(detail::PacketReader& reader, Record& value) const {
        if (!read_id(reader, value.id) || !reader.number(value.timestamp) || value.timestamp == 0)
            return false;

        std::uint8_t mask = 0;
        if (!reader.byte(mask) || (mask >> Members) != 0)
            return false;

        for (std::size_t i = 0; i < Members; ++i)
            if ((mask & (1u << i)) != 0 && (!reader.number(value.dependencies[i]) || value.dependencies[i] == 0))
                return false;

        // The words after those it carries are zero; a last word of zero is not the shortest encoding.
        std::uint32_t words = 0;
        if (!reader.number(words) || words > Words)
            return false;

        for (std::size_t i = 0; i < words; ++i)
            if (!reader.number(value.payload[i]))
                return false;

        if (words > 0 && value.payload[words - 1] == 0)
            return false;

        std::uint8_t mode = 0;
        if (!reader.byte(mode))
            return false;

        switch (mode) {
        case 0:
            break;
        case 1:
            if (!read_stable(reader, value.stable))
                return false;

            break;
        case 2: {
            if (!m_resolve_stable)
                return false;

            const auto stable = m_resolve_stable(value.payload);
            if (!stable || *stable == StableContribution{})
                return false;

            value.stable = *stable;
            return true;
        }

        default:
            return false;
        }

        if (!m_resolve_stable)
            return true;

        const auto stable = m_resolve_stable(value.payload);
        return stable && *stable == value.stable;
    }

    /// A discarded commit sets the origin byte's top bit, a dropped one the next, so neither costs a byte more than a
    /// kept one.
    static constexpr std::uint8_t discarded_bit = 0x80;
    static constexpr std::uint8_t dropped_bit = 0x40;
    static_assert(Members < dropped_bit);

    static bool write(detail::PacketWriter& writer, const Commit& value) {
        const auto origin = static_cast<std::uint8_t>(value.id.origin | (value.discarded ? discarded_bit : 0) |
                                                      (value.dropped ? dropped_bit : 0));
        return value.position < std::numeric_limits<std::uint32_t>::max() && writer.number(value.position) &&
               value.id.origin < Members && value.id.sequence != 0 && writer.byte(origin) &&
               writer.number(value.id.sequence);
    }

    static bool read(detail::PacketReader& reader, Commit& value) {
        std::uint8_t origin = 0;
        if (!reader.number(value.position) || value.position == std::numeric_limits<std::uint32_t>::max() ||
            !reader.byte(origin))
            return false;

        value.discarded = (origin & discarded_bit) != 0;
        value.dropped = (origin & dropped_bit) != 0;
        value.id.origin = static_cast<Origin>(origin & ~(discarded_bit | dropped_bit));
        return value.id.origin < Members && reader.number(value.id.sequence) && value.id.sequence != 0;
    }

    static bool write(detail::PacketWriter& writer, const Watermark& value) {
        return value.origin < Members && value.timestamp != 0 && writer.byte(value.origin) &&
               writer.number(value.sequence) && writer.number(value.timestamp);
    }

    static bool read(detail::PacketReader& reader, Watermark& value) {
        return reader.byte(value.origin) && value.origin < Members && reader.number(value.sequence) &&
               reader.number(value.timestamp) && value.timestamp != 0;
    }

    template <class Value> std::optional<Packet> read_packet(detail::PacketReader& reader) const {
        Value value{};
        if (!read(reader, value) || !reader.done())
            return std::nullopt;

        return Packet{value};
    }
};

} // namespace bricks::tet::bayou
