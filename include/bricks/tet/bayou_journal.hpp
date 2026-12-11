#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/tet/device_journal.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace bricks::tet {

/** Durable bounded recovery log: `B` frames in the device journal, or in a Chronicler log of its own.
 *
 * The owner supplies a COMPLETE recovery image: committed state, tentative
 * operations, stable contributions, deduplication and causal evidence, seals,
 * local sequence/clock and authority receipt times. This class compacts disk
 * records, not that semantic state. It never infers disposability from a join,
 * an acknowledgement, or Chronicler's advisory flags.
 *
 * On a `DeviceJournal` (a device's history): one serialized owner, the device
 * journal, in its session's session. Recovery skips the journal's other records;
 * the discard rule (a frame older than the newest checkpoint) is the journal's
 * `Records` policy while this journal lives, and writes are refused once the
 * device has started another session. On a Chronicler log of its own (`LocalLog`,
 * until it moves onto the device journal): one serialized owner, one session,
 * and every record must be a frame. Recover before appending. Callbacks run
 * under the Chronicler lock and must not re-enter it. Publish/acknowledge only
 * after append returns. After an exception during recovery or writing, reload.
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
        check(limits);
    }

    /// Frames in the device journal's current session.
    BayouJournal(DeviceJournal& journal, Limits limits)
        : m_log(journal.log()), m_device(&journal), m_limits(limits), m_session(journal.log().session_id()) {
        check(limits);
    }

    ~BayouJournal() {
        if (m_device && m_installed && m_device->log().session_id() == m_session)
            m_device->use(nullptr);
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
        each(
            [this](std::span<const std::uint8_t> bytes) {
                const auto frame = parse(bytes);
                if (frame.checkpoint) {
                    m_checkpoint = frame.serial;
                    return false;
                }

                return true;
            },
            chronicler::Chronicler::IterationOrder::NewestFirst);

        bool started = false;
        each(
            [&](std::span<const std::uint8_t> bytes) {
                const auto frame = parse(bytes);
                if (!started) {
                    if (m_checkpoint != 0 && frame.serial != m_checkpoint)
                        return true;

                    const auto expected = m_checkpoint != 0 ? m_checkpoint : 1;
                    if (frame.serial != expected)
                        throw std::runtime_error("Bayou journal missing recovery prefix");

                    m_serial = frame.serial - 1;
                    started = true;
                }

                if (m_serial == std::numeric_limits<std::uint32_t>::max() || frame.serial != m_serial + 1)
                    throw std::runtime_error("Bayou journal non-contiguous recovery suffix");

                apply(frame.checkpoint, frame.payload);
                m_serial = frame.serial;
                return true;
            },
            chronicler::Chronicler::IterationOrder::OldestFirst);

        // From now on the device journal may overwrite frames this journal no longer needs.
        if (m_device) {
            m_device->use(&m_policy);
            m_installed = true;
        }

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
    static constexpr std::uint8_t kind = 'B';

    struct Frame {
        bool checkpoint;
        std::uint32_t serial;
        std::span<const std::uint8_t> payload;
    };

    /// The device journal's overwrite rule for this journal's frames.
    class Policy final : public DeviceJournal::Records {
      public:
        explicit Policy(const BayouJournal& journal) : m_journal(journal) {}

        bool discardable(const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes) const override {
            return !bytes.empty() && bytes[0] == kind && m_journal.parse(bytes).serial < m_journal.m_checkpoint;
        }

      private:
        const BayouJournal& m_journal;
    };

    chronicler::Chronicler& m_log;
    DeviceJournal* m_device = nullptr;
    Limits m_limits;
    Policy m_policy{*this};
    std::uint32_t m_serial = 0;
    std::uint32_t m_checkpoint = 0;
    bool m_ready = false;
    bool m_faulted = false;
    bool m_installed = false;

    void check(Limits limits) const {
        const auto valid = [this](std::size_t size) {
            return m_log.max_record_size() > header_size && size > 0 && size <= m_log.max_record_size() - header_size;
        };

        if (!valid(limits.max_record_bytes) || !valid(limits.max_checkpoint_bytes))
            throw std::invalid_argument("invalid Bayou journal limits");
    }

    /// Calls `visit(bytes)` for each frame of the session, in `order`, until it returns false. In the device journal the
    /// session's other records are skipped; a log of its own holds nothing else.
    template <class Visit> void each(Visit&& visit, chronicler::Chronicler::IterationOrder order) {
        if (m_device) {
            m_device->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes,
                                  std::size_t) { return bytes[0] != kind || visit(bytes); },
                              order);
            return;
        }

        m_log.iterate([](const auto&, auto bytes,
                         void* raw) { return (*static_cast<std::remove_reference_t<Visit>*>(raw))(bytes); },
                      &visit, chronicler::Chronicler::IterationScope::CurrentSession, order);
    }

    Frame parse(std::span<const std::uint8_t> bytes) const {
        if (bytes.size() <= header_size || bytes[0] != kind || bytes[1] != 1 || bytes[2] > 1)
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

    /// The discard rule on a log of its own.
    static bool discard(const chronicler::Chronicler::IterationEntry& entry, std::span<const std::uint8_t> bytes,
                        void* raw) {
        auto& self = *static_cast<BayouJournal*>(raw);
        // Never retire another session/session's data as a side effect.
        if (entry.session_id != self.m_session)
            return false;

        return self.parse(bytes).serial < self.m_checkpoint;
    }

    /// On the device journal: the session this journal was opened in.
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
        frame[0] = kind;
        frame[1] = 1;
        frame[2] = checkpoint ? 1 : 0;
        for (unsigned i = 0; i < 4; ++i)
            frame[3 + i] = static_cast<std::uint8_t>(serial >> (8 * i));

        std::copy(bytes.begin(), bytes.end(), frame.begin() + header_size);
        const auto reserve = checkpoint ? 0 : m_limits.max_checkpoint_bytes + header_size;

        // A frame of a session that has ended would be the first of the next session's history.
        if (m_device && m_device->log().session_id() != m_session)
            throw std::runtime_error("the device journal has moved to another session");

        if (!m_device)
            m_session = m_log.session_id();

        m_faulted = true;
        const auto handle = m_device ? m_device->append(frame, false, reserve)
                                     : m_log.push_preserving(frame, false, reserve, discard, this);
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
