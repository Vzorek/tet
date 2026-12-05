#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/radio/uplink.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief In a game with a partial root, a device's requests to the root that are not acknowledged yet, at most 8: the
 * events of its `Uplink`.
 *
 * The uplink sends them (tet/docs/radio.md#uplink); a request is one event, its u8 type and data words as varints.
 * Sequences count from 1 per run. The durable outbox is the device journal's unsynced `R` records: a request that
 * carries its record's handle has it marked synced when acknowledged, and after a restart the outbox is given those
 * records again. See tet/docs/partial-root-games.md#requests.
 */
template <chronicler::Journal Log> class BasicOutbox final : public Airtime::Source, private Uplink::Events {
  public:
    static constexpr std::size_t capacity = 8;
    /// The most data one request has: a lone request in a frame.
    static constexpr std::size_t max_data_bytes = frame_bytes - request_fixed_bytes;

    /// One unacknowledged request, its data as varints.
    struct Request {
        std::uint32_t sequence = 0;
        std::uint8_t type = 0;
        std::uint16_t words = 0;
        std::vector<std::uint8_t> data{}; ///< Only what the data takes: a lone request may take most of a frame.
        std::optional<typename BasicDeviceJournal<Log>::Handle> handle{}; ///< Its `R` record, if journaled.

        /// A request with `data`, not numbered yet; nothing if the data cannot fit one frame or one record's words.
        static std::optional<Request> make(std::uint8_t type, std::span<const std::uint32_t> data) {
            if (data.size() > bayou::device_limits::record_words)
                return std::nullopt;

            Request out{.type = type, .words = static_cast<std::uint16_t>(data.size())};
            out.data.resize(max_data_bytes);
            bayou::detail::PacketWriter writer(out.data);

            for (const auto word : data) {
                if (!writer.number(word))
                    return std::nullopt;
            }

            out.data.resize(writer.size());
            out.data.shrink_to_fit();
            return out;
        }

        /// The data words, into `out`.
        std::span<const std::uint32_t> decode(std::span<std::uint32_t> out) const {
            bayou::detail::PacketReader reader{std::span<const std::uint8_t>(data)};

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
        m_journal = journal;
        m_made = made;
        m_count = 0;
        m_open = true;
        m_uplink.open(run, owner, *this, acked);
    }

    void close() {
        m_open = false;
        m_count = 0;
        m_uplink.close();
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
        m_uplink.sooner();
        return true;
    }

    /// Restores a request the journal holds unacknowledged, in sequence order; false if it does not follow.
    bool restore(const Request& request) {
        if (!m_open || full() || request.sequence <= acked() || (m_count && request.sequence != back().sequence + 1) ||
            request.sequence > m_made)
            return false;

        m_requests[m_count++] = request;
        m_uplink.sooner();
        return true;
    }

    /// Takes the root's acknowledgement of everything up to `sequence`.
    void acknowledge(std::uint32_t sequence) {
        m_uplink.acknowledge(sequence);
    }

    /// Takes an ack frame; false if it is not one.
    bool receive(std::span<const std::uint8_t> bytes) {
        return m_uplink.receive(bytes);
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        return m_uplink.poll(now, output);
    }

    std::span<const Request> requests() const {
        return std::span(m_requests).first(m_count);
    }

    /// Sequence of the last request made in this run.
    std::uint32_t made() const override {
        return m_made;
    }

    /// Highest sequence the root has acknowledged.
    std::uint32_t acked() const {
        return m_uplink.acked();
    }

    /// Where to report a frame sent again because the last went unacknowledged.
    void report(FloodTtl& flood) {
        m_uplink.report(flood);
    }

  private:
    bool m_open = false;
    BasicDeviceJournal<Log>* m_journal = nullptr;
    std::uint32_t m_made = 0;
    std::array<Request, capacity> m_requests{};
    std::size_t m_count = 0;
    Uplink m_uplink;

    const Request& back() const {
        return m_requests[m_count - 1];
    }

    /// A request as an uplink event: its type, then its data words as varints.
    std::optional<std::size_t> write(std::uint32_t sequence, std::span<std::uint8_t> output) const override {
        if (!m_count || sequence < m_requests[0].sequence || sequence > back().sequence)
            return std::nullopt;

        const auto& request = m_requests[sequence - m_requests[0].sequence];

        if (output.size() < 1u + request.data.size())
            return std::nullopt;

        output[0] = request.type;
        std::copy(request.data.begin(), request.data.end(), output.begin() + 1);
        return 1u + request.data.size();
    }

    void acknowledged(std::uint32_t sequence) override {
        // In order, oldest first, so a power cut leaves the journal's synced requests a prefix.
        for (std::size_t i = 0; m_journal && i < m_count && m_requests[i].sequence <= sequence; ++i) {
            if (m_requests[i].handle)
                m_journal->log().mark_synced(*m_requests[i].handle);
        }

        const auto kept = std::remove_if(m_requests.begin(), m_requests.begin() + m_count,
                                         [&](const Request& request) { return request.sequence <= sequence; });
        m_count = static_cast<std::size_t>(kept - m_requests.begin());
    }
};

using Outbox = BasicOutbox<chronicler::Chronicler>;

} // namespace bricks::tet::partial
