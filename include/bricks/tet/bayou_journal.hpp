#pragma once

#include "bricks/chronicler.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace bricks::tet {

/** Durable bounded recovery log, using the existing Chronicler partition.
 *
 * The owner supplies a COMPLETE recovery image: committed state, tentative
 * operations, stable contributions, deduplication and causal evidence, seals,
 * local sequence/clock and authority receipt times. This class compacts disk
 * records, not that semantic state. It never infers disposability from a join,
 * an acknowledgement, or Chronicler's advisory flags.
 *
 * One serialized owner, one session; do not interleave legacy Journal/raw
 * Chronicler writes or GC. Recover before appending. Callbacks run under the
 * Chronicler lock and must not re-enter it. Publish/acknowledge only after
 * append returns. After an exception during recovery or writing, reload.
 */
class BayouJournal {
  public:
    /// The record was definitely not accepted; checkpoint and retry are safe.
    class CapacityError : public std::runtime_error {
      public:
        CapacityError() : std::runtime_error("Bayou journal full; live history and checkpoint reserve protected") {}
    };

    struct Limits {
        std::size_t max_record_bytes;
        std::size_t max_checkpoint_bytes;
    };

    BayouJournal(chronicler::Chronicler& log, Limits limits) : m_log(log), m_limits(limits) {
        const auto valid = [&log](std::size_t size) {
            return log.max_record_size() > header_size && size > 0 && size <= log.max_record_size() - header_size;
        };
        if (!valid(limits.max_record_bytes) || !valid(limits.max_checkpoint_bytes))
            throw std::invalid_argument("invalid Bayou journal limits");
    }

    BayouJournal(const BayouJournal&) = delete;
    BayouJournal& operator=(const BayouJournal&) = delete;
    BayouJournal(BayouJournal&&) = delete;
    BayouJournal& operator=(BayouJournal&&) = delete;

    /** Stream the latest complete image, then its suffix, using one record scratch. */
    template <class Apply> void recover(Apply&& apply) {
        if (m_ready || m_faulted)
            throw std::runtime_error("Bayou journal requires a fresh owner for recovery");

        m_faulted = true;
        // First find a complete checkpoint. Chronicler omits torn records.
        m_log.iterate(
            [](const auto&, auto bytes, void* raw) {
                auto& self = *static_cast<BayouJournal*>(raw);
                const auto frame = self.parse(bytes);
                if (frame.checkpoint) {
                    self.m_checkpoint = frame.serial;
                    return false;
                }

                return true;
            },
            this, chronicler::Chronicler::IterationScope::CurrentSession,
            chronicler::Chronicler::IterationOrder::NewestFirst);

        struct Context {
            BayouJournal* self;
            std::remove_reference_t<Apply>* apply;
            bool started = false;
        };
        Context context{this, &apply};
        m_log.iterate(
            [](const auto&, auto bytes, void* raw) {
                auto& ctx = *static_cast<Context*>(raw);
                auto& self = *ctx.self;
                const auto frame = self.parse(bytes);
                if (!ctx.started) {
                    if (self.m_checkpoint != 0 && frame.serial != self.m_checkpoint)
                        return true;

                    const auto expected = self.m_checkpoint != 0 ? self.m_checkpoint : 1;
                    if (frame.serial != expected)
                        throw std::runtime_error("Bayou journal missing recovery prefix");

                    self.m_serial = frame.serial - 1;
                    ctx.started = true;
                }

                if (self.m_serial == std::numeric_limits<std::uint32_t>::max() || frame.serial != self.m_serial + 1)
                    throw std::runtime_error("Bayou journal non-contiguous recovery suffix");

                (*ctx.apply)(frame.checkpoint, frame.payload);
                self.m_serial = frame.serial;
                return true;
            },
            &context);
        m_faulted = false;
        m_ready = true;
    }

    /** Reserve a whole successor sector for a future complete checkpoint. */
    void append(std::span<const std::uint8_t> bytes) {
        write(bytes, false);
    }

    /** Supersedes older disk records only after Chronicler commits its CRC. */
    void checkpoint(std::span<const std::uint8_t> bytes) {
        write(bytes, true);
    }

    std::uint32_t serial() const {
        return m_serial;
    }

    std::uint32_t checkpoint_serial() const {
        return m_checkpoint;
    }

  private:
    static constexpr std::size_t header_size = 7;
    struct Frame {
        bool checkpoint;
        std::uint32_t serial;
        std::span<const std::uint8_t> payload;
    };
    chronicler::Chronicler& m_log;
    Limits m_limits;
    std::uint32_t m_serial = 0;
    std::uint32_t m_checkpoint = 0;
    bool m_ready = false;
    bool m_faulted = false;

    Frame parse(std::span<const std::uint8_t> bytes) const {
        if (bytes.size() <= header_size || bytes[0] != 'B' || bytes[1] != 1 || bytes[2] > 1)
            throw std::runtime_error("foreign or invalid Bayou journal record");

        std::uint32_t serial = 0;
        for (unsigned i = 0; i < 4; ++i)
            serial |= static_cast<std::uint32_t>(bytes[3 + i]) << (8 * i);

        const bool checkpoint = bytes[2] == 1;
        if (serial == 0 ||
            bytes.size() - header_size > (checkpoint ? m_limits.max_checkpoint_bytes : m_limits.max_record_bytes))
            throw std::runtime_error("Bayou journal record exceeds recovery limits");

        return {.checkpoint = checkpoint, .serial = serial, .payload = bytes.subspan(header_size)};
    }

    static bool discard(const chronicler::Chronicler::IterationEntry& entry, std::span<const std::uint8_t> bytes,
                        void* raw) {
        auto& self = *static_cast<BayouJournal*>(raw);
        // Never retire another run/session's data as a side effect.
        if (entry.session_id != self.m_session)
            return false;

        return self.parse(bytes).serial < self.m_checkpoint;
    }

    std::uint8_t m_session = 0;

    void write(std::span<const std::uint8_t> bytes, bool checkpoint) {
        if (!m_ready || m_faulted)
            throw std::runtime_error("recover Bayou journal before writing");

        if (bytes.empty() || bytes.size() > (checkpoint ? m_limits.max_checkpoint_bytes : m_limits.max_record_bytes))
            throw std::runtime_error("Bayou record exceeds configured byte limit; fragmentation is disabled");

        if (m_serial == std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("Bayou journal serial exhausted");

        const auto serial = m_serial + 1;
        std::vector<std::uint8_t> frame(header_size + bytes.size());
        frame[0] = 'B';
        frame[1] = 1;
        frame[2] = checkpoint ? 1 : 0;
        for (unsigned i = 0; i < 4; ++i)
            frame[3 + i] = static_cast<std::uint8_t>(serial >> (8 * i));

        std::copy(bytes.begin(), bytes.end(), frame.begin() + header_size);
        m_session = m_log.session_id();
        m_faulted = true;
        const auto handle = m_log.push_preserving(
            frame, false, checkpoint ? 0 : m_limits.max_checkpoint_bytes + header_size, discard, this);
        if (!handle) {
            m_faulted = false;
            throw CapacityError();
        }

        m_serial = serial;
        if (checkpoint)
            m_checkpoint = serial;

        m_faulted = false;
    }
};

} // namespace bricks::tet
