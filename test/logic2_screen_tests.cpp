#include "../devices/logic2/screen.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

} // namespace

using namespace bricks::tet::logic2;

int main() {
    // Both strips, as JSON.stringify writes them, in either order and with spaces.
    const Screen both{._status = {._red = 0xff}, ._display = {._red = 0x12, ._green = 0xAB, ._blue = 0x0c}};
    require(decode_screen(R"({"status":"#ff0000","display":"#12AB0c"})") == both);
    require(decode_screen(" { \"display\" : \"#12ab0C\" ,\n\"status\": \"#FF0000\" } ") == both);

    // A strip left out, an empty object, plain text and no render: dark.
    require(decode_screen(R"({"display":"#0000ff"})") == Screen{._status = {}, ._display = {._blue = 0xff}});
    require(decode_screen("{}") == Screen{});
    require(decode_screen("Waiting") == Screen{});
    require(decode_screen(std::nullopt) == Screen{});

    // Anything else is refused.
    for (const auto* text : {R"({"status":"#ff000"})", R"({"status":"ff0000"})", R"({"status":"#gg0000"})",
                             R"({"status":"#ff0000","status":"#ff0000"})", R"({"colour":"#ff0000"})",
                             R"({"status":1})", R"({"status":"#ff0000",})", R"({"status":"#ff0000"} x)",
                             R"({"status":"#ff0000")", R"({"st\"atus":"#ff0000"})", "{"})
        require(!decode_screen(text));

    // Ten buttons, each name once.
    for (std::size_t i = 0; i < buttons.size(); ++i)
        for (std::size_t j = i + 1; j < buttons.size(); ++j)
            require(buttons[i] != buttons[j]);

    std::cout << "logic2 screen tests passed\n";
}
