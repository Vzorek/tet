#pragma once

#include "bricks/disnet/network.hpp"
#include "bricks/tet/device_id.hpp"
#include "bricks/tet/radio/flood_ttl.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet {

/// The budget of `Airtime`; the defaults: 4 frames/s per resident, a burst of 4, a transfer share of 1
/// in 4. A token pays for `token_bytes`, so a larger frame spends as many tokens as its bytes take, but for the root's
/// transfer (`flat_transfer`). The root's rate grows with the devices it serves (`Airtime::serve`).
struct AirtimeConfig {
    std::uint32_t frames_per_second = 4;
    /// The root gets one frame a second more for every `devices_per_frame` devices it serves, up to
    /// `root_frames_per_second`: 16 at 96 devices and more.
    std::uint32_t devices_per_frame = 8;
    std::uint32_t root_frames_per_second = 16;
    std::uint32_t burst = 4;
    std::uint32_t transfer_share = 4; ///< The transfer is asked first at least once in this many tokens.
    /// Bytes one token pays for: an ESP-NOW v1 frame, larger than every frame of the budget's time. A frame costs
    /// ⌈bytes / token_bytes⌉ tokens, at least one (docs/radio.md).
    std::size_t token_bytes = 250;
    /// A frame of the transfer costs one token at `frames_per_second`, whatever its length and the rate: on the root,
    /// the only device that serves games and setups, so that their pieces go at up to `frames_per_second` and not at a
    /// sixth of it (docs/radio.md).
    bool flat_transfer = false;
    FloodTtlConfig flood{};
};

/**
 * @brief The resident's only radio scheduler: one token bucket for every frame the resident sends.
 *
 * Tokens accrue at `Config::frames_per_second` up to `Config::burst`. While a token is free, sources are asked in
 * fixed priority for one frame each; the first that writes one spends a token per `Config::token_bytes` it has, at
 * least one, and the bucket may go into debt for a large frame, which the following tokens pay back. The object
 * transfer is the last source and takes every token the others leave; while it has data it is also asked first at every
 * `Config::transfer_share`-th token, so it neither starves the session sources nor is starved by them. Frames are
 * counted per source. A source is asked only while the network is `writable` for its priority, so a frame it writes is
 * never refused.
 * Frames not sent to neighbours only are flooded with the TTL of `flood()`; uplink frames go toward the root. Every
 * frame carries its source's priority. See docs/radio.md.
 */
class Airtime {
  public:
    /// Fixed priorities, highest first, as in docs/radio.md.
    enum class Priority : std::uint8_t {
        Command = 1,      ///< The root's register push, flooded: a start, a pause, a session, a timeline event.
        Ack = 2,          ///< The root's acknowledgements of uplink events.
        Register = 3,     ///< Session control passed on between neighbours.
        Shared = 4,       ///< Shared values, before the events that changed them (`shared::Gossip`).
        Requests = 5,     ///< A resident's uplink events to the root.
        Transactions = 6, ///< Offers and answers of transactions between neighbours (games with a partial root).
        Session = 7,      ///< The session's own traffic: the state carrier, or the router of a game with a full root.
        Corrections = 8,  ///< A full root's pause corrections, at most one frame a second.
        Transfer = 9,     ///< Object adverts, wants and chunks; takes what the others leave.
    };

    using Config = AirtimeConfig;

    /// A frame a source wrote into the output: its size, and whether it goes to neighbours only instead of flooded.
    struct Frame {
        std::size_t bytes = 0;
        bool nearby = true;
        /// The devices it is for, which the mesh's header names (docs/radio.md); none: everyone it reaches. Views the
        /// source's own storage, valid until the source is asked again. Each after the first takes six of the frame's
        /// bytes (`room`).
        std::span<const DeviceId> to{};
    };

    /// The bytes a frame for `targets` devices may take: each target after the first takes six from the datagram.
    static constexpr std::size_t room(std::size_t limit, std::size_t targets) {
        const auto taken = targets > 1 ? (targets - 1) * disnet::mesh::target_bytes : 0;
        return limit > taken ? limit - taken : 0;
    }

    /**
     * @brief Something that sends frames. Asked only when a token is free, so it keeps what is due until then.
     */
    class Source {
      public:
        virtual ~Source() = default;

        /// Writes at most one frame into `output` and describes it, or nothing to give up the turn.
        virtual std::optional<Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) = 0;
    };

    /// A full root's device with shared values has the most, ten: five of Node and five of its session.
    static constexpr std::size_t max_sources = 12;

    using SendOptions = disnet::mesh::SendOptions;
    using SendResult = disnet::mesh::SendResult;

    /// Hands a frame to the network; may be empty.
    std::function<SendResult(const SendOptions&, std::span<const std::uint8_t>)> send;
    /// Whether the network takes the next frame of this network priority; empty: always.
    std::function<bool(std::uint8_t priority)> writable;

    /// The network's priority of a source's frames: 0, the most urgent, for the root's commands.
    static std::uint8_t priority(Priority priority) {
        return static_cast<std::uint8_t>(static_cast<std::uint8_t>(priority) - 1);
    }

    /// What a frame of a source is sent as: to the neighbours, toward the root (uplink frames), or flooded; to its
    /// targets, which this keeps until the next frame.
    SendOptions options(Priority source, const Frame& frame) {
        using disnet::mesh::Kind;

        if (frame.to.size() > disnet::mesh::max_targets)
            throw std::runtime_error("a frame names more devices than the mesh carries");

        for (std::size_t i = 0; i < frame.to.size(); ++i) {
            const auto bytes = id_bytes(frame.to[i]);
            std::copy(bytes.begin(), bytes.end(), m_targets[i].data());
        }

        const std::span<const disnet::mesh::StationId> targets(m_targets.data(), frame.to.size());

        if (frame.nearby)
            return {.kind = Kind::Neighborhood, .targets = targets, .priority = priority(source)};

        return {.kind = source == Priority::Requests ? Kind::Root : Kind::Flood,
                .ttl = m_flood.ttl(),
                .targets = targets,
                .priority = priority(source)};
    }

    /**
     * @param limit Largest frame the transport carries.
     */
    explicit Airtime(std::size_t limit, Config config = {})
        : m_config(config), m_flood(config.flood), m_frame(limit), m_rate(config.frames_per_second) {
        if (!config.frames_per_second || !config.burst || !config.transfer_share || !config.token_bytes ||
            !config.devices_per_frame)
            throw std::runtime_error("airtime needs a rate, a burst, a transfer share and a token size");
    }

    /**
     * @brief The root: the number of devices it serves now. Its rate is `Config::frames_per_second`, one frame a second
     * more for every `Config::devices_per_frame` of them, and at most `Config::root_frames_per_second`. Other devices
     * never call it and keep their rate.
     */
    void serve(std::size_t devices) {
        const auto grown = m_config.frames_per_second + devices / m_config.devices_per_frame;
        m_rate = static_cast<std::uint32_t>(
            std::max<std::size_t>(m_config.frames_per_second, std::min<std::size_t>(grown, m_config.root_frames_per_second)));
    }

    /// Frames a second this device may send now.
    std::uint32_t rate() const {
        return m_rate;
    }

    Airtime(const Airtime&) = delete;
    Airtime& operator=(const Airtime&) = delete;

    /**
     * @brief Adds a source until `detach`. Sources of equal priority are asked in the order they were attached.
     * @throws std::runtime_error If all slots are taken, or a second transfer source is attached.
     */
    void attach(Source& source, Priority priority) {
        if (m_count == max_sources)
            throw std::runtime_error("airtime sources exhausted");

        if (priority == Priority::Transfer && transfer())
            throw std::runtime_error("airtime has one transfer source");

        const auto position = std::find_if(m_entries.begin(), m_entries.begin() + m_count,
                                           [&](const Entry& entry) { return entry.priority > priority; });
        std::move_backward(position, m_entries.begin() + m_count, m_entries.begin() + m_count + 1);
        *position = {.source = &source, .priority = priority};
        ++m_count;
    }

    void detach(const Source& source) {
        const auto end = std::remove_if(m_entries.begin(), m_entries.begin() + m_count,
                                        [&](const Entry& entry) { return entry.source == &source; });
        m_count = static_cast<std::size_t>(end - m_entries.begin());
    }

    /// Sends while tokens are free and a source of priority `highest` or higher has a frame.
    void poll(std::uint64_t local_ms, Priority highest = Priority::Transfer) {
        m_flood.poll(local_ms);
        refill(local_ms);

        while (m_credit_ms >= static_cast<std::int64_t>(period_ms())) {
            const auto cost_ms = next(local_ms, highest);

            if (!cost_ms)
                break;

            m_credit_ms -= static_cast<std::int64_t>(cost_ms);
        }
    }

    /// Frames a source has sent since it was attached; 0 for one never attached.
    std::size_t sent(const Source& source) const {
        for (std::size_t i = 0; i < m_count; ++i) {
            if (m_entries[i].source == &source)
                return m_entries[i].sent;
        }

        return 0;
    }

    /// Bytes a source has sent since it was attached; 0 for one never attached.
    std::size_t bytes(const Source& source) const {
        for (std::size_t i = 0; i < m_count; ++i) {
            if (m_entries[i].source == &source)
                return m_entries[i].bytes;
        }

        return 0;
    }

    /// Frames sent since construction, by every source.
    std::size_t total() const {
        return m_total;
    }

    /// Bytes sent since construction, by every source.
    std::size_t total_bytes() const {
        return m_total_bytes;
    }

    /// Tokens a frame of `bytes` costs.
    std::size_t tokens(std::size_t bytes) const {
        return std::max<std::size_t>(1, (bytes + m_config.token_bytes - 1) / m_config.token_bytes);
    }

    /// The TTL of flooded frames and those toward the root.
    FloodTtl& flood() {
        return m_flood;
    }

    const FloodTtl& flood() const {
        return m_flood;
    }

  private:
    struct Entry {
        Source* source = nullptr;
        Priority priority = Priority::Transfer;
        std::size_t sent = 0;
        std::size_t bytes = 0;
    };

    Config m_config;
    FloodTtl m_flood;
    std::array<Entry, max_sources> m_entries{};
    std::size_t m_count = 0;
    std::vector<std::uint8_t> m_frame;
    std::array<disnet::mesh::StationId, disnet::mesh::max_targets> m_targets{}; ///< The last frame's targets.
    std::optional<std::uint64_t> m_refilled_ms; ///< Empty until the first poll, which starts with a full bucket.
    std::int64_t m_credit_ms = 0;               ///< Airtime saved, in milliseconds of the token period; below 0 in debt.
    std::uint32_t m_since_transfer = 0;         ///< Frames sent by other sources since the transfer last sent.
    std::size_t m_total = 0;
    std::size_t m_total_bytes = 0;
    std::uint32_t m_rate; ///< Frames a second: `Config::frames_per_second`, more on a root that serves many.

    std::uint64_t period_ms() const {
        return 1000 / m_rate;
    }

    void refill(std::uint64_t local_ms) {
        const auto full = period_ms() * m_config.burst;

        if (m_refilled_ms && local_ms >= *m_refilled_ms)
            m_credit_ms = std::min<std::int64_t>(static_cast<std::int64_t>(full),
                                                 m_credit_ms + static_cast<std::int64_t>(local_ms - *m_refilled_ms));
        else if (!m_refilled_ms)
            m_credit_ms = static_cast<std::int64_t>(full);

        m_refilled_ms = local_ms;
    }

    Entry* transfer() {
        const auto last = m_count ? &m_entries[m_count - 1] : nullptr;
        return last && last->priority == Priority::Transfer ? last : nullptr;
    }

    /// Sends the first source's frame; what it costs, in ms of the bucket, 0 if no source had one.
    std::uint64_t next(std::uint64_t local_ms, Priority highest) {
        // The transfer's share comes first: otherwise steady session traffic could take every token.
        auto* share = transfer();

        if (share && (m_since_transfer + 1 < m_config.transfer_share || highest < Priority::Transfer))
            share = nullptr;

        if (share) {
            if (const auto cost_ms = ask(*share, local_ms))
                return cost_ms;
        }

        for (std::size_t i = 0; i < m_count && m_entries[i].priority <= highest; ++i) {
            if (&m_entries[i] == share)
                continue;

            if (const auto cost_ms = ask(m_entries[i], local_ms))
                return cost_ms;
        }

        return 0;
    }

    std::uint64_t ask(Entry& entry, std::uint64_t local_ms) {
        if (writable && !writable(priority(entry.priority)))
            return 0;

        const auto frame = entry.source->poll(local_ms, m_frame);
        if (!frame)
            return 0;

        if (frame->bytes > room(m_frame.size(), frame->to.size()))
            throw std::runtime_error("an airtime source wrote past the frame");

        ++entry.sent;
        ++m_total;
        entry.bytes += frame->bytes;
        m_total_bytes += frame->bytes;
        m_since_transfer =
            entry.priority == Priority::Transfer ? 0 : std::min(m_since_transfer + 1, m_config.transfer_share);

        if (send)
            send(options(entry.priority, *frame), std::span<const std::uint8_t>(m_frame).first(frame->bytes));

        // A flat transfer frame costs an ordinary device's token, also on a root whose rate grew.
        if (entry.priority == Priority::Transfer && m_config.flat_transfer)
            return std::max<std::uint64_t>(1, 1000 / m_config.frames_per_second);

        return std::max<std::uint64_t>(1, tokens(frame->bytes) * period_ms());
    }
};

} // namespace bricks::tet
