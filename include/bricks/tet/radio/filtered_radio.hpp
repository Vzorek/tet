#pragma once

#include "bricks/disnet/radio_link.hpp"

#include <functional>
#include <optional>
#include <span>
#include <utility>

namespace bricks::tet {

/**
 * @brief A raw radio that hears only the frames `hears` lets through, by the MAC they came from: the firmware's bench
 * aids that pretend boards are out of reach or frames lost (`reach` and `loss` in the console).
 */
template <bricks::disnet::mesh::Radio R> class FilteredRadio {
  public:
    using Address = typename R::Address;
    using RawCallback = typename R::RawCallback;
    static constexpr std::size_t max_raw_bytes = R::max_raw_bytes;

    FilteredRadio(R& radio, std::function<bool(const Address&)> hears) : m_radio(radio), m_hears(std::move(hears)) {}

    Address my_address() const {
        return m_radio.my_address();
    }

    bool broadcast_raw(std::span<const std::uint8_t> frame) {
        return m_radio.broadcast_raw(frame);
    }

    void register_raw_callback(RawCallback callback) {
        if (!callback) {
            m_radio.register_raw_callback({});
            return;
        }

        m_radio.register_raw_callback([this, callback = std::move(callback)](
                                          Address source, std::span<const std::uint8_t> frame,
                                          std::optional<std::int8_t> rssi) {
            if (m_hears(source))
                callback(source, frame, rssi);
        });
    }

  private:
    R& m_radio;
    std::function<bool(const Address&)> m_hears;
};

} // namespace bricks::tet
