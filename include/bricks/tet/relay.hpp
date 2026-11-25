#pragma once

#include "bricks/tet/envelope.hpp"

#include "bricks/chronicler.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet {

/**
 * @brief Stores the events of a run without playing it, for a board that has no part in it.
 *
 * A circular buffer: when the log is full, its oldest events are dropped. They are not checked
 * against the game, which such a board may not even have.
 */
class Relay {
  public:
    std::set<Envelope::Id> _seen; ///< Including events dropped since boot.

    Relay(chronicler::Chronicler& log, std::uint64_t run, std::uint64_t definition)
        : m_log(log), m_run(run), m_definition(definition) {
        for (std::size_t i = 0; i < m_log.size(); ++i) {
            const auto record = decode(read(i));
            m_held.emplace_back(record.origin, record.sequence);
            _seen.insert(m_held.back());
        }
    }

    /**
     * @brief Store an event.
     * @return Whether it was new.
     */
    bool receive(std::span<const std::uint8_t> bytes) {
        Envelope record;

        try {
            record = decode(bytes);
        } catch (const std::runtime_error&) {
            return false;
        }

        const Envelope::Id id{record.origin, record.sequence};

        if (record.kind != Envelope::Kind::Modifications || record.run != m_run || record.definition != m_definition ||
            record.sequence == 0 || _seen.contains(id))
            return false;

        m_log.push(bytes, true);
        m_held.push_back(id);
        _seen.insert(id);

        // The log drops whole sectors when it wraps.
        while (m_held.size() > m_log.size())
            m_held.pop_front();

        return true;
    }

    /**
     * @brief A stored event, or nothing if it was dropped.
     */
    std::vector<std::uint8_t> find(const Envelope::Id& id) const {
        const auto it = std::find(m_held.begin(), m_held.end(), id);

        if (it == m_held.end())
            return {};

        return read(static_cast<std::size_t>(it - m_held.begin()));
    }

    /**
     * @brief Number of events that can still be passed on.
     */
    std::size_t size() const {
        return m_held.size();
    }

  private:
    chronicler::Chronicler& m_log;
    std::uint64_t m_run;
    std::uint64_t m_definition;
    std::deque<Envelope::Id> m_held; ///< In log order.

    std::vector<std::uint8_t> read(std::size_t index) const {
        std::vector<std::uint8_t> bytes(m_log.entry_size(index));
        m_log.read(index, bytes);
        return bytes;
    }
};

} // namespace bricks::tet
