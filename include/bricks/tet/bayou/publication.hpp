#pragma once

#include "bricks/tet/bayou/codec.hpp"

namespace bricks::tet::bayou {

enum class PublicationKind : std::uint8_t {
    Neighborhood = 0xb5,
    Global = 0xb6,
    EnvironmentComponent = 0xb7,
    EnvironmentBaseline = 0xb8,
};

struct PublicationSource {
    std::uint32_t owner = 0;
    std::uint32_t class_id = 0;
    bool operator==(const PublicationSource&) const = default;
};

struct Publication {
    PublicationKind kind = PublicationKind::Neighborhood;
    std::uint32_t epoch = 0;
    // For an environment component, owner identifies its writer and class_id
    // identifies the root class that declares the environment field.
    std::uint32_t owner = 0;
    std::uint32_t class_id = 0;
    // Snapshot revisions are per owner and field. Immutable info uses revision 1.
    // Environment messages use revision 0 and join by component value.
    std::uint32_t revision = 0;
    std::uint32_t field_code = 0;
    std::uint32_t value = 0;
    bool operator==(const Publication&) const = default;
};

namespace detail {

inline std::optional<std::size_t> write_publication(const Publication& publication, std::span<std::uint8_t> output) {
    PacketWriter writer(output);
    if (!writer.byte(static_cast<std::uint8_t>(publication.kind)) || !writer.number(publication.epoch) ||
        !writer.number(publication.owner) || !writer.number(publication.class_id) ||
        !writer.number(publication.revision) || !writer.number(publication.field_code) ||
        !writer.number(publication.value))
        return std::nullopt;

    return writer.size();
}

enum class PublicationScope : std::uint32_t { Neighborhood = 2, Global = 3, Environment = 4 };
enum class PublicationSection : std::uint32_t { Info = 1, State = 2 };
enum class PublicationValue : std::uint32_t { Number = 1, Flag = 2, Counter = 3 };

// The member names and numeric codes match generated FieldBinding.
struct PublicationField {
    std::uint32_t owner_class;
    std::uint32_t field_code;
    PublicationScope scope;
    PublicationSection section;
    PublicationValue codec;
    std::uint32_t min = 0;
    std::uint32_t max = std::numeric_limits<std::uint32_t>::max();

    template <class Binding>
    explicit constexpr PublicationField(const Binding& binding)
        : owner_class(binding.owner_class), field_code(binding.field_code),
          scope(static_cast<PublicationScope>(binding.scope)),
          section(static_cast<PublicationSection>(binding.section)),
          codec(static_cast<PublicationValue>(binding.codec)) {
        if constexpr (requires {
                          binding.min;
                          binding.max;
                      }) {
            min = binding.min;
            max = binding.max;
        }
    }

    constexpr bool accepts(const Publication& publication) const {
        if (publication.class_id == 0 || publication.field_code == 0 || owner_class != publication.class_id ||
            field_code != publication.field_code)
            return false;

        // Writer components start at zero independently of the field baseline.
        if (min > max || publication.value > max ||
            (publication.kind != PublicationKind::EnvironmentComponent && publication.value < min))
            return false;

        switch (codec) {
        case PublicationValue::Flag:
            if (publication.value > 1)
                return false;

            break;
        case PublicationValue::Number:
        case PublicationValue::Counter:
            break;
        default:
            return false;
        }

        switch (publication.kind) {
        case PublicationKind::Neighborhood:
            return scope == PublicationScope::Neighborhood && accepts_revision(publication.revision);
        case PublicationKind::Global:
            return scope == PublicationScope::Global && accepts_revision(publication.revision);
        case PublicationKind::EnvironmentComponent:
        case PublicationKind::EnvironmentBaseline:
            return scope == PublicationScope::Environment && section == PublicationSection::State &&
                   codec != PublicationValue::Number && publication.revision == 0;
        }

        return false;
    }

  private:
    constexpr bool accepts_revision(std::uint32_t revision) const {
        return (section == PublicationSection::Info && revision == 1) ||
               (section == PublicationSection::State && revision != 0);
    }
};

} // namespace detail

/**
 * One field per datagram using generated numeric bindings. The caller provides
 * the expected source from deployment and transport context, including which
 * neighbor or global owner can send. For environment contributions, pass the
 * writer's stable identity and root schema class. Keep the binding table alive
 * with the codec. Publish changed values from the owner's derived view and
 * resend current values to recover from datagram loss. Use revisions derived
 * from durable accepted journal records, with a nonzero initial revision.
 * A committed correction goes through the owner before it republishes. Fields
 * captured together may share a revision but are received independently.
 */
template <class Binding> class PublicationCodec {
  public:
    static constexpr std::size_t max_packet_bytes = 1 + 6 * 5;

    constexpr PublicationCodec(std::uint32_t epoch, std::span<const Binding> bindings)
        : m_epoch(epoch), m_bindings(bindings) {}

    constexpr PublicationCodec(std::uint32_t epoch, std::span<const Binding> bindings, PublicationSource root)
        : m_epoch(epoch), m_bindings(bindings), m_root(root) {}

    template <std::size_t Count>
    constexpr PublicationCodec(std::uint32_t epoch, const std::array<Binding, Count>& bindings)
        : PublicationCodec(epoch, std::span<const Binding>(bindings)) {}

    template <std::size_t Count>
    constexpr PublicationCodec(std::uint32_t epoch, const std::array<Binding, Count>& bindings, PublicationSource root)
        : PublicationCodec(epoch, std::span<const Binding>(bindings), root) {}

    std::optional<std::size_t> encode(const Publication& publication, PublicationSource source,
                                      std::span<std::uint8_t> output) const {
        if (!accepts(publication, source))
            return std::nullopt;

        return detail::write_publication(publication, output);
    }

    std::optional<Publication> decode(std::span<const std::uint8_t> bytes, PublicationSource source) const {
        if (bytes.size() > max_packet_bytes)
            return std::nullopt;

        detail::PacketReader reader(bytes);
        Publication publication{};
        std::uint8_t kind = 0;
        if (!reader.byte(kind) || !reader.number(publication.epoch) || !reader.number(publication.owner) ||
            !reader.number(publication.class_id) || !reader.number(publication.revision) ||
            !reader.number(publication.field_code) || !reader.number(publication.value) || !reader.done())
            return std::nullopt;

        publication.kind = static_cast<PublicationKind>(kind);
        if (!accepts(publication, source))
            return std::nullopt;

        return publication;
    }

    constexpr bool accepts(const Publication& publication, PublicationSource source) const {
        if (publication.epoch != m_epoch ||
            source != PublicationSource{.owner = publication.owner, .class_id = publication.class_id})
            return false;

        if (publication.kind == PublicationKind::EnvironmentBaseline && source != m_root)
            return false;

        if (publication.kind == PublicationKind::EnvironmentComponent &&
            (!m_root || publication.class_id != m_root->class_id))
            return false;

        for (const auto& binding : m_bindings)
            if (detail::PublicationField(binding).accepts(publication))
                return true;

        return false;
    }

  private:
    std::uint32_t m_epoch;
    std::span<const Binding> m_bindings;
    std::optional<PublicationSource> m_root;
};

enum class PublicationResult { Applied, Ignored, Invalid, Conflict, MissingBaseline, Capacity, Overflow };

struct PublicationDatagram {
    PublicationKind kind;
    PublicationSource source;
    std::size_t bytes;
};

/**
 * Bounded sender for one epoch. Updates coalesce by scope, owner, class and
 * field. Poll round-robin after the transport's airtime gate so each ready
 * field gets its turn. A zero refresh interval disables periodic sends.
 * Time is nondecreasing session time, in milliseconds.
 */
template <std::size_t Slots> class PublicationQueue {
    static_assert(Slots > 0);

  public:
    constexpr PublicationQueue(std::uint32_t epoch, std::uint32_t refresh_ms)
        : m_epoch(epoch), m_refresh_ms(refresh_ms) {}

    template <class Binding>
    constexpr PublicationResult update(const Publication& publication, const PublicationCodec<Binding>& codec,
                                       PublicationSource source) {
        if (publication.epoch != m_epoch || !codec.accepts(publication, source))
            return PublicationResult::Invalid;

        for (std::size_t index = 0; index < m_size; ++index) {
            auto& slot = m_slots[index];
            const auto& previous = slot.publication;
            if (previous.kind == publication.kind && previous.owner == publication.owner &&
                previous.class_id == publication.class_id && previous.field_code == publication.field_code)
                return replace(slot, publication);
        }

        if (m_size == Slots)
            return PublicationResult::Capacity;

        m_slots[m_size++] = {publication, {}, true};
        return PublicationResult::Applied;
    }

    std::optional<PublicationDatagram> poll(std::uint32_t now, std::span<std::uint8_t> output) {
        if (now < m_last_time)
            return std::nullopt;

        m_last_time = now;
        for (std::size_t offset = 0; offset < m_size; ++offset) {
            const auto index = (m_next + offset) % m_size;
            auto& slot = m_slots[index];
            const bool refresh_due = m_refresh_ms != 0 && slot.last_send && now - *slot.last_send >= m_refresh_ms;
            if (!slot.dirty && !refresh_due)
                continue;

            const auto& publication = slot.publication;
            const auto bytes = detail::write_publication(publication, output);
            if (!bytes)
                continue;

            slot.dirty = false;
            slot.last_send = now;
            m_next = (index + 1) % m_size;
            return PublicationDatagram{publication.kind, {publication.owner, publication.class_id}, *bytes};
        }

        return std::nullopt;
    }

  private:
    struct Slot {
        Publication publication{};
        std::optional<std::uint32_t> last_send;
        bool dirty = false;
    };

    std::uint32_t m_epoch;
    std::uint32_t m_refresh_ms;
    std::uint32_t m_last_time = 0;
    std::size_t m_size = 0;
    std::size_t m_next = 0;
    std::array<Slot, Slots> m_slots{};

    static constexpr PublicationResult replace(Slot& slot, const Publication& publication) {
        const auto& previous = slot.publication;
        if (publication.kind == PublicationKind::EnvironmentComponent) {
            if (publication.value <= previous.value)
                return PublicationResult::Ignored;

        } else {
            if (publication.revision < previous.revision)
                return PublicationResult::Ignored;

            if (publication.revision == previous.revision)
                return publication.value == previous.value ? PublicationResult::Ignored : PublicationResult::Conflict;
        }

        slot.dirty = slot.dirty || publication.value != previous.value;
        slot.publication = publication;
        return PublicationResult::Applied;
    }
};

/**
 * Derived view of one field belonging to a configured owner. Use one slot for
 * each subscribed owner and field. A newer state revision replaces the value,
 * including decreases after a change in the owner's derived state.
 */
class ProjectionSlot {
  public:
    template <class Binding>
    constexpr ProjectionSlot(std::uint32_t epoch, std::uint32_t owner, const Binding& binding)
        : m_epoch(epoch), m_owner(owner), m_field(binding) {}

    constexpr PublicationResult merge(const Publication& publication) {
        if ((publication.kind != PublicationKind::Neighborhood && publication.kind != PublicationKind::Global) ||
            publication.epoch != m_epoch || publication.owner != m_owner || !m_field.accepts(publication))
            return PublicationResult::Invalid;

        if (publication.revision < m_revision)
            return PublicationResult::Ignored;

        if (publication.revision == m_revision) {
            return publication.value == m_value ? PublicationResult::Ignored : PublicationResult::Conflict;
        }

        m_revision = publication.revision;
        m_value = publication.value;
        return PublicationResult::Applied;
    }

    constexpr std::optional<std::uint32_t> value() const {
        if (m_revision == 0)
            return std::nullopt;

        return m_value;
    }

    constexpr std::uint32_t revision() const {
        return m_revision;
    }

  private:
    std::uint32_t m_epoch;
    std::uint32_t m_owner;
    detail::PublicationField m_field;
    std::uint32_t m_revision = 0;
    std::uint32_t m_value = 0;
};

/**
 * Derived environment view for one field. Install the root baseline before
 * accepting contributions. Flags join by OR and need no writer slots.
 * Counter slots remember nonzero components for the epoch, so retransmission
 * is safe and stale components cannot undo progress. Size Writers for the
 * expected counter writers. Excess writers and overflow leave the view unchanged.
 */
template <std::size_t Writers> class EnvironmentProjection {
  public:
    template <class Binding>
    constexpr EnvironmentProjection(std::uint32_t epoch, std::uint32_t root_owner, const Binding& binding)
        : m_epoch(epoch), m_root_owner(root_owner), m_field(binding) {}

    constexpr PublicationResult merge(const Publication& publication) {
        if ((publication.kind != PublicationKind::EnvironmentBaseline &&
             publication.kind != PublicationKind::EnvironmentComponent) ||
            publication.epoch != m_epoch || !m_field.accepts(publication))
            return PublicationResult::Invalid;

        if (publication.kind == PublicationKind::EnvironmentBaseline) {
            if (publication.owner != m_root_owner)
                return PublicationResult::Invalid;

            if (m_baseline) {
                return publication.value == *m_baseline ? PublicationResult::Ignored : PublicationResult::Conflict;
            }

            m_baseline = publication.value;
            m_value = publication.value;
            return PublicationResult::Applied;
        }

        if (!m_baseline)
            return PublicationResult::MissingBaseline;

        if (publication.value == 0)
            return PublicationResult::Ignored;

        if (m_field.codec == detail::PublicationValue::Flag) {
            if (m_value == 1)
                return PublicationResult::Ignored;

            m_value = 1;
            return PublicationResult::Applied;
        }

        auto entry = std::find_if(m_components.begin(), m_components.end(), [&](const auto& component) {
            return component.value != 0 && component.owner == publication.owner;
        });
        if (entry == m_components.end()) {
            entry = std::find_if(m_components.begin(), m_components.end(),
                                 [](const auto& component) { return component.value == 0; });
            if (entry == m_components.end())
                return PublicationResult::Capacity;
        }

        if (publication.value <= entry->value)
            return PublicationResult::Ignored;

        const auto increase = publication.value - entry->value;
        if (increase > m_field.max - m_value)
            return PublicationResult::Overflow;

        m_value += increase;
        *entry = {publication.owner, publication.value};
        return PublicationResult::Applied;
    }

    constexpr std::optional<std::uint32_t> value() const {
        if (!m_baseline)
            return std::nullopt;

        return m_value;
    }

  private:
    struct Component {
        std::uint32_t owner = 0;
        std::uint32_t value = 0;
    };

    std::uint32_t m_epoch;
    std::uint32_t m_root_owner;
    detail::PublicationField m_field;
    std::optional<std::uint32_t> m_baseline;
    std::uint32_t m_value = 0;
    std::array<Component, Writers> m_components{};
};

} // namespace bricks::tet::bayou
