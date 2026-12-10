#pragma once

#include "bricks/tet/device_limits.hpp"
#include "bricks/tet/game/types.hpp"
#include "bricks/tet/objects.hpp"

#include <algorithm>
#include <concepts>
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
 * @brief The neighbors a resident hears, in RAM only: per 6-byte id its class, when it was last heard, its smoothed
 * signal strength and distance, and its latest beacon, the bytes as it sent them.
 *
 * Sized once when the run opens (`Plan`): as many entries as the device type's neighborhood budget holds,
 * each with room for the largest beacon of a class this resident's class hears. A value is read from a beacon at its placement: the
 * package lists each class's advertised values in beacon order with their widths. When it is full, the neighbor heard longest ago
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

    using Field = PackageIndex::Advertising::Value;

    /// What this resident's class hears, sized from its device type's budget.
    struct Plan {
        std::size_t capacity = 0;                ///< Neighbors held: as many as the budget holds, or 0 if it hears nobody.
        std::vector<std::uint32_t> leave_ms;     ///< By class index: the leave time, or 0 for a class not heard.
        std::vector<std::vector<Field>> fields;  ///< By class index: what a class heard advertises, in beacon order.
        Thresholds thresholds{};

        /// Bytes of a beacon of class `class_index`.
        std::size_t beacon_bytes(std::size_t class_index) const {
            std::size_t out = 0;

            for (std::size_t i = 0; class_index < fields.size() && i < fields[class_index].size(); ++i)
                out += fields[class_index][i].width;

            return out;
        }

        /// Bytes per neighbor: the largest beacon of a class heard.
        std::size_t width() const {
            std::size_t out = 0;

            for (std::size_t i = 0; i < fields.size(); ++i)
                out = std::max(out, beacon_bytes(i));

            return out;
        }
    };

    /// Ids and the wider numbers are `Packed`, so an entry takes 26 B, not 32.
    struct Neighbor {
        PackedId owner = 0;
        Packed<std::uint32_t> sequence = 0; ///< Of the advertisement its values come from.
        Packed<std::uint64_t> heard_ms = 0; ///< Device clock of the last advertisement heard.
        std::int16_t signal = 0;    ///< Smoothed signal strength in 1/16 dBm, once `measured`.
        std::uint16_t visit = 0; ///< Which time it entered: a new number each time, so a binding notices it re-entered.
        std::uint8_t class_index = 0;
        Distance distance = Distance::Far;
        bool measured = false; ///< Whether any of its frames came with a signal strength.
    };

    /// Change in dB past a threshold before the distance changes, either way, so a neighbor standing at a threshold
    /// does not flap between two distances.
    static constexpr int hysteresis_db = 2;
    /// Each frame moves the smoothed signal strength `1 / smoothing` of the way to its own.
    static constexpr int smoothing = 4;

    static_assert(sizeof(Neighbor) == bayou::device_limits::neighbor_bytes);

    /// RAM of a table of `capacity` neighbors with beacons of `width` bytes: what the device type's budget bounds.
    static constexpr std::size_t bytes(std::size_t capacity, std::size_t width) {
        return capacity * (sizeof(Neighbor) + width);
    }

    /// Entered: first heard, or heard again after leaving or being dropped. Newer: the advertisement replaced its
    /// values. Same: it only refreshed them. Older or Ignored: nothing changed.
    enum class Heard : std::uint8_t { Entered, Newer, Same, Older, Ignored };

    Neighborhood() = default;

    explicit Neighborhood(Plan plan) : m_plan(std::move(plan)), m_width(m_plan.width()) {
        m_neighbors.reserve(m_plan.capacity);
        m_beacons.resize(m_plan.capacity * m_width);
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
     * Takes `owner`'s advertisement with local sequence `sequence` and beacon `beacon`, heard at `now` with signal
     * strength `rssi` in dBm, if the radio measured one. `owner` plays class `class_index`; a beacon that is not that
     * class's size is ignored.
     */
    Heard hear(DeviceId owner, std::size_t class_index, std::uint32_t sequence, std::span<const std::uint8_t> beacon,
               std::optional<std::int8_t> rssi, std::uint64_t now) {
        if (!leave_ms(class_index) || !m_plan.capacity || beacon.size() != m_plan.beacon_bytes(class_index))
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
        }

        measure(neighbor, rssi);
        neighbor.heard_ms = now;

        if (known && sequence == neighbor.sequence && !entered)
            return Heard::Same;

        neighbor.sequence = sequence;
        std::ranges::copy(beacon, slots(neighbor).begin());
        return entered ? Heard::Entered : Heard::Newer;
    }

    /**
     * The max or sum (saturating) of field `code` over the neighbors that `matches` accepts, of its class, or how many
     * it accepts (`NeighborhoodCount`). With none a sum is 0 and a max is the field's declared minimum, as the verifier
     * assumes.
     */
    template <std::predicate<const Neighbor&> Matches>
    std::uint32_t aggregate(bayou::Observation kind, std::uint32_t code, Matches&& matches) const {
        if (kind == bayou::Observation::NeighborhoodCount)
            return static_cast<std::uint32_t>(std::ranges::count_if(m_neighbors, matches));

        const auto max = kind == bayou::Observation::NeighborhoodMax;
        const auto at = placement(code);
        std::uint64_t out = max && at ? at->second.min : 0;

        for (const auto& neighbor : m_neighbors) {
            if (!at || neighbor.class_index + 1u != code >> 16 || !matches(neighbor))
                continue;

            const auto value = bayou::load_value(beacon(neighbor), at->first);
            out = max ? std::max(out, value) : out + value;
        }

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(out, std::numeric_limits<std::uint32_t>::max()));
    }

    /// The same over every present neighbor at `now`.
    std::uint32_t aggregate(bayou::Observation kind, std::uint32_t code, std::uint64_t now) const {
        return aggregate(kind, code, [&](const Neighbor& neighbor) { return present(neighbor, now); });
    }

    /**
     * The nearest present neighbor of class `class_index` at most `range` away that `matches` accepts: among those at
     * the same distance, `previous` while it is one of them, else the strongest signal (an unmeasured one weakest), and
     * then the smallest id. Null if none matches.
     */
    template <class Matches>
    const Neighbor* nearest(std::size_t class_index, Distance range, Matches&& matches, DeviceId previous,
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

    /// The value of field `code` that `neighbor` advertised last, if its class advertises it: a device id field's whole.
    std::optional<std::uint64_t> value(const Neighbor& neighbor, std::uint32_t code) const {
        const auto at = placement(code);

        if (!at || neighbor.class_index + 1u != code >> 16)
            return std::nullopt;

        return bayou::load_value(beacon(neighbor), at->first);
    }

    /// When the neighbor heard longest ago among those that `matches` accepts was last heard, or nothing if it accepts
    /// none: the age of an aggregate over them.
    template <class Matches>
    std::optional<std::uint64_t> oldest(Matches&& matches) const {
        std::optional<std::uint64_t> out;

        for (const auto& neighbor : m_neighbors) {
            if (!matches(neighbor))
                continue;

            out = std::min<std::uint64_t>(out.value_or(neighbor.heard_ms), neighbor.heard_ms);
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

    /// The beacon `neighbor` sent last.
    std::span<const std::uint8_t> beacon(const Neighbor& neighbor) const {
        const auto index = static_cast<std::size_t>(&neighbor - m_neighbors.data());
        return std::span(m_beacons).subspan(index * m_width, m_plan.beacon_bytes(neighbor.class_index));
    }

    const Neighbor* find(DeviceId owner) const {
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
    std::size_t m_width = 0; ///< Beacon bytes per neighbor.
    std::vector<Neighbor> m_neighbors;
    std::uint16_t m_visits = 0;          ///< Neighbors entered so far, wrapping.
    std::vector<std::uint8_t> m_beacons; ///< `m_width` per entry of `m_neighbors`, by its index.

    Neighbor* entry(DeviceId owner) {
        return const_cast<Neighbor*>(find(owner));
    }

    std::span<std::uint8_t> slots(const Neighbor& neighbor) {
        const auto index = static_cast<std::size_t>(&neighbor - m_neighbors.data());
        return std::span(m_beacons).subspan(index * m_width, m_width);
    }

    /// Where field `code` (owner class × 65536 + field) lies in its class's beacon, and the field; nothing if that
    /// class does not advertise it.
    std::optional<std::pair<bayou::Placement, Field>> placement(std::uint32_t code) const {
        const auto class_index = std::size_t{code >> 16} - 1;
        std::uint16_t offset = 0;

        if (class_index >= m_plan.fields.size())
            return std::nullopt;

        for (const auto& field : m_plan.fields[class_index]) {
            if (field.code == code)
                return std::pair{bayou::Placement{.offset = offset, .width = field.width}, field};

            offset = static_cast<std::uint16_t>(offset + field.width);
        }

        return std::nullopt;
    }

    /// A free entry, or the one heard longest ago, dropped.
    Neighbor& make_room() {
        if (m_neighbors.size() < m_plan.capacity)
            return m_neighbors.emplace_back();

        auto& oldest = *std::min_element(m_neighbors.begin(), m_neighbors.end(), [](const Neighbor& a, const Neighbor& b) {
            return a.heard_ms < b.heard_ms;
        });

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
 * @brief The neighbor table of a device playing class `class_index` on `device_type`: what each class it hears advertises
 * and its leave time, the device type's distance thresholds, and as many entries as its neighborhood budget holds.
 * Empty if the class hears no class.
 */
inline Neighborhood::Plan neighborhood_plan(const PackageIndex& index, std::size_t class_index,
                                            std::string_view device_type) {
    Neighborhood::Plan plan;
    plan.leave_ms.assign(index.classes.size(), 0);
    plan.fields.resize(index.classes.size());

    for (const auto& heard : index.classes.at(class_index).hears) {
        plan.leave_ms[heard.class_index] = heard.leave_ms;
        plan.fields[heard.class_index] = index.classes[heard.class_index].advertises->values;
    }

    const auto type = index.device_type(device_type);
    plan.thresholds = {.touch = type.touch, .near = type.near};

    if (!index.classes.at(class_index).hears.empty())
        plan.capacity = type.neighborhood_bytes / Neighborhood::bytes(1, plan.width());

    return plan;
}

} // namespace bricks::tet::partial
