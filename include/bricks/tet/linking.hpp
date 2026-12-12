#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/guests/card.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/session_control.hpp"
#include "bricks/tet/wire.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Classes the organizer stores on devices, and the root's answers to joins (docs/sessions.md).
namespace bricks::tet {

/**
 * @brief `0xcb`: the root tells one device in its reach the class the organizer stored on it, or that it has none any
 * more; or tells a device by Flood that it admitted it with its class, or to show itself.
 *
 * Wire format, little endian: the tag, u32 session, the device's 6-byte id, u8 what, and for a link str8 class, for an
 * answer u8 class index and u32 owner number.
 */
struct LinkFrame {
    static constexpr std::uint8_t tag = 0xcb;

    enum class What : std::uint8_t { Unlink, Link, Blink, Joined };

    std::uint32_t session = 0;
    DeviceId id = 0;
    What what = What::Unlink;
    std::string class_name{};     ///< A link's.
    std::uint8_t class_index = 0; ///< An answer's: the class the root admitted the device with.
    std::uint32_t owner = 0;      ///< An answer's.

    /// Whether it goes to neighbours only: what the organizer stores on a device reaches it only in the root's reach.
    bool nearby() const {
        return what == What::Link || what == What::Unlink;
    }

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, session, 4);
        detail::put(out, id, device_id_bytes);
        out.push_back(static_cast<std::uint8_t>(what));

        if (what == What::Link)
            detail::put_string(out, class_name, 1);

        if (what == What::Joined) {
            out.push_back(class_index);
            detail::put(out, owner, 4);
        }

        return out;
    }

    static std::optional<LinkFrame> read(std::span<const std::uint8_t> frame) {
        try {
            detail::Reader in{.bytes = frame};

            if (in.get(1) != tag)
                return std::nullopt;

            LinkFrame out{.session = static_cast<std::uint32_t>(in.get(4)), .id = in.get(device_id_bytes)};
            const auto what = in.get(1);

            if (what > static_cast<std::uint8_t>(What::Joined))
                return std::nullopt;

            out.what = static_cast<What>(what);

            if (out.what == What::Link)
                out.class_name = in.get_string(1);

            if (out.what == What::Joined) {
                out.class_index = static_cast<std::uint8_t>(in.get(1));
                out.owner = static_cast<std::uint32_t>(in.get(4));
            }

            return in.remaining() == 0 ? std::optional(std::move(out)) : std::nullopt;
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }
};

/// The root's `LinkFrame`s on their way, each sent a few times, as nothing acknowledges them, and an answer once; a
/// device that missed all is told again when it next joins or says that it waits.
class LinkSender final : public Airtime::Source {
  public:
    static constexpr std::uint64_t period_ms = 2000;
    static constexpr unsigned times = 3;

    /// In place of what was on its way to the device: a blink beside the rest, and an answer beside a link, which
    /// replaces an answer.
    void send(LinkFrame frame) {
        const auto kind = [](LinkFrame::What what) {
            return what == LinkFrame::What::Blink ? 0 : what == LinkFrame::What::Joined ? 1 : 2;
        };
        std::erase_if(m_due, [&](const Due& due) {
            return due.frame.id == frame.id &&
                   (kind(due.frame.what) == kind(frame.what) || (kind(frame.what) == 2 && kind(due.frame.what) == 1));
        });
        const auto left = frame.what == LinkFrame::What::Joined ? 1u : times;
        m_due.push_back({.frame = std::move(frame), .left = left});
    }

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        const auto due =
            std::ranges::find_if(m_due, [&](const Due& candidate) { return local_ms >= candidate.next_ms; });

        if (due == m_due.end())
            return std::nullopt;

        const auto bytes = due->frame.encode();
        const auto nearby = due->frame.nearby();
        std::ranges::copy(bytes, output.begin());
        due->next_ms = local_ms + period_ms;

        if (--due->left == 0)
            m_due.erase(due);

        return Airtime::Frame{.bytes = bytes.size(), .nearby = nearby};
    }

  private:
    struct Due {
        LinkFrame frame;
        std::uint64_t next_ms = 0;
        unsigned left = times;
    };

    std::vector<Due> m_due;
};

/**
 * @brief `0xcc`: a device tells the root by Flood which card is on its reader, or that none is any more.
 *
 * Wire format, little endian: the tag, u32 session, the card's 6-byte id (0: none), u8 class index (`no_class`: it has none
 * in this session, or not one the device hosts), u8 1 if it is labelled, u8 colour, u16 marking, u32 the newest
 * correction it wrote to the card in provisioning (0: none; docs/sessions.md).
 */
struct GuestFrame {
    static constexpr std::uint8_t tag = 0xcc;
    static constexpr std::uint8_t no_class = 0xff;

    std::uint32_t session = 0;
    DeviceId card = 0;
    std::uint8_t class_index = no_class;
    std::optional<bayou::CardLabel> label{};
    std::uint32_t corrected = 0;

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, session, 4);
        detail::put(out, card, device_id_bytes);
        out.push_back(class_index);
        out.push_back(label.has_value());
        out.push_back(label ? label->colour : 0);
        detail::put(out, label ? label->marking : 0, 2);
        detail::put(out, corrected, 4);
        return out;
    }

    static std::optional<GuestFrame> read(std::span<const std::uint8_t> frame) {
        try {
            detail::Reader in{.bytes = frame};

            if (in.get(1) != tag)
                return std::nullopt;

            GuestFrame out{.session = static_cast<std::uint32_t>(in.get(4)),
                           .card = in.get(device_id_bytes),
                           .class_index = static_cast<std::uint8_t>(in.get(1))};
            const auto labelled = in.get(1);
            const auto colour = static_cast<std::uint8_t>(in.get(1));
            const auto marking = static_cast<std::uint16_t>(in.get(2));
            out.corrected = static_cast<std::uint32_t>(in.get(4));

            if (labelled)
                out.label = bayou::CardLabel{.colour = colour, .marking = marking};

            return labelled <= 1 && in.remaining() == 0 ? std::optional(std::move(out)) : std::nullopt;
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }

    bool operator==(const GuestFrame&) const = default;
};

/// A device's `GuestFrame`s: one for a card that has lain on its reader for two seconds, so that a tap costs nothing,
/// and once a minute while it stays; two when a card reported is gone.
class GuestSender final : public Airtime::Source {
  public:
    static constexpr std::uint64_t steady_ms = 2000;
    static constexpr std::uint64_t gone_again_ms = 10'000;
    static constexpr std::uint64_t period_ms = 60'000;
    static constexpr std::uint64_t forgotten_ms = 150'000; ///< The root forgets one it has not heard of for so long.

    /// What is on the reader now: to be called at every poll.
    void now(const GuestFrame& frame, std::uint64_t local_ms) {
        if (frame == m_frame)
            return;

        m_frame = frame;
        m_next_ms = local_ms + steady_ms;
        m_gone = frame.card == 0 && m_reported ? 2 : 0;
    }

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        const bool present = m_frame.card != 0;

        if ((!present && m_gone == 0) || local_ms < m_next_ms)
            return std::nullopt;

        m_reported = present;
        m_gone -= m_gone != 0;
        m_next_ms = local_ms + (present ? period_ms : gone_again_ms);
        const auto bytes = m_frame.encode();
        std::ranges::copy(bytes, output.begin());
        return Airtime::Frame{.bytes = bytes.size(), .nearby = false};
    }

  private:
    GuestFrame m_frame{};
    std::uint64_t m_next_ms = 0;
    bool m_reported = false; ///< The last frame sent named a card.
    unsigned m_gone = 0;     ///< Frames left to say that it is gone.
};

/// A device as the organizer's list shows it.
struct ListedDevice {
    enum class State : std::uint8_t {
        Waiting, ///< Has no class here and wants one.
        Linked,  ///< The organizer stored one on it; it has not joined with it yet.
        Joined,  ///< Plays.
        Known,   ///< Is only named in the root's notes.
    };

    DeviceId id = 0;
    State state = State::Known;
    std::string class_name{};
    std::string type{};
    std::optional<std::uint64_t> heard_ms{}; ///< The local time.
    std::string name{};                      ///< Its persistent name.
    std::optional<Notes::Place> place{};
    std::string nickname{};

    /// The card on its reader.
    struct Guest {
        DeviceId id = 0;
        std::string class_name{}; ///< Empty: none yet.
        std::optional<bayou::CardLabel> label{};
        std::uint64_t heard_ms = 0; ///< The local time.
    };

    std::optional<Guest> guest{};
};

constexpr std::string_view name(ListedDevice::State state) {
    switch (state) {
    case ListedDevice::State::Waiting:
        return "waiting";
    case ListedDevice::State::Linked:
        return "linked";
    case ListedDevice::State::Joined:
        return "joined";
    case ListedDevice::State::Known:
        break;
    }

    return "known";
}

} // namespace bricks::tet
