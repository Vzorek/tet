#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/mini/frames.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::mini {

/**
 * @brief The root's acknowledgements waiting to go out, one per owner: the highest request sequence applied.
 *
 * The root adds an owner only after its request record is durable, and again for a duplicate, so a board whose ack
 * was lost hears it again. Up to 25 owners go in one `0xc2` frame, by Flood, so boards two hops away hear it as they
 * heard the request. See tet/docs/mini-root-games.md#requests.
 */
class AckBatch final : public Airtime::Source {
  public:
    void open(std::uint32_t run) {
        m_run = run;
        m_pending.clear();
        m_open = true;
    }

    void close() {
        m_open = false;
        m_pending.clear();
    }

    /// Acknowledges `owner`'s requests up to `sequence`; an owner no ack frame can carry is ignored.
    void add(std::uint32_t owner, std::uint32_t sequence) {
        if (owner == 0 || owner > max_owner)
            return;

        const auto found = std::find_if(m_pending.begin(), m_pending.end(),
                                        [&](const AckFrame::Acked& entry) { return entry.owner == owner; });

        if (found == m_pending.end())
            m_pending.push_back({.owner = owner, .sequence = sequence});
        else
            found->sequence = std::max(found->sequence, sequence);
    }

    bool empty() const {
        return m_pending.empty();
    }

    std::optional<Airtime::Frame> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        if (!m_open || m_pending.empty())
            return std::nullopt;

        AckFrame frame{.run = m_run};
        std::size_t taken = 0;

        while (taken < m_pending.size() && frame.add(m_pending[taken]))
            ++taken;

        const auto written = frame.write(output);

        if (!written)
            return std::nullopt;

        m_pending.erase(m_pending.begin(), m_pending.begin() + static_cast<std::ptrdiff_t>(taken));
        return Airtime::Frame{.bytes = *written, .nearby = false};
    }

  private:
    bool m_open = false;
    std::uint32_t m_run = 0;
    std::vector<AckFrame::Acked> m_pending;
};

} // namespace bricks::tet::mini
