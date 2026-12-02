#pragma once

#include "bricks/tet/modification.hpp"
#include "bricks/tet/wire.hpp"

#include <cstdint>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief One journal record, and for modification batches also one radio packet.
 *
 * Wire format, little endian: 'T', u8 version, u8 kind, u64 run, u64 definition,
 * u64 origin, u64 sequence, u64 schema, u16 count, count x {u16 field, u8 kind,
 * u64 value, u64 writer}, u64 time, then for checkpoints u16 boundaries,
 * count x u64 time, u16 seen, seen x {u64, u64}.
 */
struct Envelope {
    /**
     * @brief Kind of journal record.
     */
    enum class Kind : std::uint8_t {
        Modifications = 1, ///< Batch from one handler run; gossiped.
        Checkpoint = 2,    ///< Local snapshot; never gossiped.
    };

    /**
     * @brief (origin writer, sequence) identifying one modification batch.
     */
    using Id = std::pair<std::uint64_t, std::uint64_t>;

    Kind kind = Kind::Modifications;
    std::uint64_t run;
    std::uint64_t definition;
    std::uint64_t origin;
    std::uint64_t sequence;
    std::uint64_t schema;
    std::vector<Modification> modifications;
    std::set<Id> seen;
    std::uint64_t time = 0;       ///< Game clock of the event, 0 if unknown; for checkpoints the latest one covered.
    std::uint16_t boundaries = 0; ///< Checkpoint: length of the timeline it was made under.
    std::vector<std::uint64_t> times = {}; ///< Checkpoint: time of each modification.
};

namespace detail {

constexpr std::uint8_t envelope_magic = 'T';
constexpr std::uint8_t envelope_version = 3;
constexpr std::size_t envelope_max_count = 65535;
constexpr std::size_t modification_wire_size = 2 + 1 + 8 + 8;
constexpr std::size_t modification_id_wire_size = 8 + 8;

} // namespace detail

/**
 * @brief Serialize a record.
 * @throws std::runtime_error If the record has too many entries.
 */
inline std::vector<std::uint8_t> encode(const Envelope& record) {
    if (record.modifications.size() > detail::envelope_max_count || record.seen.size() > detail::envelope_max_count)
        throw std::runtime_error("record too large");

    std::vector<std::uint8_t> out{detail::envelope_magic, detail::envelope_version,
                                  static_cast<std::uint8_t>(record.kind)};
    detail::put(out, record.run, 8);
    detail::put(out, record.definition, 8);
    detail::put(out, record.origin, 8);
    detail::put(out, record.sequence, 8);
    detail::put(out, record.schema, 8);

    detail::put(out, record.modifications.size(), 2);

    for (const auto& m : record.modifications) {
        detail::put(out, m.field, 2);
        detail::put(out, static_cast<std::uint8_t>(m.kind), 1);
        detail::put(out, m.value, 8);
        detail::put(out, m.writer, 8);
    }

    detail::put(out, record.time, 8);

    if (record.kind == Envelope::Kind::Checkpoint) {
        detail::put(out, record.boundaries, 2);

        if (record.times.size() != record.modifications.size())
            throw std::runtime_error("checkpoint without times");

        for (const auto time : record.times)
            detail::put(out, time, 8);

        detail::put(out, record.seen.size(), 2);

        for (const auto& [origin, sequence] : record.seen) {
            detail::put(out, origin, 8);
            detail::put(out, sequence, 8);
        }
    }

    return out;
}

/**
 * @brief Parse a record.
 * @throws std::runtime_error If the bytes are malformed.
 */
inline Envelope decode(std::span<const std::uint8_t> bytes) {
    detail::Reader in{.bytes = bytes};

    if (in.get(1) != detail::envelope_magic || in.get(1) != detail::envelope_version)
        throw std::runtime_error("unknown packet format");

    const auto kind = in.get(1);

    if (kind != static_cast<std::uint8_t>(Envelope::Kind::Modifications) &&
        kind != static_cast<std::uint8_t>(Envelope::Kind::Checkpoint))
        throw std::runtime_error("unknown record kind");

    Envelope out{};
    out.kind = static_cast<Envelope::Kind>(kind);
    out.run = in.get(8);
    out.definition = in.get(8);
    out.origin = in.get(8);
    out.sequence = in.get(8);
    out.schema = in.get(8);

    const auto count = in.get(2);

    if (count > in.remaining() / detail::modification_wire_size)
        throw std::runtime_error("invalid modification count");

    for (std::size_t i = 0; i < count; ++i) {
        Modification m{};
        m.field = static_cast<std::uint16_t>(in.get(2));
        m.kind = static_cast<Modification::Kind>(in.get(1));
        m.value = in.get(8);
        m.writer = in.get(8);
        out.modifications.push_back(m);
    }

    out.time = in.get(8);

    if (out.kind == Envelope::Kind::Checkpoint) {
        out.boundaries = static_cast<std::uint16_t>(in.get(2));

        for (std::size_t i = 0; i < count; ++i)
            out.times.push_back(in.get(8));

        const auto seen_count = in.get(2);

        if (seen_count > in.remaining() / detail::modification_id_wire_size)
            throw std::runtime_error("invalid checkpoint IDs");

        for (std::size_t i = 0; i < seen_count; ++i) {
            const auto origin = in.get(8);
            const auto sequence = in.get(8);

            if (sequence == 0 || !out.seen.emplace(origin, sequence).second)
                throw std::runtime_error("invalid checkpoint identity");
        }
    }

    if (in.remaining() != 0)
        throw std::runtime_error("trailing packet data");

    return out;
}

} // namespace bricks::tet
