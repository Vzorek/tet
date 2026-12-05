#pragma once

#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/objects.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace bricks::tet::partial {

/// How far a neighbor is, from its signal strength: `Touch` is within `Near`, and `Near` within `Far`.
enum class Distance : std::uint8_t { Touch, Near, Far };

/**
 * @brief The neighbors a resident hears, in RAM only: per owner id its class, when it was last heard, its smoothed
 * signal strength and distance, and its latest advertised values.
 *
 * Sized once when the run opens, from the setup (`Plan`): one entry per device of the classes this resident's class
 * hears, each with room for the most values one of them advertises. When it is full, the neighbor heard longest ago
 * makes room, and is entered again when it is heard again. A neighbor is present until its class's leave time passes
 * without an advertisement; frames of classes not in the plan are ignored. Each owner's latest advertisement replaces
 * its earlier one (a larger sequence wins; the same sequence only says it is still there). See
 * tet/docs/neighborhood-interactions.md#neighbors-and-distance.
 */
class Neighborhood {
  public:
    /// Signal strengths in dBm that separate the distances, for this device's type.
    struct Thresholds {
        std::int8_t touch = -50; ///< At or above it, a neighbor is at touch.
        std::int8_t near = -70;  ///< At or above it, near; below it, far.
    };

    /// What this resident's class hears, sized from the setup.
    struct Plan {
        std::size_t capacity = 0;            ///< Neighbors held: the setup's devices of the classes heard.
        std::size_t width = 0;               ///< Values per neighbor: the most one class heard advertises.
        std::vector<std::uint32_t> leave_ms; ///< By class index: the leave time, or 0 for a class not heard.
        Thresholds thresholds{};
    };

    /// A neighborhood field's value in an advertisement, by field code (owner class × 65536 + field).
    struct Value {
        std::uint32_t code = 0;
        std::uint32_t value = 0;
    };

    struct Neighbor {
        std::uint32_t owner = 0;
        std::uint32_t sequence = 0; ///< Of the advertisement its values come from.
        std::uint64_t heard_ms = 0; ///< Device clock of the last advertisement heard.
        std::int16_t signal = 0;    ///< Smoothed signal strength in 1/16 dBm, once `measured`.
        std::uint16_t visit = 0; ///< Which time it entered: a new number each time, so a binding notices it re-entered.
        std::uint8_t class_index = 0;
        std::uint8_t count = 0; ///< Values held.
        Distance distance = Distance::Far;
        bool measured : 1 = false; ///< Whether any of its frames came with a signal strength.
        bool gone : 1 = false;     ///< Whether `version` has counted it leaving (a bit, so an entry stays 24 bytes).
    };

    /// Change in dB past a threshold before the distance changes, either way, so a neighbor standing at a threshold
    /// does not flap between two distances.
    static constexpr int hysteresis_db = 2;
    /// Each frame moves the smoothed signal strength `1 / smoothing` of the way to its own.
    static constexpr int smoothing = 4;

    /// RAM of a table of `capacity` neighbors of `width` values: what the device type's budget bounds.
    static constexpr std::size_t bytes(std::size_t capacity, std::size_t width) {
        return capacity * (sizeof(Neighbor) + width * sizeof(Value));
    }

    /// Entered: first heard, or heard again after leaving or being dropped. Newer: the advertisement replaced its
    /// values. Same: it only refreshed them. Older or Ignored: nothing changed.
    enum class Heard : std::uint8_t { Entered, Newer, Same, Older, Ignored };

    Neighborhood() = default;

    explicit Neighborhood(Plan plan) : m_plan(std::move(plan)), m_versions(m_plan.leave_ms.size()) {
        m_neighbors.reserve(m_plan.capacity);
        m_values.resize(m_plan.capacity * m_plan.width);
    }

    /// Whether this resident's class hears any class at all; if not, it keeps no table.
    bool listens() const {
        return m_plan.capacity > 0;
    }

    /// The leave time of neighbors of class `class_index`, or 0 if this resident does not hear that class.
    std::uint32_t leave_ms(std::size_t class_index) const {
        return class_index < m_plan.leave_ms.size() ? m_plan.leave_ms[class_index] : 0;
    }

    /**
     * Takes `owner`'s advertisement with local sequence `sequence`, heard at `now` with signal strength `rssi` in dBm,
     * if the radio measured one. `owner` plays class `class_index`.
     */
    Heard hear(std::uint32_t owner, std::size_t class_index, std::uint32_t sequence, std::span<const Value> values,
               std::optional<std::int8_t> rssi, std::uint64_t now) {
        if (!leave_ms(class_index) || !m_plan.capacity)
            return Heard::Ignored;

        auto* known = entry(owner);

        if (known && sequence < known->sequence)
            return Heard::Older;

        const auto entered = !known || !present(*known, now);
        auto& neighbor = known ? *known : make_room();

        // A neighbor entering again starts its signal afresh: what was measured before it left says nothing now.
        if (entered) {
            neighbor = {.owner = owner,
                        .sequence = sequence,
                        .visit = ++m_visits,
                        .class_index = static_cast<std::uint8_t>(class_index)};
            changed(class_index);
        }

        const auto distance = neighbor.distance;
        measure(neighbor, rssi);
        neighbor.heard_ms = now;

        if (neighbor.distance != distance && !entered)
            changed(class_index);

        if (known && sequence == neighbor.sequence && !entered)
            return Heard::Same;

        const auto count = static_cast<std::uint8_t>(std::min(values.size(), m_plan.width));
        const auto held = slots(neighbor).first(neighbor.count);
        const auto same = !entered && count == neighbor.count &&
                          std::equal(held.begin(), held.end(), values.begin(), [](const Value& a, const Value& b) {
                              return a.code == b.code && a.value == b.value;
                          });

        if (!same && !entered)
            changed(class_index);

        neighbor.sequence = sequence;
        neighbor.count = count;
        std::copy_n(values.begin(), neighbor.count, slots(neighbor).begin());
        return entered ? Heard::Entered : Heard::Newer;
    }

    /**
     * The version of the neighbors of class `class_index` at `now`: it grows each time one enters, leaves (not heard
     * for the leave time, or dropped for room), advertises other values or changes distance, so an unchanged version
     * says a binding of the class resolves and reads as before. Leaving is counted when this is asked. See
     * tet/docs/neighborhood-interactions.md#what-a-firing-depends-on-and-its-versions.
     */
    std::uint32_t version(std::size_t class_index, std::uint64_t now) {
        if (class_index >= m_versions.size())
            return 0;

        for (auto& neighbor : m_neighbors) {
            if (neighbor.class_index != class_index || neighbor.gone || present(neighbor, now))
                continue;

            neighbor.gone = true;
            changed(class_index);
        }

        return m_versions[class_index];
    }

    /**
     * The max or sum (saturating) of field `code` over the present neighbors of its class at `now`. With none present
     * a sum is 0 and a max is `minimum`, the field's declared minimum, as the verifier assumes.
     */
    std::uint32_t aggregate(bayou::Observation kind, std::uint32_t code, std::uint64_t now,
                            std::uint32_t minimum = 0) const {
        const auto max = kind == bayou::Observation::NeighborhoodMax;
        std::uint64_t out = max ? minimum : 0;

        for (const auto& neighbor : m_neighbors) {
            if (neighbor.class_index + 1u != code >> 16 || !present(neighbor, now))
                continue;

            for (const auto& value : values(neighbor)) {
                if (value.code == code)
                    out = max ? std::max<std::uint64_t>(out, value.value) : out + value.value;
            }
        }

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(out, std::numeric_limits<std::uint32_t>::max()));
    }

    /**
     * The nearest present neighbor of class `class_index` at most `range` away that `matches` accepts: among those at
     * the same distance, `previous` while it is one of them, else the strongest signal (an unmeasured one weakest), and
     * then the smallest owner id. Null if none matches.
     */
    template <class Matches>
    const Neighbor* nearest(std::size_t class_index, Distance range, Matches&& matches, std::uint32_t previous,
                            std::uint64_t now) const {
        const Neighbor* best = nullptr;

        const auto before = [&](const Neighbor& a, const Neighbor& b) {
            if (a.distance != b.distance)
                return a.distance < b.distance;

            if ((a.owner == previous) != (b.owner == previous))
                return a.owner == previous;

            if (a.measured != b.measured)
                return a.measured;

            if (a.signal != b.signal)
                return a.signal > b.signal;

            return a.owner < b.owner;
        };

        for (const auto& neighbor : m_neighbors) {
            if (neighbor.class_index != class_index || neighbor.distance > range || !present(neighbor, now) ||
                !matches(neighbor))
                continue;

            if (!best || before(neighbor, *best))
                best = &neighbor;
        }

        return best;
    }

    /// The value of field `code` that `neighbor` advertised last, if it advertised one.
    std::optional<std::uint32_t> value(const Neighbor& neighbor, std::uint32_t code) const {
        for (const auto& value : values(neighbor)) {
            if (value.code == code)
                return value.value;
        }

        return std::nullopt;
    }

    /// When the neighbor heard longest ago among the present ones that advertise field `code` was last heard, or
    /// nothing if none is present: the age of an aggregate of the field.
    std::optional<std::uint64_t> oldest(std::uint32_t code, std::uint64_t now) const {
        std::optional<std::uint64_t> out;

        for (const auto& neighbor : m_neighbors) {
            if (neighbor.class_index + 1u != code >> 16 || !present(neighbor, now) || !value(neighbor, code))
                continue;

            out = std::min(out.value_or(neighbor.heard_ms), neighbor.heard_ms);
        }

        return out;
    }

    /// Whether `neighbor` was heard within its class's leave time of `now`.
    bool present(const Neighbor& neighbor, std::uint64_t now) const {
        return now < neighbor.heard_ms + leave_ms(neighbor.class_index);
    }

    /// Every neighbor held, present or not, in no particular order.
    std::span<const Neighbor> neighbors() const {
        return m_neighbors;
    }

    /// The values `neighbor` last advertised.
    std::span<const Value> values(const Neighbor& neighbor) const {
        const auto index = static_cast<std::size_t>(&neighbor - m_neighbors.data());
        return std::span(m_values).subspan(index * m_plan.width, neighbor.count);
    }

    const Neighbor* find(std::uint32_t owner) const {
        const auto it = std::find_if(m_neighbors.begin(), m_neighbors.end(),
                                     [&](const Neighbor& neighbor) { return neighbor.owner == owner; });
        return it == m_neighbors.end() ? nullptr : &*it;
    }

    const Plan& plan() const {
        return m_plan;
    }

    /// Neighbors held, those that left included until they are replaced.
    std::size_t size() const {
        return m_neighbors.size();
    }

    void clear() {
        m_neighbors.clear();
    }

    /// The distance a smoothed strength `signal` (1/16 dBm) means for a neighbor that was at `current`.
    static Distance classify(int signal, Distance current, Thresholds thresholds) {
        const auto touch = thresholds.touch * 16;
        const auto near = thresholds.near * 16;
        const auto margin = hysteresis_db * 16;
        const auto nearer = [&](int threshold) { return signal >= threshold + margin; };
        const auto farther = [&](int threshold) { return signal < threshold - margin; };

        switch (current) {
        case Distance::Touch:
            return !farther(touch) ? Distance::Touch : farther(near) ? Distance::Far : Distance::Near;
        case Distance::Near:
            return nearer(touch) ? Distance::Touch : farther(near) ? Distance::Far : Distance::Near;
        case Distance::Far:
            break;
        }

        return nearer(touch) ? Distance::Touch : nearer(near) ? Distance::Near : Distance::Far;
    }

  private:
    Plan m_plan;
    std::vector<std::uint32_t> m_versions; ///< By class index: see `version`.
    std::vector<Neighbor> m_neighbors;
    std::uint16_t m_visits = 0;  ///< Neighbors entered so far, wrapping.
    std::vector<Value> m_values; ///< `width` per entry of `m_neighbors`, by its index.

    Neighbor* entry(std::uint32_t owner) {
        return const_cast<Neighbor*>(find(owner));
    }

    std::span<Value> slots(const Neighbor& neighbor) {
        const auto index = static_cast<std::size_t>(&neighbor - m_neighbors.data());
        return std::span(m_values).subspan(index * m_plan.width, m_plan.width);
    }

    void changed(std::size_t class_index) {
        if (class_index < m_versions.size())
            ++m_versions[class_index];
    }

    /// A free entry, or the one heard longest ago, dropped: its leaving counts, if it was not counted yet.
    Neighbor& make_room() {
        if (m_neighbors.size() < m_plan.capacity)
            return m_neighbors.emplace_back();

        auto& oldest = *std::min_element(m_neighbors.begin(), m_neighbors.end(), [](const Neighbor& a, const Neighbor& b) {
            return a.heard_ms < b.heard_ms;
        });

        if (!oldest.gone)
            changed(oldest.class_index);

        return oldest;
    }

    /// Smooths the strength of a frame into `neighbor`'s, and classifies it: the first one as it is, later ones with
    /// hysteresis.
    void measure(Neighbor& neighbor, std::optional<std::int8_t> rssi) const {
        if (!rssi)
            return;

        const auto sample = *rssi * 16;

        if (!neighbor.measured) {
            neighbor.signal = static_cast<std::int16_t>(sample);
            neighbor.measured = true;
            neighbor.distance = initial(sample);
            return;
        }

        neighbor.signal = static_cast<std::int16_t>(neighbor.signal + (sample - neighbor.signal) / smoothing);
        neighbor.distance = classify(neighbor.signal, neighbor.distance, m_plan.thresholds);
    }

    Distance initial(int signal) const {
        if (signal >= m_plan.thresholds.touch * 16)
            return Distance::Touch;

        return signal >= m_plan.thresholds.near * 16 ? Distance::Near : Distance::Far;
    }
};

/**
 * @brief The neighbor table of the device with MAC `mac` playing class `class_index` in `setup`, on `device_type`: an
 * entry for every other device of a class it hears, room for the most values one of those classes advertises, the
 * leave time of each, and the device type's distance thresholds. Empty if the class hears no class.
 */
inline Neighborhood::Plan neighborhood_plan(const PackageIndex& index, std::size_t class_index, const Setup& setup,
                                            std::uint64_t mac, std::string_view device_type) {
    Neighborhood::Plan plan;
    plan.leave_ms.assign(index.classes.size(), 0);

    for (const auto& heard : index.classes.at(class_index).hears) {
        plan.leave_ms[heard.class_index] = heard.leave_ms;
        plan.width = std::max<std::size_t>(plan.width, index.classes[heard.class_index].advertises->values);
    }

    for (const auto& entry : setup.entries) {
        const auto other = index.find_class(entry.class_name);

        if (entry.mac != mac && other && plan.leave_ms[*other])
            ++plan.capacity;
    }

    const auto distance = index.distance(device_type);
    plan.thresholds = {.touch = distance.touch, .near = distance.near};
    return plan;
}

/// Whether a neighbor table fits the device's RAM budget, `device_limits::neighborhood_bytes`.
inline bool fits(const Neighborhood::Plan& plan) {
    return Neighborhood::bytes(plan.capacity, plan.width) <= bayou::device_limits::neighborhood_bytes;
}

} // namespace bricks::tet::partial
