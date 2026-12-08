#pragma once

#include "bricks/tet/guests/card.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bricks::tet::test {

/**
 * @brief An NXP NTAG in memory, an NTAG215 unless given another page count. The card can leave the field at a chosen
 * write: that write reaches the card whole, torn or not at all, and every later access fails until it is presented
 * again.
 */
class FakeCard final : public bayou::CardSession {
  public:
    enum class Leave { Before, Landed, Torn };

    std::vector<Page> _pages;
    std::vector<std::uint8_t> _uid{0x04, 0x11, 0x22, 0x33, 0x44, 0x00, 0x00};
    std::size_t _page_count;
    std::size_t _writes = 0;
    std::optional<std::size_t> _leave_at; ///< Index of the write during which the card leaves.
    Leave _leave = Leave::Before;
    bool _present = true;

    explicit FakeCard(std::uint16_t serial, std::size_t pages = 135) : _pages(pages), _page_count(pages) {
        _uid[5] = static_cast<std::uint8_t>(serial >> 8);
        _uid[6] = static_cast<std::uint8_t>(serial);
    }

    /// The card's id: its UID's six serial bytes.
    std::uint64_t id() const {
        return 0x11'2233'4400'00 | std::uint64_t{_uid[5]} << 8 | _uid[6];
    }

    std::span<const std::uint8_t> uid() const override {
        return _uid;
    }

    std::size_t page_count() const override {
        return _page_count;
    }

    bool read(std::size_t page, Page& out) override {
        if (!_present || page >= _pages.size())
            return false;

        out = _pages[page];
        return true;
    }

    bool write(std::size_t page, const Page& in) override {
        if (!_present || page >= _pages.size())
            return false;

        if (_leave_at && _writes == *_leave_at) {
            ++_writes;
            _present = false;

            if (_leave == Leave::Landed)
                _pages[page] = in;

            if (_leave == Leave::Torn)
                _pages[page] = {in[0], in[1], 0xde, 0xad};

            return false;
        }

        ++_writes;
        _pages[page] = in;
        return true;
    }

    /// Leave during the `index`th write from now.
    void leave_after(std::size_t index, Leave how) {
        _leave_at = _writes + index;
        _leave = how;
    }

    void present() {
        _present = true;
        _leave_at.reset();
    }
};

} // namespace bricks::tet::test
