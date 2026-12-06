#pragma once

#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/device_id.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <variant>

namespace bricks::tet::bayou {

/// One datagram: ESP-NOW v2's 1470-byte payload (`ESP_NOW_MAX_DATA_LEN_V2`) less disnet's `EspNow` header (source,
/// target, sequence: 16) and `Flood` header (TTL, origin: 7), `Flood<EspNow>::max_payload_size` on the firmware. Every
/// tet frame fits it (tet/docs/radio.md#the-datagram).
inline constexpr std::size_t max_datagram_bytes = 1447;

namespace detail {

/// Writes a record's bytes into a caller's buffer; after the first write that does not fit, every write fails.
class PacketWriter {
  public:
    explicit PacketWriter(std::span<std::uint8_t> bytes) : m_bytes(bytes) {}

    bool byte(std::uint8_t value) {
        m_ok = m_ok && m_offset < m_bytes.size();

        if (m_ok)
            m_bytes[m_offset++] = value;

        return m_ok;
    }

    bool number(std::uint32_t value) {
        while (value >= 128) {
            byte(static_cast<std::uint8_t>((value & 127) | 128));
            value >>= 7;
        }

        return byte(static_cast<std::uint8_t>(value));
    }

    /// `value` in `width` bytes, little endian: a game value, a device id's six bytes, or a protocol integer.
    bool value(std::uint64_t value, std::uint8_t width) {
        m_ok = m_ok && width <= 8 && (width == 8 || value >> (8 * width) == 0);

        for (std::size_t i = 0; i < width; ++i, value >>= 8)
            byte(static_cast<std::uint8_t>(value));

        return m_ok;
    }

    bool bytes(std::span<const std::uint8_t> values) {
        for (const auto value : values)
            byte(value);

        return m_ok;
    }

    bool ok() const {
        return m_ok;
    }

    std::size_t size() const {
        return m_offset;
    }

    /// The bytes written, or nothing if a write failed.
    std::optional<std::span<const std::uint8_t>> written() const {
        return m_ok ? std::optional(std::span<const std::uint8_t>(m_bytes).first(m_offset)) : std::nullopt;
    }

  private:
    std::span<std::uint8_t> m_bytes;
    std::size_t m_offset = 0;
    bool m_ok = true;
};

/// Reads a record's bytes; after the first read past its end or of a malformed value, every read fails.
class PacketReader {
  public:
    explicit PacketReader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {}

    bool byte(std::uint8_t& value) {
        m_ok = m_ok && m_offset < m_bytes.size();
        value = m_ok ? m_bytes[m_offset++] : 0;
        return m_ok;
    }

    bool number(std::uint32_t& value) {
        value = 0;
        for (unsigned shift = 0; shift <= 28; shift += 7) {
            std::uint8_t data = 0;
            if (!byte(data) || (shift == 28 && data > 15))
                return m_ok = false;

            const auto part = static_cast<std::uint32_t>(data & 127);
            value |= part << shift;
            if (data < 128)
                return m_ok = shift == 0 || part != 0;
        }

        return m_ok = false;
    }

    /// A value of `width` bytes, little endian, into `value`, which must hold it.
    template <class T> bool value(T& value, std::uint8_t width) {
        std::uint64_t wide = 0;
        m_ok = m_ok && width <= sizeof(T);

        for (std::size_t i = 0; i < width && m_ok; ++i) {
            std::uint8_t part = 0;
            byte(part);
            wide |= std::uint64_t{part} << (8 * i);
        }

        value = static_cast<T>(wide);
        return m_ok;
    }

    /// `out.size()` bytes into `out`.
    bool bytes(std::span<std::uint8_t> out) {
        for (auto& value : out)
            byte(value);

        return m_ok;
    }

    /// The next `size` bytes, as a view.
    std::span<const std::uint8_t> take(std::size_t size) {
        m_ok = m_ok && size <= remaining();
        const auto out = m_ok ? m_bytes.subspan(m_offset, size) : std::span<const std::uint8_t>{};
        m_offset += out.size();
        return out;
    }

    /// The bytes left, which a record's last part takes whole.
    std::span<const std::uint8_t> rest() {
        return take(remaining());
    }

    bool ok() const {
        return m_ok;
    }

    /// Whether every read succeeded and took the bytes to their end.
    bool done() const {
        return m_ok && m_offset == m_bytes.size();
    }

    std::size_t remaining() const {
        return m_bytes.size() - m_offset;
    }

  private:
    std::span<const std::uint8_t> m_bytes;
    std::size_t m_offset = 0;
    bool m_ok = true;
};

} // namespace detail

/**
 * One complete record per datagram. The supplied epoch and fixed template
 * parameters are part of the deployed game configuration. A compiled stable
 * descriptor can be recovered from the operation payload in that same game.
 *
 * A payload is `Bytes` bytes, the same in RAM as on the wire; an operation carries them up to the last that is not
 * zero, and a reader restores the zeros (tet/docs/state-layout.md#payloads).
 */
template <std::size_t Members, std::size_t Bytes> class PacketCodec {
    static_assert(Members > 0 && Members <= 8);

  public:
    using Payload = std::array<std::uint8_t, Bytes>;
    using Record = Operation<Payload, Members>;
    using Packet = std::variant<Progress<Members>, Record, Commit, Watermark>;
    using StableResolver = std::optional<StableContribution> (*)(const Payload&);

    static constexpr std::size_t max_payload_bytes = Bytes;

    /**
     * An operation's bytes at most with a payload of `payload` bytes. Each number is at most five bytes. Include the
     * most expensive stable authorization, the sparse dependencies' mask and the epoch header.
     */
    static constexpr std::size_t operation_bytes(std::size_t payload) {
        return 6 + 6 + 5 + 1 + 5 * Members + payload + 1 + 1 + 1 + 5 + 1 + 5 + 5 + 1;
    }

    static constexpr std::size_t max_operation_bytes = operation_bytes(max_payload_bytes);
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

        if (!write_mode(writer, value))
            return false;

        // The payload last, to the packet's end: nothing counts it.
        std::size_t size = value.payload.size();
        while (size > 0 && value.payload[size - 1] == 0)
            --size;

        return writer.bytes(std::span(value.payload).first(size));
    }

    bool write_mode(detail::PacketWriter& writer, const Record& value) const {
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

        std::uint8_t mode = 0;
        if (!reader.byte(mode) || mode > 2 || (mode == 1 && !read_stable(reader, value.stable)))
            return false;

        // The bytes after those it carries are zero; a last byte of zero is not the shortest encoding.
        const auto payload = reader.rest();
        if (payload.size() > Bytes || (!payload.empty() && payload.back() == 0))
            return false;

        std::ranges::copy(payload, value.payload.begin());

        if (mode == 2) {
            if (!m_resolve_stable)
                return false;

            const auto stable = m_resolve_stable(value.payload);
            if (!stable || *stable == StableContribution{})
                return false;

            value.stable = *stable;
            return true;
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
