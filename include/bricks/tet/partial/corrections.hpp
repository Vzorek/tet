#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/partial/lvar_table.hpp"
#include "bricks/tet/radio/frames.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A pause correction (tet/docs/neighborhood-interactions.md#pause-corrections): the organizer's absolute values
 * for some of one device's values, which the root sends while the run is paused at the pause it names.
 *
 * Its bytes, the same in the root's `X` record, the device's `X` record and the `0xc7` frame: kind, the device's 6-byte
 * id, the u32 correction number, the u16 count of the timeline's starts and pauses at the pause, a u8 count of writes,
 * then each write: the u32 field code, the u32 key (an LVar slot's key value, else 0), the u8 generation (an
 * environment Flag's or Max's, raised by the correction; else 0) and the u64 value.
 */
struct Correction {
    static constexpr std::uint8_t kind = 'X';
    static constexpr std::size_t max_writes = 16;
    static constexpr std::size_t header_bytes = 1 + device_id_bytes + 4 + 2 + 1;
    static constexpr std::size_t write_bytes = 4 + 4 + 1 + 8;
    static constexpr std::size_t max_bytes = header_bytes + max_writes * write_bytes;

    struct Write {
        std::uint32_t code = 0;
        std::uint32_t key = 0;
        std::uint8_t generation = 0;
        std::uint64_t value = 0;

        bool operator==(const Write&) const = default;
    };

    DeviceId device = 0;
    std::uint32_t number = 0;
    std::uint32_t pause = 0;
    std::vector<Write> writes{};

    static bool is(std::span<const std::uint8_t> bytes) {
        return !bytes.empty() && bytes[0] == kind;
    }

    std::size_t size() const {
        return header_bytes + writes.size() * write_bytes;
    }

    /// Whether it sets a value of its device's, so it goes to the device; else it sets environment values only.
    bool for_device() const {
        return std::ranges::any_of(writes, [](const Write& write) { return write.generation == 0; });
    }

    /// The bytes, into `out`; nothing if they do not fit it.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out) const {
        bayou::detail::PacketWriter writer(out);
        writer.byte(kind);
        writer.value(device, device_id_bytes);
        writer.value(number, 4);
        writer.value(pause, 2);
        writer.byte(static_cast<std::uint8_t>(writes.size()));

        for (const auto& write : writes) {
            writer.value(write.code, 4);
            writer.value(write.key, 4);
            writer.byte(write.generation);
            writer.value(write.value, 8);
        }

        return writes.size() <= max_writes ? writer.written() : std::nullopt;
    }

    /// The correction `bytes` hold, or nothing if they are malformed; unless `whole`, it may be followed by more.
    static std::optional<Correction> decode(std::span<const std::uint8_t> bytes, bool whole = true) {
        if (!is(bytes))
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        Correction out;
        std::uint8_t count = 0;

        if (!reader.value(out.device, device_id_bytes) || !reader.value(out.number, 4) || !reader.value(out.pause, 2) ||
            !reader.byte(count) || count > max_writes)
            return std::nullopt;

        out.writes.resize(count);

        for (auto& write : out.writes) {
            if (!reader.value(write.code, 4) || !reader.value(write.key, 4) || !reader.byte(write.generation) ||
                !reader.value(write.value, 8))
                return std::nullopt;
        }

        return !whole || reader.remaining() == 0 ? std::optional(std::move(out)) : std::nullopt;
    }

    /// The value index of `game`'s scalar field `code` (key 0), or of its own component of LVar `code` at `key`.
    template <class Game>
    static std::optional<std::size_t> index(const Game& game, std::uint32_t code, std::uint32_t key) {
        for (std::size_t i = 0; i < game.field_count() && key == 0; ++i) {
            if (game.field(i).code == code)
                return i;
        }

        for (std::size_t i = 0; i < game.component_count(); ++i) {
            const auto component = game.component(i);

            if (component.code == code && component.slot == key)
                return game.field_count() + i;
        }

        return std::nullopt;
    }

    /// Sets `state`'s values that the writes name in `game`; an environment value's write is not in a state.
    template <class Game> void apply(const Game& game, typename Game::State& state) const {
        for (const auto& write : writes) {
            if (const auto at = index(game, write.code, write.key); at && write.generation == 0)
                game.assign(state, *at, write.value);
        }
    }

    /// The environment values it writes as entries of `table`, each at its generation, which wins over older ones.
    std::vector<LvarTable::Entry> environment(const LvarTable& table) const {
        std::vector<LvarTable::Entry> out;

        for (const auto& write : writes) {
            const auto slot = write.generation ? table.slot_of(write.code, write.key) : std::nullopt;

            if (slot)
                out.push_back(
                    {.owner = write.generation, .slot = *slot, .value = static_cast<std::uint32_t>(write.value)});
        }

        return out;
    }
};

/// The `0xc7` frame: the root's pending pause corrections, at most one per device, by Flood: the tag, the run, then
/// the corrections' bytes to its end.
struct CorrectionFrame {
    static constexpr std::uint8_t tag = 0xc7;
    static constexpr std::size_t header_bytes = 5;

    std::uint32_t run = 0;
    std::vector<Correction> corrections{};

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        if (output.size() < header_bytes)
            return std::nullopt;

        bayou::detail::PacketWriter writer(output.first(header_bytes));
        writer.byte(tag);
        writer.value(run, 4);
        std::size_t size = header_bytes;

        for (const auto& correction : corrections) {
            const auto bytes = correction.encode(output.subspan(size));

            if (!bytes)
                return std::nullopt;

            size += bytes->size();
        }

        return size;
    }

    static std::optional<CorrectionFrame> read(std::span<const std::uint8_t> bytes) {
        if (bytes.size() < header_bytes || bytes[0] != tag)
            return std::nullopt;

        CorrectionFrame out;
        bayou::detail::PacketReader reader(bytes.subspan(1, 4));
        reader.value(out.run, 4);

        for (auto rest = bytes.subspan(header_bytes); !rest.empty();
             rest = rest.subspan(out.corrections.back().size())) {
            auto correction = Correction::decode(rest, false);

            if (!correction)
                return std::nullopt;

            out.corrections.push_back(std::move(*correction));
        }

        return out;
    }
};

/**
 * @brief A full root's pause corrections in a run: each one issued, and whether its device's `X` record arrived. While
 * the run is paused at their pause it sends each device's oldest pending one, many devices' in one frame, one frame a
 * second at most, each frame from where the last stopped; a resume ends them undelivered. Rebuilt from the root's
 * journal at boot.
 */
class Corrections final : public Airtime::Source {
  public:
    /// Issued: environment values only, sent to no device. Pending: paused at its pause, sent until its `X` arrives.
    /// Delivered: its `X` arrived. Undelivered: resumed first, unless its `X` arrives later.
    enum class Status : std::uint8_t { Issued, Pending, Delivered, Undelivered };

    struct Entry {
        Correction correction{};
        bool delivered = false;
    };

    static constexpr std::uint64_t resend_ms = 1000;
    /// A frame packs corrections up to one airtime token's bytes (`AirtimeConfig::token_bytes`), the first always.
    static constexpr std::size_t packed_bytes = 250;

    /// The run's starts and pauses now, as `Timeline::boundaries` counts them.
    std::function<std::uint32_t()> boundaries;
    std::size_t _sent = 0; ///< Frames sent.

    void open(std::uint32_t run) {
        m_run = run;
        m_entries.clear();
        m_sent.reset();
        m_last = 0;
    }

    /// The next correction's number.
    std::uint32_t next() const {
        return m_entries.empty() ? 1 : m_entries.back().correction.number + 1;
    }

    /// A correction issued, journaled.
    void add(Correction correction) {
        m_entries.push_back({.correction = std::move(correction)});
    }

    /// Device `device`'s `X` record of correction `number` arrived.
    void delivered(DeviceId device, std::uint32_t number) {
        for (auto& entry : m_entries) {
            if (entry.correction.device == device && entry.correction.number == number)
                entry.delivered = true;
        }
    }

    Status status(const Entry& entry) const {
        if (!entry.correction.for_device())
            return Status::Issued;

        if (entry.delivered)
            return Status::Delivered;

        return now() == entry.correction.pause ? Status::Pending : Status::Undelivered;
    }

    std::span<const Entry> entries() const {
        return m_entries;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        if (m_sent && local_ms < *m_sent + resend_ms)
            return std::nullopt;

        // Each device's oldest: a device takes only corrections newer than the last it applied.
        std::vector<const Correction*> due;

        for (const auto& entry : m_entries) {
            const auto device = entry.correction.device;

            if (status(entry) == Status::Pending &&
                std::ranges::none_of(due, [&](const Correction* known) { return known->device == device; }))
                due.push_back(&entry.correction);
        }

        // By device, from the one after the last frame's last.
        std::ranges::sort(due, {}, &Correction::device);
        std::ranges::rotate(due, std::ranges::find_if(due, [&](const Correction* c) { return c->device > m_last; }));
        CorrectionFrame frame{.run = m_run};
        std::size_t size = CorrectionFrame::header_bytes;

        for (const auto* correction : due) {
            if (!frame.corrections.empty() && size + correction->size() > packed_bytes)
                break;

            frame.corrections.push_back(*correction);
            size += correction->size();
        }

        const auto bytes = frame.corrections.empty() ? std::nullopt : frame.write(output);

        if (!bytes)
            return std::nullopt;

        m_sent = local_ms;
        m_last = frame.corrections.back().device;
        ++_sent;
        return Airtime::Frame{.bytes = *bytes, .nearby = false};
    }

  private:
    std::uint32_t m_run = 0;
    std::vector<Entry> m_entries;
    std::optional<std::uint64_t> m_sent; ///< When the last frame went out.
    DeviceId m_last = 0;                 ///< The last frame's last device.

    std::uint32_t now() const {
        return boundaries ? boundaries() : 0;
    }
};

} // namespace bricks::tet::partial
