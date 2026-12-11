#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <optional>
#include <vector>

namespace bricks::tet::rg_box {

class CardPresence {
  public:
    using Uid = std::vector<std::uint8_t>;
    /// Whether `uid` was just laid there; `visits` if it is visited then.
    bool observe(std::optional<Uid> uid, bool visits = true) {
        if (!uid) {
            if (m_misses < 3) ++m_misses;
            if (m_misses >= 3)
                m_uid.reset();
            return false;
        }
        m_misses = 0;
        if (m_uid == uid && !(m_again && visits))
            return false;
        if (visits)
            m_again = false;
        m_uid = std::move(uid);
        return true;
    }
    /// The next card that is visited counts as just come, also one that lies there already.
    void again() { m_again = true; }
    bool present() const { return m_uid.has_value(); }
  private:
    std::optional<Uid> m_uid;
    unsigned m_misses = 0;
    bool m_again = false;
};

// GET_VERSION response without CRC, limited to NXP NTAG21x models TET supports.
inline std::size_t ntag_pages(const std::uint8_t* version, std::size_t size) {
    if (size != 8 || version[0] != 0 || version[1] != 0x04 || version[2] != 0x04
        || version[3] != 0x02 || version[4] != 1 || version[5] != 0 || version[7] != 3)
        return 0;
    switch (version[6]) {
    case 0x0f: return 45;
    case 0x11: return 135;
    case 0x13: return 231;
    default: return 0;
    }
}

} // namespace bricks::tet::rg_box
