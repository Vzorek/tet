#pragma once

#include <algorithm>
#include <charconv>
#include <concepts>
#include <string>
#include <string_view>
#include <system_error>

namespace bricks::tet {

/// @brief The words of a line, read like a `std::istringstream`, which costs a device 150 KB of flash for its locales.
class Words {
  public:
    explicit Words(std::string_view line) : m_rest(line) {}

    /// The next word; none is empty and fails.
    Words& operator>>(std::string& out) {
        constexpr std::string_view space = " \t\r\n";
        m_rest.remove_prefix(std::min(m_rest.find_first_not_of(space), m_rest.size()));
        out = m_rest.substr(0, m_rest.find_first_of(space));
        m_rest.remove_prefix(out.size());
        m_ok = m_ok && !out.empty();
        return *this;
    }

    /// The next word as a decimal number; anything else, or one out of range, is 0 and fails.
    template <std::integral T> Words& operator>>(T& out) {
        std::string word;
        *this >> word;
        const auto* end = word.data() + word.size();
        T number = 0;
        const auto [at, error] = std::from_chars(word.data() + word.starts_with('+'), end, number);
        m_ok = m_ok && error == std::errc{} && at == end;
        out = m_ok ? number : T{0};
        return *this;
    }

    explicit operator bool() const {
        return m_ok;
    }

  private:
    std::string_view m_rest;
    bool m_ok = true;
};

} // namespace bricks::tet
