#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/codec.hpp"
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
 * @brief A correction (docs/full-root.md): the organizer's absolute values for some of one device's or card's values,
 * or, under `corrections: "liveCorrections"`, the merge of one of a device's events, which the device runs on its own
 * state.
 *
 * The organizer's values go while the session stays in the phase they name: a pause, or provisioning in it
 * (docs/sessions.md). Under "liveCorrections" a correction made outside a pause, and every merge, names no phase
 * (`live`) and goes at any time.
 *
 * Its bytes, the same in the root's `X` record, the device's `X` record and the `0xc7` frame: kind, the device's 6-byte
 * id, the u32 correction number, the u16 phase (`Timeline::phase`, or `live`), the u8 code of the event whose merge it
 * runs (0 for the organizer's values), a u8 count, then: of values, each write: the u32 field code, the u32 key (an LVar
 * slot's key value, else 0) and the u64 value; of a merge, the u32 session clock the event was made at and the count's
 * bytes of the event's recorded values.
 */
struct Correction {
    static constexpr std::uint8_t kind = 'X';
    static constexpr std::size_t max_writes = 16;
    static constexpr std::size_t header_bytes = 1 + device_id_bytes + 4 + 2 + 1 + 1;
    static constexpr std::size_t write_bytes = 4 + 4 + 8;
    static constexpr std::size_t max_bytes = header_bytes + max_writes * write_bytes;
    static constexpr std::size_t max_values = max_writes * write_bytes - 4;
    /// The pause of a correction that is not tied to one.
    static constexpr std::uint32_t live = 0xffff;

    struct Write {
        std::uint32_t code = 0;
        std::uint32_t key = 0;
        std::uint64_t value = 0;

        bool operator==(const Write&) const = default;
    };

    DeviceId device = 0;
    std::uint32_t number = 0;
    std::uint32_t pause = 0; ///< The phase it belongs to (`Timeline::phase`).
    std::vector<Write> writes{};
    std::uint8_t event = 0;           ///< The event whose merge it runs; 0: it sets `writes`.
    std::uint32_t when = 0;           ///< Of a merge: when the event was made.
    std::vector<std::uint8_t> values{}; ///< Of a merge: the event's recorded values.

    static bool is(std::span<const std::uint8_t> bytes) {
        return !bytes.empty() && bytes[0] == kind;
    }

    std::size_t size() const {
        return header_bytes + (event ? 4 + values.size() : writes.size() * write_bytes);
    }

    /// The bytes, into `out`; nothing if they do not fit it.
    std::optional<std::span<const std::uint8_t>> encode(std::span<std::uint8_t> out) const {
        if (writes.size() > max_writes || values.size() > max_values || out.size() < size())
            return std::nullopt;

        bayou::detail::PacketWriter writer(out);
        writer.byte(kind);
        writer.value(device, device_id_bytes);
        writer.value(number, 4);
        writer.value(pause, 2);
        writer.byte(event);
        writer.byte(static_cast<std::uint8_t>(event ? values.size() : writes.size()));

        if (event) {
            writer.value(when, 4);

            for (const auto byte : values)
                writer.byte(byte);
        }

        for (const auto& write : event ? std::span<const Write>{} : std::span(writes)) {
            writer.value(write.code, 4);
            writer.value(write.key, 4);
            writer.value(write.value, 8);
        }

        return writer.written();
    }

    /// The correction `bytes` hold, or nothing if they are malformed; unless `whole`, it may be followed by more.
    static std::optional<Correction> decode(std::span<const std::uint8_t> bytes, bool whole = true) {
        if (!is(bytes))
            return std::nullopt;

        bayou::detail::PacketReader reader(bytes.subspan(1));
        Correction out;
        std::uint8_t count = 0;

        if (!reader.value(out.device, device_id_bytes) || !reader.value(out.number, 4) || !reader.value(out.pause, 2) ||
            !reader.byte(out.event) || !reader.byte(count))
            return std::nullopt;

        if (out.event) {
            if (count > max_values || !reader.value(out.when, 4))
                return std::nullopt;

            out.values.resize(count);

            for (auto& byte : out.values) {
                if (!reader.byte(byte))
                    return std::nullopt;
            }
        } else {
            if (count > max_writes)
                return std::nullopt;

            out.writes.resize(count);

            for (auto& write : out.writes) {
                if (!reader.value(write.code, 4) || !reader.value(write.key, 4) || !reader.value(write.value, 8))
                    return std::nullopt;
            }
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

    /// Sets `state`'s values that the writes name in `game`; a merge sets none.
    template <class Game> void apply(const Game& game, typename Game::State& state) const {
        for (const auto& write : writes) {
            if (const auto at = index(game, write.code, write.key); at)
                game.assign(state, *at, write.value);
        }
    }
};

/// The `0xc7` frame: the root's pending corrections, at most one per device, flooded: the tag, the session, then
/// the corrections' bytes to its end.
struct CorrectionFrame {
    static constexpr std::uint8_t tag = 0xc7;
    static constexpr std::size_t header_bytes = 5;

    std::uint32_t session = 0;
    std::vector<Correction> corrections{};

    std::optional<std::size_t> write(std::span<std::uint8_t> output) const {
        if (output.size() < header_bytes)
            return std::nullopt;

        bayou::detail::PacketWriter writer(output.first(header_bytes));
        writer.byte(tag);
        writer.value(session, 4);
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
        reader.value(out.session, 4);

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
 * @brief A root's corrections in a session: each one issued, and whether it arrived: a device's `X` record, or a host's
 * word that it wrote a card's. It sends one correction a device, many devices' in one frame, one frame a second at most,
 * each frame from where the last stopped: one of a phase while the session stays in it, as another phase ends it
 * undelivered; a `live` one until it arrives. A device takes only a correction newer than the last it applied, so under
 * a full root, whose devices' `X` records come back, the one sent is the device's oldest pending one. Under a partial
 * root none comes back, so the one sent is all the device's pending ones folded together (`folded`): the newest's
 * number, and the writes of all, in order, a later write of a value replacing an earlier one. Rebuilt from the root's
 * journal at boot.
 */
class Corrections final : public Airtime::Source {
  public:
    /// Pending: live, or in its phase; sent until it arrives. Delivered: it arrived. Undelivered: its phase ended first,
    /// unless it arrives later. Sent: its phase ended, and whether it arrived is not known (`confirmed`).
    enum class Status : std::uint8_t { Pending, Delivered, Undelivered, Sent };

    struct Entry {
        Correction correction{};
        bool delivered = false;
    };

    static constexpr std::uint64_t resend_ms = 1000;
    /// A frame packs corrections up to one airtime token's bytes (`AirtimeConfig::token_bytes`), the first always.
    static constexpr std::size_t packed_bytes = 250;

    /// The session's phase now (`Timeline::phase`).
    std::function<std::uint32_t()> phase;
    /// Every device's `X` records come back: under a full root.
    bool confirmed = true;
    std::size_t _sent = 0; ///< Frames sent.

    void open(std::uint32_t session) {
        m_session = session;
        m_entries.clear();
        m_sent.reset();
        m_last = 0;
    }

    /// The next correction's number.
    std::uint32_t next() const {
        return m_entries.empty() ? 1 : m_entries.back().correction.number + 1;
    }

    /// Whether the merge of `device`'s event `event` made at `when` was issued.
    bool merged(DeviceId device, std::uint32_t when, std::uint8_t event) const {
        return std::ranges::any_of(m_entries, [&](const Entry& entry) {
            const auto& c = entry.correction;
            return c.event == event && c.device == device && c.when == when;
        });
    }

    /// A correction issued, journaled.
    void add(Correction correction) {
        m_entries.push_back({.correction = std::move(correction)});
    }

    /// Whether `correction` may be issued: under a partial root, folded with its device's pending ones, it still sets at
    /// most `Correction::max_writes` values.
    bool fits(const Correction& correction) const {
        if (confirmed)
            return correction.writes.size() <= Correction::max_writes;

        auto out = folded(correction.device, correction.pause);

        if (!out)
            return correction.writes.size() <= Correction::max_writes;

        fold(*out, correction);
        return out->writes.size() <= Correction::max_writes;
    }

    /// Device `device`'s `X` record of correction `number` arrived; under a partial root, a host's word that it wrote
    /// it to a card, which also brings the older pending ones of its phase that were folded into it.
    void delivered(DeviceId device, std::uint32_t number) {
        const auto found = std::ranges::find_if(m_entries, [&](const Entry& entry) {
            return entry.correction.device == device && entry.correction.number == number;
        });

        if (found == m_entries.end())
            return;

        for (auto& entry : m_entries) {
            const auto& c = entry.correction;

            if (c.device == device && (c.number == number || (!confirmed && c.number < number &&
                                                               c.pause == found->correction.pause && c.event == 0)))
                entry.delivered = true;
        }
    }

    Status status(const Entry& entry) const {
        if (entry.delivered)
            return Status::Delivered;

        if (entry.correction.pause == Correction::live || now() == entry.correction.pause)
            return Status::Pending;

        return confirmed ? Status::Undelivered : Status::Sent;
    }

    std::span<const Entry> entries() const {
        return m_entries;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        if (m_sent && local_ms < *m_sent + resend_ms)
            return std::nullopt;

        // One a device: its oldest pending one, or under a partial root all of them folded together.
        std::vector<Correction> due;

        for (const auto& entry : m_entries) {
            const auto device = entry.correction.device;

            if (status(entry) != Status::Pending ||
                std::ranges::any_of(due, [&](const Correction& known) { return known.device == device; }))
                continue;

            due.push_back(confirmed ? entry.correction : *folded(device, entry.correction.pause));
        }

        // By device, from the one after the last frame's last.
        std::ranges::sort(due, {}, &Correction::device);
        std::ranges::rotate(due, std::ranges::find_if(due, [&](const Correction& c) { return c.device > m_last; }));
        CorrectionFrame frame{.session = m_session};
        std::size_t size = CorrectionFrame::header_bytes;

        for (auto& correction : due) {
            if (!frame.corrections.empty() && size + correction.size() > packed_bytes)
                break;

            size += correction.size();
            frame.corrections.push_back(std::move(correction));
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
    std::uint32_t m_session = 0;
    std::vector<Entry> m_entries;
    std::optional<std::uint64_t> m_sent; ///< When the last frame went out.
    DeviceId m_last = 0;                 ///< The last frame's last device.

    std::uint32_t now() const {
        return phase ? phase() : 0;
    }

    /// Device `device`'s pending corrections of phase `pause` folded into one, in order (`fold`); nothing if it has
    /// none. A merge is not folded: the first pending one stands alone.
    std::optional<Correction> folded(DeviceId device, std::uint32_t pause) const {
        std::optional<Correction> out;

        for (const auto& entry : m_entries) {
            const auto& c = entry.correction;

            if (c.device != device || c.pause != pause || status(entry) != Status::Pending)
                continue;

            if (!out)
                out = c;
            else if (out->event == 0 && c.event == 0)
                fold(*out, c);
        }

        return out;
    }

    /// Folds the newer correction `later` into `into`: its number, and its writes over `into`'s.
    static void fold(Correction& into, const Correction& later) {
        into.number = later.number;

        for (const auto& write : later.writes) {
            const auto same = std::ranges::find_if(into.writes, [&](const Correction::Write& known) {
                return known.code == write.code && known.key == write.key;
            });

            if (same == into.writes.end())
                into.writes.push_back(write);
            else
                same->value = write.value;
        }
    }
};

} // namespace bricks::tet::partial
