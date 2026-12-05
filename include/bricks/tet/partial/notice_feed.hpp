#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/root_records.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>

namespace bricks::tet::partial {

/**
 * @brief Notification catch-up in a game with a partial root: the root's push, residents' fetches, and answers from
 * root and residents.
 *
 * The root sends each new notification once by Flood. A resident whose head (the highest number it knows of, from the
 * register or from frames) exceeds the count it applied sends a fetch to its neighbours, again after 1 s doubling to
 * 8 s while behind. The root, and every resident holding the wanted notices in its 1 KiB ring of the last ones it
 * applied, answers after a random 0–100 ms unless it hears another answer to the same fetch first. A resident applies
 * notice n only when it has applied n − 1, and drops the rest. The notices are the `Airtime` source at priority 3,
 * `fetcher()` the one at priority 7. The head is the one the register carries: `share_head` keeps the two equal, so a
 * resident that missed the root's push learns the head from a register and fetches. See
 * tet/docs/partial-root-games.md#notification-catch-up.
 */
class NoticeFeed final : public Airtime::Source {
  public:
    using Notice = partial::Notice;

    static constexpr std::size_t ring_bytes = 1024;
    static constexpr std::uint64_t first_fetch_ms = 1000;
    static constexpr std::uint64_t last_fetch_ms = 8000;
    static constexpr std::uint64_t answer_window_ms = 100;

    /// Where the root reads its notifications.
    class Store {
      public:
        virtual ~Store() = default;
        virtual std::uint32_t count() const = 0;
        virtual std::optional<Notice> notice(std::uint32_t number) const = 0;
    };

    /// A resident's play: applies a notice in order, or not (then it is fetched again later).
    using Apply = std::function<bool(const Notice&)>;

    NoticeFeed(std::function<std::uint64_t()> random, const DataWords& notifications)
        : m_random(std::move(random)), m_words(notifications), m_fetcher(*this) {}

    /// The root's feed in `run`, reading from `store`.
    void open_root(std::uint32_t run, const Store& store) {
        close();
        m_run = run;
        m_store = &store;
        m_head = store.count();
        m_pushed = m_head;
        m_open = true;
    }

    /// A resident's feed in `run`, which has applied `applied` notices and applies more through `apply`.
    void open_device(std::uint32_t run, std::uint32_t applied, Apply apply) {
        close();
        m_run = run;
        m_applied = applied;
        m_head = applied;
        m_apply = std::move(apply);
        m_open = true;
    }

    void close() {
        m_open = false;
        m_store = nullptr;
        m_apply = {};
        m_ring.clear();
        m_ring_bytes = 0;
        m_pushed = 0;
        m_answer.reset();
        m_head = 0;
        m_applied = 0;
        m_fetch_due_ms.reset();
        m_fetch_ms = first_fetch_ms;
    }

    /// Root: notification `number` is durable; send it once. Notifications are numbered in order, so the pushes due are
    /// those after the last one sent, up to the head: a count, not a queue.
    void push(std::uint32_t number) {
        if (!m_open || !m_store)
            return;

        m_head = std::max(m_head, number);
    }

    /// The highest notification number known in this run.
    std::uint32_t head() const {
        return m_head;
    }

    /// Notices this resident applied.
    std::uint32_t applied() const {
        return m_applied;
    }

    /// A head heard elsewhere, such as in a register packet: a resident behind it starts fetching.
    void learn_head(std::uint32_t head) {
        if (!m_open || head <= m_head)
            return;

        m_head = head;
    }

    /// Takes a `0xc3` fetch or `0xc4` notices frame; false if it is neither.
    bool receive(std::span<const std::uint8_t> bytes, std::uint64_t now) {
        if (bytes.empty() || (bytes[0] != FetchFrame::tag && bytes[0] != NoticesFrame::tag))
            return false;

        if (!m_open)
            return true;

        if (bytes[0] == FetchFrame::tag) {
            if (const auto fetch = FetchFrame::read(bytes); fetch && fetch->run == m_run)
                asked(*fetch, now);

            return true;
        }

        if (const auto frame = NoticesFrame::read(bytes, m_words); frame && frame->run == m_run)
            heard(*frame);

        return true;
    }

    /// Pushes first, by Flood; then an answer whose time has come, to neighbours.
    std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
        if (!m_open)
            return std::nullopt;

        while (m_store && m_pushed < std::min(m_head, m_store->count())) {
            const auto number = ++m_pushed;
            NoticesFrame frame{.run = m_run, .first = number};

            if (const auto notice = find(number); notice && frame.notices.add(notice->type, notice->data)) {
                if (const auto written = frame.write(output))
                    return Airtime::Frame{.bytes = *written, .nearby = false};
            }
        }

        if (!m_answer || now < m_answer->due_ms)
            return std::nullopt;

        const auto answer = *m_answer;
        m_answer.reset();
        NoticesFrame frame{.run = m_run, .first = answer.first};

        for (std::uint32_t number = answer.first; number < answer.first + answer.count; ++number) {
            const auto notice = find(number);

            if (!notice)
                break;

            auto candidate = frame;

            if (!candidate.notices.add(notice->type, notice->data) ||
                candidate.bytes() > std::min(output.size(), frame_bytes))
                break;

            frame = candidate;
        }

        if (frame.notices.count() == 0)
            return std::nullopt;

        const auto written = frame.write(output);
        return written ? std::optional(Airtime::Frame{.bytes = *written, .nearby = true}) : std::nullopt;
    }

    /// The resident's fetches, a separate source at a lower priority.
    Airtime::Source& fetcher() {
        return m_fetcher;
    }

    /// Whether an answer to a fetch waits for its time.
    bool answering() const {
        return m_answer.has_value();
    }

  private:
    class Fetcher final : public Airtime::Source {
      public:
        explicit Fetcher(NoticeFeed& feed) : m_feed(feed) {}

        std::optional<Airtime::Frame> poll(std::uint64_t now, std::span<std::uint8_t> output) override {
            return m_feed.fetch(now, output);
        }

      private:
        NoticeFeed& m_feed;
    };

    struct Answer {
        std::uint32_t first = 0;
        std::uint32_t count = 0;
        std::uint64_t due_ms = 0;
    };

    std::function<std::uint64_t()> m_random;
    DataWords m_words;
    Fetcher m_fetcher;
    bool m_open = false;
    std::uint32_t m_run = 0;
    const Store* m_store = nullptr;
    Apply m_apply;
    std::uint32_t m_head = 0;
    std::uint32_t m_applied = 0;
    std::deque<Notice> m_ring; ///< The last notices this resident applied, oldest first.
    std::size_t m_ring_bytes = 0;
    std::uint32_t m_pushed = 0; ///< Root: the last notification pushed, or skipped at open (sent before a restart).
    std::optional<Answer> m_answer;
    std::optional<std::uint64_t> m_fetch_due_ms;
    std::uint64_t m_fetch_ms = first_fetch_ms;

    std::optional<Notice> find(std::uint32_t number) const {
        if (m_store)
            return number <= m_store->count() ? m_store->notice(number) : std::nullopt;

        for (const auto& notice : m_ring) {
            if (notice.number == number)
                return notice;
        }

        return std::nullopt;
    }

    void asked(const FetchFrame& fetch, std::uint64_t now) {
        if (m_answer || !find(fetch.first))
            return;

        m_answer =
            Answer{.first = fetch.first, .count = fetch.count, .due_ms = now + m_random() % (answer_window_ms + 1)};
    }

    void heard(const NoticesFrame& frame) {
        // Someone answered this fetch already: this device stays quiet.
        if (m_answer && m_answer->first == frame.first)
            m_answer.reset();

        const auto last = frame.first + frame.notices.count() - 1;

        if (frame.notices.count() && last > m_head)
            m_head = last;

        if (!m_apply)
            return;

        for (std::size_t i = 0; i < frame.notices.count(); ++i) {
            const Notice notice{.number = frame.first + static_cast<std::uint32_t>(i),
                                .type = frame.notices.type(i),
                                .data = {frame.notices.data(i).begin(), frame.notices.data(i).end()}};

            if (notice.number <= m_applied)
                continue;

            if (notice.number != m_applied + 1 || !m_apply(notice))
                return;

            ++m_applied;
            keep(notice);
            m_fetch_ms = first_fetch_ms;
            m_fetch_due_ms.reset();
        }
    }

    void keep(const Notice& notice) {
        m_ring_bytes += bytes(notice);
        m_ring.push_back(notice);

        while (m_ring_bytes > ring_bytes) {
            m_ring_bytes -= bytes(m_ring.front());
            m_ring.pop_front();
        }
    }

    /// What a notice costs the ring: its number, type and data as on the wire.
    static std::size_t bytes(const Notice& notice) {
        std::size_t out = varint_bytes(notice.number) + 1;

        for (const auto word : notice.data)
            out += varint_bytes(word);

        return out;
    }

    std::optional<Airtime::Frame> fetch(std::uint64_t now, std::span<std::uint8_t> output) {
        if (!m_open || !m_apply || m_head <= m_applied)
            return std::nullopt;

        if (m_fetch_due_ms && now < *m_fetch_due_ms)
            return std::nullopt;

        const FetchFrame frame{.run = m_run,
                               .first = m_applied + 1,
                               .count = static_cast<std::uint8_t>(std::min<std::uint32_t>(m_head - m_applied, 255))};
        const auto written = frame.write(output);

        if (!written)
            return std::nullopt;

        m_fetch_due_ms = now + m_fetch_ms;
        m_fetch_ms = std::min(2 * m_fetch_ms, last_fetch_ms);
        return Airtime::Frame{.bytes = *written, .nearby = true};
    }
};

/**
 * @brief Keeps the register's notification head and the feed's one value: whichever learned a larger head tells the
 * other.
 *
 * Called on every poll of a run, after both are open in the same run. On the root the feed's head is its notification
 * count, so a new notification raises the head every register packet carries from then on (and resets its Trickle, so
 * it goes out soon); after a restart the count the root replayed does the same. On a resident a head heard in a
 * register reaches the feed, which fetches, and one heard in a notices frame reaches the register, which passes it on.
 * See tet/docs/partial-root-games.md#notification-catch-up.
 */
template <chronicler::Journal Log> void share_head(BasicDevice<Log>& device, NoticeFeed& feed, std::uint64_t local_ms) {
    feed.learn_head(device.head());
    device.learn_head(feed.head(), local_ms);
}

} // namespace bricks::tet::partial
