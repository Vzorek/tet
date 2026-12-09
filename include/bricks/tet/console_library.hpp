#pragma once
#include "bricks/tet/objects.hpp"
#include <charconv>
#include <iomanip>
#include <optional>
#include <sstream>
#include <stdexcept>
namespace bricks::tet {
// Read-only bounded console extension. Library is injected to keep host tests independent of hardware.
template <class Library> std::optional<std::string> library_query(const Library& library, std::string_view command) {
    std::istringstream input{std::string(command)};
    std::string verb, a, b, c, extra;
    input >> verb;
    if (verb != "games" && verb != "read")
        return std::nullopt;

    auto number = [](const std::string& value) {
        std::uint64_t n = 0;
        auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), n, 16);
        if (value.empty() || error != std::errc{} || end != value.data() + value.size())
            throw std::runtime_error("invalid query argument");

        return n;
    };
    std::ostringstream out;
    out << "TET OK " << verb << ' ' << std::hex;
    if (verb == "games") {
        if (!(input >> a >> b) || input >> extra)
            throw std::runtime_error("games requires index and version");

        auto index = number(a);
        if (b != "-" && number(b) != library._version)
            throw std::runtime_error("library changed; refresh catalog");

        out << library._version << ' ';
        for (const auto& item : library.items())
            if (item.kind == ObjectKind::Game) {
                if (index-- == 0) {
                    out << item.id << ' ' << item.size;
                    return out.str();
                }
            }

        out << "0 0";
    } else {
        if (!(input >> a >> b >> c) || input >> extra)
            throw std::runtime_error("read requires id, offset and count");

        auto id = number(a), offset = number(b), count = number(c);
        auto item = library.find(id);
        if (!item || count == 0 || count > 256 || offset > item->size)
            throw std::runtime_error("invalid object range");

        const auto bytes = library.read(id, offset, count);
        out << item->size << ' ';
        if (bytes.empty())
            out << '-';

        for (auto byte : bytes)
            out << std::setfill('0') << std::setw(2) << unsigned(byte);
    }

    return out.str();
}
} // namespace bricks::tet
