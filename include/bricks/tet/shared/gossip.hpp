#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device_limits.hpp"
#include "bricks/tet/radio/frames.hpp"
#include "bricks/tet/shared/values.hpp"
#include "bricks/tet/trickle.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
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

/// One page of the root's answer: page `page` of `pages`. The first holds the values; the counters are spread over all.
/// `key` is a hash of the whole answer, so that pages of two different answers are never put together.
struct Page {
    Confirmation answer;
    std::uint32_t page = 0;
    std::uint32_t pages = 1;
    std::uint32_t key = 0;
};

/// What a digest says: the number of the last answer its sender has, and the last writes it has heard of devices whose
/// writes are not all counted; of all of them if `complete`, else of some.
struct Digest {
    std::uint32_t number = 0;
    std::vector<Counter> counters;
    bool complete = true;

    /// Its counter of `device`, if it names it.
    std::optional<WriteNumber> named(DeviceId device) const {
        const auto at = std::ranges::find(counters, device, &Counter::device);
        return at == counters.end() ? std::nullopt : std::optional(at->counted);
    }
};

/**
 * `0xc9`: a page of the root's answer: its number, since, the page's number and the count of pages as varints, the
 * answer's key (`key`), the count of values and the values (on the first page only), then counters, each followed by the
 * byte count of its device's own values, then if any their class and those bytes. An answer takes as many pages as its
 * counters need.
 * `0xca`: a digest: the number of the last answer its sender has, whether it is complete, then device and last write
 * heard of devices whose writes are not all counted, as many as one frame holds; a sender with more names them in
 * turns.
 */
struct AnswerFrame {
    static constexpr std::uint8_t tag = 0xc9;
    static constexpr std::uint8_t digest_tag = 0xca;
    /// A page before its values and counters, at its widest: tag, session, number, since, page, pages, key and value
    /// count.
    static constexpr std::size_t page_header_bytes = 1 + 5 + 4 + 4 + 5 + 5 + 4 + 1;
    /// A digest before its counters, at its widest: tag, session, number and whether it is complete.
    static constexpr std::size_t digest_header_bytes = 1 + 5 + 4 + 1;
    /// The devices one digest names.
    static constexpr std::size_t digest_devices = (frame_bytes - digest_header_bytes) / (device_id_bytes + write_number_bytes);

    static_assert(page_header_bytes + bayou::device_limits::game_values * 8 <= frame_bytes,
                  "the values of the game fit the first page");

    /// A hash of all of `answer` (FNV-1a), which each of its pages carries.
    static std::uint32_t key(const Confirmation& answer) {
        std::uint32_t out = 2166136261u;
        const auto mix = [&](std::uint64_t value, std::size_t bytes) {
            for (std::size_t i = 0; i < bytes; ++i)
                out = (out ^ static_cast<std::uint8_t>(value >> (8 * i))) * 16777619u;
        };

        mix(answer.number, 4);
        mix(answer.since, 4);

        for (const auto& value : answer.values) {
            mix(static_cast<std::uint32_t>(value.value), 4);
            mix(value.set_at, 4);
        }

        for (const auto& counter : answer.counters) {
            mix(counter.device, device_id_bytes);
            mix(counter.counted, write_number_bytes);
            mix(counter.owns, 1);
            mix(counter.owns ? counter.cls : 0, 1);
            mix(counter.owns ? counter.own : 0, 4);
        }

        return out;
    }

    /// What `counter` takes in a page.
    static std::size_t bytes(const Counter& counter) {
        return device_id_bytes + write_number_bytes + 1 + (counter.owns ? 1 + counter.owns : 0);
    }

    /// The first counter of each page of `answer`, in pages of at most `room` bytes.
    static std::vector<std::size_t> split(const Confirmation& answer, std::size_t room = frame_bytes) {
        std::vector<std::size_t> out{0};
        auto used = page_header_bytes + 8 * answer.values.size();

        for (std::size_t i = 0; i < answer.counters.size(); ++i) {
            const auto size = bytes(answer.counters[i]);

            if (used + size > room) {
                out.push_back(i);
                used = page_header_bytes;
            }

            used += size;
        }

        return out;
    }

    /// Page `page` of `answer`, whose pages begin at `starts` (`split`).
    static std::optional<std::size_t> write(std::span<std::uint8_t> output, std::uint32_t session,
                                            const Confirmation& answer, std::span<const std::size_t> starts,
                                            std::size_t page) {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        writer.byte(tag);
        writer.number(session);
        writer.value(answer.number, 4);
        writer.value(answer.since, 4);
        writer.number(static_cast<std::uint32_t>(page));
        writer.number(static_cast<std::uint32_t>(starts.size()));
        writer.value(starts.size() > 1 ? key(answer) : 0, 4);
        writer.byte(static_cast<std::uint8_t>(page ? 0 : answer.values.size()));

        for (const auto& value : page ? std::span<const Value>{} : std::span<const Value>(answer.values)) {
            writer.value(static_cast<std::uint32_t>(value.value), 4);
            writer.value(value.set_at, 4);
        }

        const auto end = page + 1 < starts.size() ? starts[page + 1] : answer.counters.size();

        for (auto i = starts[page]; i < end; ++i) {
            const auto& counter = answer.counters[i];
            writer.value(counter.device, device_id_bytes);
            writer.value(counter.counted, write_number_bytes);
            writer.byte(counter.owns);

            if (counter.owns) {
                writer.byte(counter.cls);
                writer.value(counter.own, counter.owns);
            }
        }

        return writer.ok() ? std::optional(writer.size()) : std::nullopt;
    }

    /// An answer of one page, which it must fit.
    static std::optional<std::size_t> write(std::span<std::uint8_t> output, std::uint32_t session,
                                            const Confirmation& answer) {
        const std::array<std::size_t, 1> starts{0};
        return write(output, session, answer, starts, 0);
    }

    static std::optional<Page> read(std::span<const std::uint8_t> bytes, std::uint32_t session) {
        bayou::detail::PacketReader reader(bytes);
        Page out;
        std::uint32_t of = 0;
        std::uint8_t tag = 0, count = 0;
        reader.byte(tag);
        reader.number(of);
        reader.value(out.answer.number, 4);
        reader.value(out.answer.since, 4);
        reader.number(out.page);
        reader.number(out.pages);
        reader.value(out.key, 4);
        reader.byte(count);

        if (!reader.ok() || tag != AnswerFrame::tag || of != session || out.page >= out.pages || (out.page && count))
            return std::nullopt;

        for (std::size_t i = 0; i < count && reader.ok(); ++i) {
            auto& value = out.answer.values.emplace_back();
            reader.value(value.value, 4);
            reader.value(value.set_at, 4);
        }

        while (reader.ok() && reader.remaining()) {
            auto& counter = out.answer.counters.emplace_back();
            reader.value(counter.device, device_id_bytes);
            reader.value(counter.counted, write_number_bytes);
            reader.byte(counter.owns);

            if (counter.owns > Devices::max_bytes)
                return std::nullopt;

            if (counter.owns) {
                reader.byte(counter.cls);
                reader.value(counter.own, counter.owns);
            }
        }

        return reader.ok() ? std::optional(std::move(out)) : std::nullopt;
    }

    /// A digest of `counters`, as many as fit from the first.
    static std::size_t write(std::span<std::uint8_t> output, std::uint32_t session, const Digest& digest) {
        bayou::detail::PacketWriter writer(output.first(std::min(output.size(), frame_bytes)));
        writer.byte(digest_tag);
        writer.number(session);
        writer.value(digest.number, 4);
        writer.byte(digest.complete ? 1 : 0);

        for (const auto& counter : std::span(digest.counters).first(std::min(digest.counters.size(), digest_devices))) {
            writer.value(counter.device, device_id_bytes);
            writer.value(counter.counted, write_number_bytes);
        }

        return writer.size();
    }

    static std::optional<Digest> read_digest(std::span<const std::uint8_t> bytes, std::uint32_t session) {
        bayou::detail::PacketReader reader(bytes);
        Digest out;
        std::uint32_t of = 0;
        std::uint8_t tag = 0, complete = 0;
        reader.byte(tag);
        reader.number(of);
        reader.value(out.number, 4);
        reader.byte(complete);
        out.complete = complete != 0;

        while (reader.ok() && reader.remaining()) {
            auto& counter = out.counters.emplace_back();
            reader.value(counter.device, device_id_bytes);
            reader.value(counter.counted, write_number_bytes);
        }

        return reader.ok() && tag == digest_tag && of == session ? std::optional(std::move(out)) : std::nullopt;
    }
};

/**
 * @brief Puts the pages of answers together: an answer counts only once all its pages are there, as its values hold
 * every write that its counters count. It keeps the pages of the newest few answers.
 */
class Pages {
  public:
    static constexpr std::size_t answers = 4;

    /// Takes a page; the answer, once its last page is there.
    std::optional<Confirmation> take(Page page) {
        if (page.pages == 1)
            return std::move(page.answer);

        auto at = std::ranges::find_if(m_answers, [&](const Answer& answer) {
            return answer.key == page.key && answer.whole.number == page.answer.number &&
                   answer.whole.since == page.answer.since && answer.got.size() == page.pages;
        });

        if (at == m_answers.end()) {
            if (m_answers.size() == answers)
                m_answers.erase(std::ranges::min_element(m_answers, {}, [](const Answer& answer) {
                    return answer.whole.number;
                }));

            m_answers.push_back({.whole = {.number = page.answer.number, .since = page.answer.since, .values = {}, .counters = {}},
                                 .got = std::vector<bool>(page.pages),
                                 .key = page.key});
            at = m_answers.end() - 1;
        }

        if (at->got[page.page])
            return std::nullopt;

        at->got[page.page] = true;

        if (page.page == 0)
            at->whole.values = std::move(page.answer.values);

        at->whole.counters.insert(at->whole.counters.end(), page.answer.counters.begin(), page.answer.counters.end());

        if (std::ranges::find(at->got, false) != at->got.end())
            return std::nullopt;

        auto out = std::move(at->whole);
        m_answers.erase(at);
        return out;
    }

    /// Forgets every answer that is not newer than `number`.
    void forget(std::uint32_t number) {
        std::erase_if(m_answers, [&](const Answer& answer) { return answer.whole.number <= number; });
    }

  private:
    struct Answer {
        Confirmation whole;
        std::vector<bool> got;
        std::uint32_t key = 0;
    };

    std::vector<Answer> m_answers;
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
    virtual WriteNumber heard(DeviceId device) const = 0;
    virtual WriteNumber counted(DeviceId device) const = 0;

    /// A write to hand over, if it is held whole.
    virtual std::optional<Write> held(DeviceId device, WriteNumber number) const = 0;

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

        if (bytes[0] == AnswerFrame::digest_tag) {
            if (const auto digest = AnswerFrame::read_digest(bytes, m_session))
                compare(*digest, now);

            return true;
        }

        const auto page = AnswerFrame::read(bytes, m_session);

        if (page && m_repair)
            m_repair->heard(*page);

        if (const auto answer = page ? m_pages.take(*page) : std::nullopt)
            answered(*answer, now);

        return true;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (m_store.stopped())
            return std::nullopt;

        sample(now);

        // The pages of an answer go one after another.
        if (m_sending)
            return page(output);

        if (const auto bytes = m_own ? own_writes(output) : std::nullopt)
            return Airtime::Frame{.bytes = *bytes, .nearby = false};

        if (!m_own && own_answer(now))
            return page(output);

        if (m_repair && now >= m_repair->due && repair())
            return page(output);

        auto bytes = m_repair && now >= m_repair->due ? repair(output) : std::nullopt;

        if (!bytes && m_trickle.due(now))
            bytes = AnswerFrame::write(output, m_session, digest());

        return bytes ? std::optional(Airtime::Frame{.bytes = *bytes, .nearby = true}) : std::nullopt;
    }

  private:
    /// What neighbours are to be sent.
    struct Repair {
        std::uint64_t due = 0;
        std::uint32_t number = 0;     ///< The last answer they have,
        std::vector<Counter> writes;  ///< and the last write, of each device whose later ones they lack.
        std::optional<std::uint32_t> first; ///< An answer a neighbour sends them first, whose first page is heard.

        void sent(const Write& write) {
            for (auto& at : writes) {
                if (at.device == write.device && at.counted + 1 == write.number)
                    at.counted = write.number;
            }
        }

        /// A page of an answer a neighbour sends: once its first and last pages are heard, they need none from here.
        void heard(const Page& page) {
            if (page.answer.since > number)
                return;

            if (page.page == 0)
                first = page.answer.number;

            if (page.page + 1 == page.pages && first == page.answer.number)
                number = std::max(number, page.answer.number);
        }
    };

    /// An answer being sent, a page at a time.
    struct Sending {
        Confirmation answer;
        std::vector<std::size_t> starts; ///< Of its pages (`AnswerFrame::split`).
        std::size_t next = 0;
        bool nearby = true;
    };

    Store& m_store;
    std::uint32_t m_session;
    DeviceId m_own;
    std::function<std::uint64_t()> m_random;
    std::function<std::uint32_t(std::uint64_t)> m_session_time;
    Trickle m_trickle;
    WriteNumber m_flooded;               ///< A device's last own write flooded.
    std::vector<std::uint32_t> m_answers; ///< The numbers of the root's last answers, oldest first.
    std::uint64_t m_answered_ms = 0;
    std::optional<Repair> m_repair;
    std::optional<Sending> m_sending;
    Pages m_pages;
    std::size_t m_named = 0; ///< The first device the next digest names, when it cannot name all.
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
        const auto before = m_store.number();
        m_store.take(answer, m_session_time(now));
        m_pages.forget(m_store.number());

        if (m_store.number() != before)
            m_learnt_ms = now;
    }

    /// The digest to send: of every device whose writes are not all counted, or in turns if they do not fit.
    Digest digest() {
        Digest out{.number = m_store.number(), .counters = m_store.uncounted(), .complete = true};

        if (out.counters.size() <= AnswerFrame::digest_devices)
            return out;

        m_named %= out.counters.size();
        std::ranges::rotate(out.counters, out.counters.begin() + static_cast<std::ptrdiff_t>(m_named));
        out.counters.resize(AnswerFrame::digest_devices);
        out.complete = false;
        m_named += AnswerFrame::digest_devices;
        return out;
    }

    /// A neighbour's digest. Of one that names only some devices, only those are compared.
    void compare(const Digest& theirs, std::uint64_t now) {
        const auto number = m_store.number();
        Repair lacking{.due = now + m_random() % wait_ms, .number = theirs.number, .writes = {}, .first = {}};

        // One that knows a newer answer may have forgotten writes it counts: that answer comes first.
        for (const auto& mine : theirs.number <= number ? m_store.uncounted() : std::vector<Counter>{}) {
            const auto named = theirs.named(mine.device);

            if (!named && !theirs.complete)
                continue;

            const auto last = std::max(named.value_or(0), m_store.counted(mine.device));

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
    bool settled(DeviceId device, WriteNumber number, std::uint64_t now) const {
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

    /// Whether the neighbours lack an answer, which is then to be sent: the whole last one.
    bool repair() {
        if (m_repair->number >= m_settled)
            return false;

        m_repair->number = m_store.number();
        send(m_store.answer(0), true);
        return true;
    }

    std::optional<std::size_t> repair(std::span<std::uint8_t> output) {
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

    /// Whether the root has a new answer, which is then to be flooded.
    bool own_answer(std::uint64_t now) {
        const auto number = m_store.number();

        if (number == (m_answers.empty() ? 0 : m_answers.back()) ||
            (m_answered_ms && now < m_answered_ms + answer_ms))
            return false;

        const auto since = m_answers.empty() ? 0 : m_answers.front();

        if (m_answers.size() == answers)
            m_answers.erase(m_answers.begin());

        m_answers.push_back(number);
        m_answered_ms = now;
        send(m_store.answer(since), false);
        return true;
    }

    /// Sends `answer` in pages, its counters in the order of their devices, so that the root and a device that hands
    /// the same answer over split it alike.
    void send(Confirmation answer, bool nearby) {
        std::ranges::sort(answer.counters, {}, &Counter::device);
        auto starts = AnswerFrame::split(answer);
        m_sending = Sending{.answer = std::move(answer), .starts = std::move(starts), .next = 0, .nearby = nearby};
    }

    /// The next page of the answer being sent.
    std::optional<Airtime::Frame> page(std::span<std::uint8_t> output) {
        const auto bytes = AnswerFrame::write(output, m_session, m_sending->answer, m_sending->starts, m_sending->next);
        const auto nearby = m_sending->nearby;

        if (++m_sending->next == m_sending->starts.size())
            m_sending.reset();

        if (!bytes)
            throw std::logic_error("an answer's page does not fit its frame");

        return Airtime::Frame{.bytes = *bytes, .nearby = nearby};
    }
};

} // namespace bricks::tet::shared
