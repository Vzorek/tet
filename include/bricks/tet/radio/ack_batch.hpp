#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/radio/frames.hpp"
#include "bricks/tet/radio/per_device.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>

namespace bricks::tet {

/**
 * @brief The root's acknowledgements waiting to go out, one per device: the highest event sequence it holds.
 *
 * The root adds a device only after its event is durable, and again for a duplicate, so a resident whose ack was lost
 * hears it again. Both game types use it (docs/radio.md). Up to 90 devices go in one `0xc2` frame, by Flood, so
 * residents two hops away hear it as they heard the request. Pending acks queue in a `std::deque`, whose fixed blocks
 * never move, and each device's place in it is a `PerDevice` lookup, so there is no resident limit and no scan. See
 * docs/radio.md.
 */
class AckBatch final : public Airtime::Source {
  public:
    /// Starts acknowledging in `session`.
    void open(std::uint32_t session) {
        m_session = session;
        clear();
        m_open = true;
    }

    void close() {
        m_open = false;
        clear();
    }

    /**
     * Acknowledges device `owner`'s events up to `sequence`, of its admission with owner number `epoch`; no device (0)
     * or an id past 48 bits is ignored. A newer admission's ack replaces an older one's.
     */
    void add(DeviceId owner, std::uint32_t sequence, std::uint32_t epoch = 0) {
        if (owner == 0 || owner > max_device_id)
            return;

        auto& place = m_place.at(owner);

        if (place) {
            auto& pending = m_pending[place - 1 - m_sent];

            if (epoch > pending.epoch)
                pending = {.owner = owner, .sequence = sequence, .epoch = epoch};
            else if (epoch == pending.epoch)
                pending.sequence = std::max(pending.sequence, sequence);

            return;
        }

        m_pending.push_back({.owner = owner, .sequence = sequence, .epoch = epoch});
        place = m_sent + m_pending.size();
    }

    bool empty() const {
        return m_pending.empty();
    }

    std::optional<Airtime::Frame> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        if (!m_open || m_pending.empty())
            return std::nullopt;

        AckFrame frame{.session = m_session};
        std::size_t taken = 0;

        while (taken < m_pending.size() && frame.add(m_pending[taken]))
            ++taken;

        const auto written = frame.write(output);

        if (!written)
            return std::nullopt;

        for (std::size_t i = 0; i < taken; ++i) {
            m_place.at(m_pending.front().owner) = 0;
            m_pending.pop_front();
        }

        m_sent += taken;
        return Airtime::Frame{.bytes = *written, .nearby = false};
    }

  private:
    bool m_open = false;
    std::uint32_t m_session = 0;
    std::deque<AckFrame::Acked> m_pending;
    std::size_t m_sent = 0;         ///< Entries ever taken off `m_pending`'s front.
    PerDevice<std::size_t> m_place; ///< Per device, its place in `m_pending` counted from the first ever, plus one.

    void clear() {
        m_pending.clear();
        m_place.clear();
        m_sent = 0;
    }
};

} // namespace bricks::tet
