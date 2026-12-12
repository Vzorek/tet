#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/radio/frames.hpp"

#include <algorithm>
#include <cstring>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace bricks::tet {

/**
 * @brief A resident's events the root has not acknowledged yet, sent to the root until it does: one per resident, for
 * either game type.
 *
 * Events are numbered from 1 per session and owner; the root acknowledges cumulatively, the highest sequence it holds.
 * Stop-and-wait: a `0xc1` frame holds the oldest unacknowledged event and as many following as fit, sent toward the
 * root. It is sent at once when there is something new, then again after 1 s, doubling to 8 s, until the root
 * acknowledges or the session changes; there is no giving up within a session. A frame sent again because the last
 * one's timer ran out is a failed delivery, reported to the resident's flood TTL. While the root is out of reach
 * (`stream`), frames go out every second and each continues after the last event sent, back to the oldest after the
 * newest, so a resident passing by collects the whole backlog. In a game with shared values it gives way to them
 * (`give_way`). What an event is and what an acknowledgment marks are the game type's (`Events`). See docs/radio.md.
 */
class Uplink final : public Airtime::Source {
  public:
    static constexpr std::uint64_t first_retry_ms = 1000;
    static constexpr std::uint64_t last_retry_ms = 8000;

    // While giving way (docs/full-root.md).
    static constexpr std::size_t slow_frame_bytes = 250; ///< A frame that costs one token of `Airtime`.
    static constexpr std::uint64_t slow_retry_ms = 5'000; ///< The first wait for an ack.
    static constexpr std::uint64_t fill_ms = 60'000;     ///< It waits this long to fill.
    static constexpr std::uint64_t rest_share = 10; ///< After an ack, this many times as long as it took to come,
    static constexpr std::uint64_t least_rest_ms = 15'000; ///< but at least the wait for it or this, as it may be a late one for an earlier frame.
    static constexpr std::uint64_t last_rest_ms = 300'000; ///< No wait is longer.

    /// The game type's side: the events and what an acknowledgment marks.
    class Events {
      public:
        virtual ~Events() = default;

        /// Sequence of the last event made in this session.
        virtual std::uint32_t made() const = 0;

        /// Writes event `sequence` into `output`; its size, or nothing if it does not fit.
        virtual std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const = 0;

        /// The root holds every event up to `sequence`.
        virtual void acknowledged(std::uint32_t sequence) = 0;
    };

    /**
     * Starts a session for the device with id `owner`, whose events up to `acked` the root holds. `epoch` is its owner
     * number, which every frame names and every ack must name; 0 if the game type has none. With `waits`, nothing is
     * sent while the owner number is 0: the root has not admitted the device yet.
     */
    void open(std::uint32_t session, DeviceId owner, Events& events, std::uint32_t acked = 0, std::uint32_t epoch = 0,
              bool waits = false) {
        m_session = session;
        m_owner = owner;
        m_epoch = epoch;
        m_waits = waits;
        m_events = &events;
        m_acked = acked;
        m_open = true;
        m_giving_way = false;
        again();
    }

    void close() {
        m_open = false;
        m_events = nullptr;
    }

    /// The root admitted the device again, as owner `epoch`: frames name it from now on, and only its acks count.
    void readmitted(std::uint32_t epoch) {
        if (epoch == m_epoch)
            return;

        m_epoch = epoch;
        again();
    }

    /// Where to report a frame sent again because the last went unacknowledged.
    void report(FloodTtl& flood) {
        m_flood = &flood;
    }

    /**
     * @brief Streams the backlog ahead of acknowledgments while on: for relaying residents, while the root is out of
     * reach.
     *
     * Frames go out every `first_retry_ms` and are no failed deliveries: without a path, a larger TTL does not help.
     */
    void stream(bool on) {
        if (on == m_streaming)
            return;

        m_streaming = on;
        m_cursor = 0;
        again();
    }

    /**
     * @brief Gives way to others while on: a frame waits to fill, the next one rests the longer the longer the last one
     * took to be acknowledged, and one not acknowledged is sent again ever more rarely.
     */
    void give_way(bool on) {
        if (on == m_giving_way)
            return;

        m_giving_way = on;
        m_wait_ms = 0;
        m_rest_until_ms = 0;
        again();
    }

    /// Something new to send: send at the next poll, with the shortest backoff, unless giving way.
    void sooner() {
        if (!m_giving_way)
            again();
    }

    /// Takes the root's acknowledgement of everything up to `sequence`.
    void acknowledge(std::uint32_t sequence) {
        if (!m_open || sequence <= m_acked || sequence > m_events->made())
            return;

        m_acked = sequence;
        m_events->acknowledged(sequence);
        again();
        m_answered = true;
    }

    /// Takes an ack frame; false if it is not one.
    bool receive(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != AckFrame::tag)
            return false;

        const auto frame = AckFrame::read(bytes);

        if (!m_open || !frame || frame->session != m_session)
            return true;

        for (const auto& entry : frame->entries()) {
            if (entry.owner == m_owner && entry.epoch == m_epoch)
                acknowledge(entry.sequence);
        }

        return true;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!m_open)
            return std::nullopt;

        if (std::exchange(m_answered, false))
            m_rest_until_ms = now + std::clamp(rest_share * (now - m_sent_ms), std::min(m_wait_ms, least_rest_ms), last_rest_ms);

        if (m_acked >= m_events->made())
            return std::nullopt;

        if (m_due_ms && now < *m_due_ms)
            return std::nullopt;

        if (m_giving_way && !m_due_ms && !filled(now, output))
            return std::nullopt;

        const auto made = m_events->made();
        const auto first = m_streaming && m_cursor > m_acked && m_cursor <= made ? m_cursor : m_acked + 1;
        auto written = write(output.first(std::min(output.size(), m_giving_way ? slow_frame_bytes : frame_bytes)), first);

        // One event may be larger than a slow frame.
        if (!written && m_giving_way)
            written = write(output.first(std::min(output.size(), frame_bytes)), first);

        if (!written)
            return std::nullopt;

        m_sent_ms = now;

        if (m_streaming) {
            m_cursor = written->last + 1;
            m_due_ms = now + first_retry_ms;
            return Airtime::Frame{.bytes = written->bytes, .nearby = false};
        }

        // A due time means the last frame's retry timer ran out unacknowledged; something new clears it (`sooner`).
        if (m_due_ms && m_flood)
            m_flood->missed(now);

        m_wait_ms = m_retry_ms;
        m_due_ms = now + m_retry_ms;
        m_retry_ms = std::min(2 * m_retry_ms, m_giving_way ? last_rest_ms : last_retry_ms);
        return Airtime::Frame{.bytes = written->bytes, .nearby = false};
    }

    /// Writes a frame without events, which tells the root only that this device is there; the root does not answer it.
    std::optional<Airtime::Frame> alive(std::span<std::uint8_t> output) const {
        bayou::detail::PacketWriter writer(output);

        if (!m_open || !header(writer, m_acked + 1))
            return std::nullopt;

        return Airtime::Frame{.bytes = writer.size(), .nearby = false};
    }

    /// Highest sequence the root has acknowledged.
    std::uint32_t acked() const {
        return m_acked;
    }

    DeviceId owner() const {
        return m_owner;
    }

    std::uint32_t epoch() const {
        return m_epoch;
    }

  private:
    bool m_open = false;
    std::uint32_t m_session = 0;
    DeviceId m_owner = 0;
    std::uint32_t m_epoch = 0;
    bool m_waits = false; ///< Nothing goes out while `m_epoch` is 0.
    Events* m_events = nullptr;
    std::uint32_t m_acked = 0;
    std::optional<std::uint64_t> m_due_ms;
    std::uint64_t m_retry_ms = first_retry_ms;
    std::uint64_t m_wait_ms = 0; ///< The last frame's wait for its ack.
    FloodTtl* m_flood = nullptr;
    bool m_streaming = false;
    std::uint32_t m_cursor = 0; ///< While streaming: the event the next frame starts at.
    bool m_giving_way = false;
    bool m_answered = false;                  ///< An acknowledgment came since the last poll.
    std::uint64_t m_sent_ms = 0;              ///< When the frame not acknowledged was last sent.
    std::uint64_t m_rest_until_ms = 0;        ///< While giving way: nothing new before this.
    std::optional<std::uint64_t> m_filling_ms; ///< When the frame to come got its first event,
    std::uint32_t m_filled = 0;               ///< and how far it was looked at.

    /// Sends at the next poll, or fills a new frame.
    void again() {
        m_due_ms.reset();
        m_retry_ms = m_giving_way ? slow_retry_ms : first_retry_ms;
        m_filling_ms.reset();
        m_filled = 0;
    }

    /// Whether the frame to come has rested and is full, or waited long enough.
    bool filled(std::uint64_t now, std::span<std::uint8_t> output) {
        if (!m_filling_ms)
            m_filling_ms = now;

        if (now < m_rest_until_ms)
            return false;

        if (now >= *m_filling_ms + fill_ms)
            return true;

        // Reads the journal, so once for each event.
        if (std::exchange(m_filled, m_events->made()) == m_events->made())
            return false;

        const auto written = write(output.first(std::min(output.size(), slow_frame_bytes)), m_acked + 1);
        return !written || written->last < m_events->made();
    }

    struct Written {
        std::size_t bytes;
        std::uint32_t last; ///< Sequence of the last event in the frame.
    };

    /// The header of a frame from event `first` on, of no events yet.
    bool header(bayou::detail::PacketWriter& writer, std::uint32_t first) const {
        return m_owner != 0 && (m_epoch != 0 || !m_waits) && writer.byte(UplinkFrame::tag) &&
               writer.number(m_session) && writer.value(m_owner, device_id_bytes) && writer.number(m_epoch) &&
               writer.number(first) && writer.byte(0);
    }

    /// The frame from event `first` on, as many as fit; nothing if not even the first does.
    std::optional<Written> write(std::span<std::uint8_t> output, std::uint32_t first) const {
        bayou::detail::PacketWriter writer(output);

        if (!header(writer, first))
            return std::nullopt;

        const auto count_at = writer.size() - 1;
        auto at = writer.size();
        std::uint8_t count = 0;

        // Each event is written after two bytes kept for its length, then moved up if one byte holds it.
        for (auto sequence = first; sequence <= m_events->made() && count < UplinkFrame::max_events; ++sequence) {
            if (at + 3 > output.size())
                break;

            const auto bytes = m_events->write(sequence, output.subspan(at + 2));

            if (!bytes || *bytes == 0)
                break;

            const auto length = varint_bytes(static_cast<std::uint32_t>(*bytes));

            if (length == 1)
                std::memmove(output.data() + at + 1, output.data() + at + 2, *bytes);

            bayou::detail::PacketWriter(output.subspan(at, length)).number(static_cast<std::uint32_t>(*bytes));
            at += length + *bytes;
            ++count;
        }

        if (!count)
            return std::nullopt;

        output[count_at] = count;
        return Written{.bytes = at, .last = first + count - 1u};
    }
};

} // namespace bricks::tet
