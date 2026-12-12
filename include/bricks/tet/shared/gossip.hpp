#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/radio/frames.hpp"
#include "bricks/tet/shared/values.hpp"
#include "bricks/tet/trickle.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

/**
 * The radio frames of shared values: `0xc8` writes, `0xc9` the root's answer and `0xca` a digest of what the sender has
 * (docs/radio.md). Each names its session, by number.
 */
namespace bricks::tet::shared {

/// `0xc8`: writes, each after its length in one byte, as many as a frame that costs one token holds.
struct WriteFrame {
    static constexpr std::uint8_t tag = 0xc8;
    static constexpr std::size_t max_bytes = 250;

    /// Writes into `output` what `next` gives, until it gives none; the writes `take` is told of are in the frame.
    template <class Next, class Take>
    static std::optional<std::size_t> write(std::span<std::uint8_t> output, std::uint32_t session, Next&& next,
                                            Take&& take) {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), max_bytes)));
        writer.byte(tag);
        writer.number(session);
        std::optional<std::size_t> out;

        while (const auto item = next()) {
            writer.byte(static_cast<std::uint8_t>(Write::fixed_bytes + item->parts.size() * Write::part_bytes));

            if (!item->encode(writer))
                break;

            out = writer.size();
            take(*item);
        }

        return out;
    }

    /// Calls `visit` with each write of a frame of `session`, up to a malformed one.
    template <class Visit> static void read(std::span<const std::uint8_t> bytes, std::uint32_t session, Visit&& visit) {
        bayou::detail::PacketReader reader(bytes.subspan(1));
        std::uint32_t of = 0;

        if (!reader.number(of) || of != session)
            return;

        while (reader.remaining()) {
            std::uint8_t size = 0;
            reader.byte(size);
            const auto item = Write::decode(reader.take(size));

            // The organizer's are the root's alone to make.
            if (!reader.ok() || !item || item->device == organizer)
                return;

            visit(*item);
        }
    }
};

/// `0xc9`: a `Confirmation`, each counter followed by the byte count of its device's own values, then if any their class
/// and those bytes. `0xca`: the number of the last one its sender has, and the last writes it has heard of each device
/// whose writes are not all counted.
struct AnswerFrame {
    static constexpr std::uint8_t tag = 0xc9;
    static constexpr std::uint8_t digest_tag = 0xca;

    static std::optional<std::size_t> write(std::span<std::uint8_t> output, std::uint32_t session, std::uint8_t tag,
                                            const Confirmation& answer) {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        writer.byte(tag);
        writer.number(session);
        writer.value(answer.number, 4);

        if (tag != digest_tag) {
            writer.value(answer.since, 4);
            writer.byte(static_cast<std::uint8_t>(answer.values.size()));
        }

        for (const auto& value : answer.values) {
            writer.value(static_cast<std::uint32_t>(value.value), 4);
            writer.value(value.set_at, 4);
        }

        for (const auto& counter : answer.counters) {
            writer.value(counter.device, device_id_bytes);
            writer.value(counter.counted, 2);

            if (tag == digest_tag)
                continue;

            writer.byte(counter.owns);

            if (counter.owns) {
                writer.byte(counter.cls);
                writer.value(counter.own, counter.owns);
            }
        }

        return writer.ok() ? std::optional(writer.size()) : std::nullopt;
    }

    static std::optional<Confirmation> read(std::span<const std::uint8_t> bytes, std::uint32_t session) {
        bayou::detail::PacketReader reader(bytes);
        Confirmation out;
        std::uint32_t of = 0;
        std::uint8_t tag = 0, count = 0;
        reader.byte(tag);
        reader.number(of);
        reader.value(out.number, 4);

        if (tag != digest_tag) {
            reader.value(out.since, 4);
            reader.byte(count);
        }

        for (std::size_t i = 0; i < count && reader.ok(); ++i) {
            auto& value = out.values.emplace_back();
            reader.value(value.value, 4);
            reader.value(value.set_at, 4);
        }

        while (reader.ok() && reader.remaining()) {
            auto& counter = out.counters.emplace_back();
            reader.value(counter.device, device_id_bytes);
            reader.value(counter.counted, 2);

            if (tag == digest_tag)
                continue;

            reader.byte(counter.owns);

            if (counter.owns > Devices::max_bytes)
                return std::nullopt;

            if (counter.owns) {
                reader.byte(counter.cls);
                reader.value(counter.own, counter.owns);
            }
        }

        return reader.ok() && of == session ? std::optional(std::move(out)) : std::nullopt;
    }
};

/// What a resident has of the shared values: a device what `Held` has, the root what `Order` has.
class Store {
  public:
    virtual ~Store() = default;

    /// The number of the last answer.
    virtual std::uint32_t number() const = 0;

    /// The last answer, for those who have the one of number `since`; a device's is for all.
    virtual Confirmation answer(std::uint32_t since) = 0;

    /// The last write heard of each device whose writes are not all counted.
    virtual std::vector<Counter> uncounted() const = 0;

    /// The last write heard or counted, and the last counted, of `device`.
    virtual std::uint16_t heard(DeviceId device) const = 0;
    virtual std::uint16_t counted(DeviceId device) const = 0;

    /// A write to hand over, if it is held whole.
    virtual std::optional<Write> held(DeviceId device, std::uint16_t number) const = 0;

    /// Takes a write heard at session clock `session`; false if it is not the next of its device or there is no room.
    virtual bool take(const Write& write, std::uint32_t session) = 0;

    virtual void take(const Confirmation& answer, std::uint32_t session) = 0;

    /// Whether it takes no more writes; then it is silent, as asking for them would go on for ever.
    virtual bool stopped() const {
        return false;
    }
};

/**
 * @brief Spreads shared values: floods a device's own new writes and the root's answers, and repairs what neighbours
 * missed (docs/radio.md).
 *
 * A digest goes out on a Trickle timer. Whoever hears one that lacks something at least `settle_ms` old sends it to
 * the neighbours after a random wait, leaving out what a neighbour is heard sending first.
 */
class Gossip final : public Airtime::Source {
  public:
    static constexpr std::uint32_t settle_ms = 2000;
    static constexpr std::uint32_t wait_ms = 500;    ///< A repair waits at most this long.
    static constexpr std::uint32_t answer_ms = 1000; ///< The root floods its answers at least this far apart.
    static constexpr std::size_t max_devices = 170;  ///< That a digest names.
    static constexpr std::size_t answers = 4;        ///< An answer is enough for those who missed up to three.
    static constexpr Trickle::Config timing{
        .min_interval_ms = 1000,
        .max_interval_ms = 8000,
        .lonely_interval_ms = 4000,
        .lonely_after_ms = 20'000,
        .redundancy = 2,
    };

    /**
     * In `session`, on the device `own`, whose writes so far are not flooded again, or on the root, 0.
     * @param session_time The session clock at a local time.
     */
    Gossip(Store& store, std::uint32_t session, DeviceId own, const std::function<std::uint64_t()>& random,
           std::function<std::uint32_t(std::uint64_t local_ms)> session_time)
        : m_store(store), m_session(session), m_own(own), m_random(random), m_session_time(std::move(session_time)),
          m_trickle(random, timing), m_flooded(own ? store.heard(own) : 0), m_sample(store.number()),
          m_settled(m_sample) {}

    /// Takes a frame; false if it is not one of these.
    bool receive(std::span<const std::uint8_t> bytes, std::uint64_t now) {
        if (bytes.empty() || bytes[0] < WriteFrame::tag || bytes[0] > AnswerFrame::digest_tag)
            return false;

        if (bytes[0] == WriteFrame::tag) {
            WriteFrame::read(bytes, m_session, [&](const Write& write) { heard(write, now); });
            return true;
        }

        const auto frame = AnswerFrame::read(bytes, m_session);

        if (!frame)
            return true;

        if (bytes[0] == AnswerFrame::tag)
            answered(*frame, now);
        else
            compare(*frame, now);

        return true;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (m_store.stopped())
            return std::nullopt;

        sample(now);

        if (const auto bytes = m_own ? own_writes(output) : own_answer(now, output))
            return Airtime::Frame{.bytes = *bytes, .nearby = false};

        auto bytes = m_repair && now >= m_repair->due ? repair(output) : std::nullopt;

        if (!bytes && m_trickle.due(now)) {
            Confirmation digest{.number = m_store.number(), .values = {}, .counters = m_store.uncounted()};
            digest.counters.resize(std::min(digest.counters.size(), max_devices));
            bytes = AnswerFrame::write(output, m_session, AnswerFrame::digest_tag, digest);
        }

        return bytes ? std::optional(Airtime::Frame{.bytes = *bytes, .nearby = true}) : std::nullopt;
    }

  private:
    /// What neighbours are to be sent.
    struct Repair {
        std::uint64_t due = 0;
        std::uint32_t number = 0;     ///< The last answer they have,
        std::vector<Counter> writes;  ///< and the last write, of each device whose later ones they lack.

        void sent(const Write& write) {
            for (auto& at : writes) {
                if (at.device == write.device && at.counted + 1 == write.number)
                    at.counted = write.number;
            }
        }
    };

    Store& m_store;
    std::uint32_t m_session;
    DeviceId m_own;
    std::function<std::uint64_t()> m_random;
    std::function<std::uint32_t(std::uint64_t)> m_session_time;
    Trickle m_trickle;
    std::uint16_t m_flooded;             ///< A device's last own write flooded.
    std::vector<std::uint32_t> m_answers; ///< The numbers of the root's last answers, oldest first.
    std::uint64_t m_answered_ms = 0;
    std::optional<Repair> m_repair;
    std::uint64_t m_learnt_ms = 0;  ///< When something new was heard last.
    std::uint64_t m_sampled_ms = 0; ///< When `m_sample` was the last answer's number.
    std::uint32_t m_sample;
    std::uint32_t m_settled; ///< The number of an answer this resident has had for `settle_ms`.

    void sample(std::uint64_t now) {
        if (now < m_sampled_ms + settle_ms)
            return;

        m_sampled_ms = now;
        m_settled = std::exchange(m_sample, m_store.number());
    }

    void heard(const Write& write, std::uint64_t now) {
        if (m_repair)
            m_repair->sent(write);

        if (m_store.take(write, m_session_time(now)))
            m_learnt_ms = now;
    }

    void answered(const Confirmation& answer, std::uint64_t now) {
        if (m_repair && answer.since <= m_repair->number)
            m_repair->number = std::max(m_repair->number, answer.number);

        const auto before = m_store.number();
        m_store.take(answer, m_session_time(now));

        if (m_store.number() != before)
            m_learnt_ms = now;
    }

    /// A neighbour's digest.
    void compare(const Confirmation& theirs, std::uint64_t now) {
        const auto number = m_store.number();
        Repair lacking{.due = now + m_random() % wait_ms, .number = theirs.number, .writes = {}};

        // One that knows a newer answer may have forgotten writes it counts: that answer comes first.
        for (const auto& mine : theirs.number <= number ? m_store.uncounted() : std::vector<Counter>{}) {
            const auto last = std::max(theirs.counted(mine.device), m_store.counted(mine.device));

            if (last < mine.counted && settled(mine.device, last + 1, now))
                lacking.writes.push_back({mine.device, last});
        }

        const auto lacks = theirs.number < m_settled || !lacking.writes.empty();

        if (lacks)
            schedule(std::move(lacking));

        const auto behind =
            theirs.number > number || std::ranges::any_of(theirs.counters, [&](const Counter& counter) {
                return counter.counted > m_store.heard(counter.device);
            });

        // What is on its way to this resident it need not ask for.
        if (behind && now >= m_learnt_ms + settle_ms)
            m_trickle.inconsistent(now);
        else if (behind || lacks)
            m_trickle.heard(now);
        else
            m_trickle.consistent(now);
    }

    /// Whether the write is one to hand over that happened `settle_ms` ago, so that its flood is past. One of a clock
    /// ahead counts as long ago, or it would not be handed over until then.
    bool settled(DeviceId device, std::uint16_t number, std::uint64_t now) const {
        const auto write = m_store.held(device, number);
        return write && m_session_time(now) - write->when >= settle_ms;
    }

    /// Adds what a neighbour lacks to what is to be sent.
    void schedule(Repair lacking) {
        if (!m_repair) {
            m_repair = std::move(lacking);
            return;
        }

        m_repair->number = std::min(m_repair->number, lacking.number);

        for (const auto& item : lacking.writes) {
            const auto at = std::ranges::find(m_repair->writes, item.device, &Counter::device);

            if (at == m_repair->writes.end())
                m_repair->writes.push_back(item);
            else
                at->counted = std::min(at->counted, item.counted);
        }
    }

    std::optional<std::size_t> repair(std::span<std::uint8_t> output) {
        if (m_repair->number < m_settled) {
            m_repair->number = m_store.number();
            return AnswerFrame::write(output, m_session, AnswerFrame::tag, m_store.answer(0));
        }

        const auto next = [&]() -> std::optional<Write> {
            for (auto& at : m_repair->writes) {
                at.counted = std::max(at.counted, m_store.counted(at.device));

                if (auto write = m_store.held(at.device, at.counted + 1))
                    return write;
            }

            return std::nullopt;
        };
        const auto out = WriteFrame::write(output, m_session, next, [&](const Write& write) { m_repair->sent(write); });

        if (!out)
            m_repair.reset();

        return out;
    }

    std::optional<std::size_t> own_writes(std::span<std::uint8_t> output) {
        const auto last = m_store.heard(m_own);

        const auto next = [&]() -> std::optional<Write> {
            // Combined ones and those counted already are not there to send.
            for (; m_flooded < last; ++m_flooded) {
                if (auto write = m_store.held(m_own, m_flooded + 1))
                    return write;
            }

            return std::nullopt;
        };
        return WriteFrame::write(output, m_session, next, [&](const Write& write) { m_flooded = write.number; });
    }

    std::optional<std::size_t> own_answer(std::uint64_t now, std::span<std::uint8_t> output) {
        const auto number = m_store.number();

        if (number == (m_answers.empty() ? 0 : m_answers.back()) ||
            (m_answered_ms && now < m_answered_ms + answer_ms))
            return std::nullopt;

        const auto since = m_answers.empty() ? 0 : m_answers.front();
        const auto bytes = AnswerFrame::write(output, m_session, AnswerFrame::tag, m_store.answer(since));
        m_answered_ms = now;

        // An answer that does not fit is not sent, so it is tried again `answer_ms` later, not taken as given.
        if (!bytes)
            return std::nullopt;

        if (m_answers.size() == answers)
            m_answers.erase(m_answers.begin());

        m_answers.push_back(number);
        return bytes;
    }
};

} // namespace bricks::tet::shared
