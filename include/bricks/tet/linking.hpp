#pragma once

#include "bricks/tet/airtime.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/run_control.hpp"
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

// Classes linked to devices by hand (tet/docs/distribution.md#linking-by-hand).
namespace bricks::tet {

/**
 * @brief `0xcb`: the root tells one device its class by Flood, that it has none any more, or to show itself.
 *
 * Wire format, little endian: the tag, u32 run, the device's 6-byte id, u8 what, and for a link str8 class.
 */
struct LinkFrame {
    static constexpr std::uint8_t tag = 0xcb;

    enum class What : std::uint8_t { Unlink, Link, Blink };

    std::uint32_t run = 0;
    DeviceId id = 0;
    What what = What::Unlink;
    std::string class_name{}; ///< A link's.

    std::vector<std::uint8_t> encode() const {
        std::vector<std::uint8_t> out{tag};
        detail::put(out, run, 4);
        detail::put(out, id, device_id_bytes);
        out.push_back(static_cast<std::uint8_t>(what));

        if (what == What::Link)
            detail::put_string(out, class_name, 1);

        return out;
    }

    static std::optional<LinkFrame> read(std::span<const std::uint8_t> frame) {
        try {
            detail::Reader in{.bytes = frame};

            if (in.get(1) != tag)
                return std::nullopt;

            LinkFrame out{.run = static_cast<std::uint32_t>(in.get(4)), .id = in.get(device_id_bytes)};
            const auto what = in.get(1);

            if (what > static_cast<std::uint8_t>(What::Blink))
                return std::nullopt;

            out.what = static_cast<What>(what);

            if (out.what == What::Link)
                out.class_name = in.get_string(1);

            return in.remaining() == 0 ? std::optional(std::move(out)) : std::nullopt;
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
    }
};

/// The root's `LinkFrame`s on their way, each sent a few times, as nothing acknowledges them; a device that missed all
/// is told again when it next says that it waits.
class LinkSender final : public Airtime::Source {
  public:
    static constexpr std::uint64_t period_ms = 2000;
    static constexpr unsigned times = 3;

    /// In place of what was on its way to the device, a blink beside it.
    void send(LinkFrame frame) {
        const auto blink = frame.what == LinkFrame::What::Blink;
        std::erase_if(m_due, [&](const Due& due) {
            return due.frame.id == frame.id && (due.frame.what == LinkFrame::What::Blink) == blink;
        });
        m_due.push_back({.frame = std::move(frame)});
    }

    void clear() {
        m_due.clear();
    }

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        const auto due =
            std::ranges::find_if(m_due, [&](const Due& candidate) { return local_ms >= candidate.next_ms; });

        if (due == m_due.end())
            return std::nullopt;

        const auto bytes = due->frame.encode();
        std::ranges::copy(bytes, output.begin());
        due->next_ms = local_ms + period_ms;

        if (--due->left == 0)
            m_due.erase(due);

        return Airtime::Frame{.bytes = bytes.size(), .nearby = false};
    }

  private:
    struct Due {
        LinkFrame frame;
        std::uint64_t next_ms = 0;
        unsigned left = times;
    };

    std::vector<Due> m_due;
};

/// A device as the organizer's list shows it.
struct ListedDevice {
    enum class State : std::uint8_t {
        Waiting, ///< Has no class here and wants one.
        Linked,  ///< Was given one and has not joined yet.
        Joined,  ///< Plays.
        Known,   ///< Is only named in the setup.
    };

    DeviceId id = 0;
    State state = State::Known;
    std::string class_name{};
    std::string type{};
    std::optional<std::uint64_t> heard_ms{}; ///< The local time.
    std::string name{};                      ///< Its persistent name.
    std::optional<Setup::Place> place{};
    std::string nickname{};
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
