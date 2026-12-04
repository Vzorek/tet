#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/mini/frames.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace bricks::tet::mini {

/**
 * @brief A board's requests to the root that are not acknowledged yet, at most 8: the retry timer and the frames.
 *
 * Stop-and-wait: a frame holds the oldest unacknowledged request and as many following as fit, sent by Flood. It is
 * sent at once when there is something new, then again after 1 s, doubling to 8 s, until the root acknowledges or the
 * run changes; there is no giving up within a run. Acks are cumulative per owner. Sequences count from 1 per run.
 * The durable outbox is the device journal's unsynced `R` records: a request that carries its record's handle has it
 * marked synced when acknowledged, and after a restart the outbox is given those records again. See
 * tet/docs/mini-root-games.md#requests.
 */
template <chronicler::Journal Log>
class BasicOutbox final : public Airtime::Source {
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
        std::optional<typename BasicDeviceJournal<Log>::Handle> handle{}; ///< Its `R` record, if journaled.

        /// A request with `data`, not numbered yet; nothing if the data cannot fit one frame.
        static std::optional<Request> make(std::uint8_t type, std::span<const std::uint32_t> data) {
            if (data.size() > Messages::max_words)
                return std::nullopt;

            Request out{.type = type, .words = static_cast<std::uint8_t>(data.size())};
            bayou::detail::PacketWriter writer(out.data);

            for (const auto word : data) {
                if (!writer.number(word))
                    return std::nullopt;
            }

            out.bytes = static_cast<std::uint8_t>(writer.size());
            return out;
        }

        /// The data words, into `out`.
        std::span<const std::uint32_t> decode(std::span<std::uint32_t> out) const {
            bayou::detail::PacketReader reader{std::span<const std::uint8_t>(data).first(bytes)};

            for (std::size_t i = 0; i < words; ++i)
                reader.number(out[i]);

            return out.first(words);
        }
    };

    /**
     * Starts a run for `owner`; `made` and `acked` are the request sequences the journal holds. Acknowledged requests
     * that carry a handle are marked synced in `journal`.
     */
    void open(std::uint32_t run, std::uint32_t owner, std::uint32_t made = 0, std::uint32_t acked = 0,
              BasicDeviceJournal<Log>* journal = nullptr) {
        m_run = run;
        m_owner = owner;
        m_journal = journal;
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
        auto request = Request::make(type, data);

        if (!request)
            return std::nullopt;

        request->sequence = m_made + 1;
        return push(*request) ? std::optional(request->sequence) : std::nullopt;
    }

    /// Adds the next request, numbered `made() + 1`; false if the outbox is full or it is numbered otherwise.
    bool push(const Request& request) {
        if (!m_open || full() || request.sequence != m_made + 1)
            return false;

        m_requests[m_count++] = request;
        ++m_made;
        sooner();
        return true;
    }

    /// Restores a request the journal holds unacknowledged, in sequence order; false if it does not follow.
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

        // In order, oldest first, so a power cut leaves the journal's synced requests a prefix.
        for (std::size_t i = 0; m_journal && i < m_count && m_requests[i].sequence <= sequence; ++i) {
            if (m_requests[i].handle)
                m_journal->log().mark_synced(*m_requests[i].handle);
        }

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

        // A due time means the last frame's retry timer ran out unacknowledged; something new clears it (`sooner`).
        if (m_due_ms && m_flood)
            m_flood->missed(now);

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

    /// Where to report a frame sent again because the last went unacknowledged.
    void report(FloodTtl& flood) {
        m_flood = &flood;
    }

  private:
    bool m_open = false;
    BasicDeviceJournal<Log>* m_journal = nullptr;
    std::uint32_t m_run = 0;
    std::uint32_t m_owner = 0;
    std::uint32_t m_made = 0;
    std::uint32_t m_acked = 0;
    std::array<Request, capacity> m_requests{};
    std::size_t m_count = 0;
    std::optional<std::uint64_t> m_due_ms;
    std::uint64_t m_retry_ms = first_retry_ms;
    FloodTtl* m_flood = nullptr;

    const Request& back() const {
        return m_requests[m_count - 1];
    }

    /// Something new to send: send at the next poll, with the shortest backoff.
    void sooner() {
        m_due_ms.reset();
        m_retry_ms = first_retry_ms;
    }
};

using Outbox = BasicOutbox<chronicler::Chronicler>;

} // namespace bricks::tet::mini
