#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/mini/frames.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace bricks::tet::mini {

/**
 * @brief A board's requests to the root that are not acknowledged yet, at most 8.
 *
 * Stop-and-wait: a frame holds the oldest unacknowledged request and as many following as fit, sent by Flood. It is
 * sent at once when there is something new, then again after 1 s, doubling to 8 s, until the root acknowledges or the
 * run changes; there is no giving up within a run. Acks are cumulative per owner. Sequences count from 1 per run. See
 * tet/docs/mini-root-games.md#requests.
 */
class Outbox final : public Airtime::Source {
  public:
    static constexpr std::size_t capacity = 8;
    static constexpr std::uint64_t first_retry_ms = 1000;
    static constexpr std::uint64_t last_retry_ms = 8000;
    /// The most data one request has: a lone request in a frame.
    static constexpr std::size_t max_data_bytes = frame_bytes - request_fixed_bytes;

    /// One unacknowledged request, its data as varints.
    struct Request {
        std::uint32_t sequence = 0;
        std::uint8_t type = 0;
        std::uint8_t words = 0;
        std::uint8_t bytes = 0;
        std::array<std::uint8_t, max_data_bytes> data{};

        /// The data words, into `out`.
        std::span<const std::uint32_t> decode(std::span<std::uint32_t> out) const {
            bayou::detail::PacketReader reader{std::span<const std::uint8_t>(data).first(bytes)};

            for (std::size_t i = 0; i < words; ++i)
                reader.number(out[i]);

            return out.first(words);
        }
    };

    /// Starts a run for `owner`; `made` and `acked` are the request sequences a checkpoint recorded.
    void open(std::uint32_t run, std::uint32_t owner, std::uint32_t made = 0, std::uint32_t acked = 0) {
        m_run = run;
        m_owner = owner;
        m_made = made;
        m_acked = acked;
        m_count = 0;
        m_open = true;
        m_due_ms.reset();
        m_retry_ms = first_retry_ms;
    }

    void close() {
        m_open = false;
        m_count = 0;
    }

    bool full() const {
        return m_count == capacity;
    }

    /// Adds the next request; its sequence, or nothing if the outbox is full or the data cannot fit a frame.
    std::optional<std::uint32_t> push(std::uint8_t type, std::span<const std::uint32_t> data) {
        if (!m_open || full())
            return std::nullopt;

        Request request{.sequence = m_made + 1, .type = type, .words = static_cast<std::uint8_t>(data.size())};
        bayou::detail::PacketWriter writer(request.data);

        for (const auto word : data) {
            if (!writer.number(word))
                return std::nullopt;
        }

        request.bytes = static_cast<std::uint8_t>(writer.size());
        m_requests[m_count++] = request;
        ++m_made;
        sooner();
        return request.sequence;
    }

    /// Restores a request a checkpoint held, in sequence order; false if it does not follow.
    bool restore(const Request& request) {
        if (!m_open || full() || request.sequence <= m_acked || (m_count && request.sequence != back().sequence + 1) ||
            request.sequence > m_made)
            return false;

        m_requests[m_count++] = request;
        sooner();
        return true;
    }

    /// Takes the root's acknowledgement of everything up to `sequence`.
    void acknowledge(std::uint32_t sequence) {
        if (sequence <= m_acked || sequence > m_made)
            return;

        m_acked = sequence;
        const auto kept = std::remove_if(m_requests.begin(), m_requests.begin() + m_count,
                                         [&](const Request& request) { return request.sequence <= sequence; });
        m_count = static_cast<std::size_t>(kept - m_requests.begin());
        m_retry_ms = first_retry_ms;

        if (m_count)
            sooner();
    }

    /// Takes an ack frame; false if it is not one.
    bool receive(std::span<const std::uint8_t> bytes) {
        if (bytes.empty() || bytes[0] != AckFrame::tag)
            return false;

        const auto frame = AckFrame::read(bytes);

        if (!m_open || !frame || frame->run != m_run)
            return true;

        for (const auto& entry : frame->entries()) {
            if (entry.owner == m_owner)
                acknowledge(entry.sequence);
        }

        return true;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!m_open || !m_count)
            return std::nullopt;

        if (m_due_ms && now < *m_due_ms)
            return std::nullopt;

        RequestFrame frame{.run = m_run, .owner = m_owner, .first = m_requests[0].sequence};
        std::array<std::uint32_t, Messages::max_words> words{};

        for (std::size_t i = 0; i < m_count; ++i) {
            const auto& request = m_requests[i];
            auto candidate = frame;

            if (!candidate.requests.add(request.type, request.decode(words)) ||
                candidate.bytes() > std::min(output.size(), frame_bytes))
                break;

            frame = candidate;
        }

        const auto written = frame.write(output);

        if (!written)
            return std::nullopt;

        m_due_ms = now + m_retry_ms;
        m_retry_ms = std::min(2 * m_retry_ms, last_retry_ms);
        return Airtime::Frame{.bytes = *written, .nearby = false};
    }

    std::span<const Request> requests() const {
        return std::span(m_requests).first(m_count);
    }

    /// Sequence of the last request made in this run.
    std::uint32_t made() const {
        return m_made;
    }

    /// Highest sequence the root has acknowledged.
    std::uint32_t acked() const {
        return m_acked;
    }

  private:
    bool m_open = false;
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    std::uint32_t m_made = 0;
    std::uint32_t m_acked = 0;
    std::array<Request, capacity> m_requests{};
    std::size_t m_count = 0;
    std::optional<std::uint64_t> m_due_ms;
    std::uint64_t m_retry_ms = first_retry_ms;

    const Request& back() const {
        return m_requests[m_count - 1];
    }

    /// Something new to send: send at the next poll, with the shortest backoff.
    void sooner() {
        m_due_ms.reset();
        m_retry_ms = first_retry_ms;
    }
};

} // namespace bricks::tet::mini
