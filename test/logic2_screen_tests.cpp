#include "../devices/logic2/screen.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string>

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
    const auto filled = [](Colour colour) {
        Screen out;
        out._status.fill(colour);
        out._display.fill(colour);
        return out;
    };
    const Colour red{._red = 0xff};
    const Colour mixed{._red = 0x12, ._green = 0xAB, ._blue = 0x0c};

    // One colour for each whole strip, as JSON.stringify writes it, in either order and with spaces.
    Screen both;
    both._status.fill(red);
    both._display.fill(mixed);
    require(decode_screen(R"({"status":"#ff0000","display":"#12AB0c"})") == both);
    require(decode_screen(" { \"display\" : \"#12ab0C\" ,\n\"status\": \"#FF0000\" } ") == both);

    // A colour for each LED, in wiring order: the status strip's third, the 10×10's LED 42 (row 4, column 2).
    std::string status(30, '0');
    status.replace(12, 6, "ff0000");
    std::string display(600, '0');
    display.replace(6 * 42, 6, "12ab0c");
    const auto each = decode_screen("{\"status\":\"" + status + "\",\"display\":\"" + display + "\"}");
    require(each.has_value());
    Screen expected;
    expected._status[2] = red;
    expected._display[42] = mixed;
    require(*each == expected);
    require(decode_screen("{\"display\":\"" + std::string(600, 'f') + "\"}")->_display ==
            filled(Colour{._red = 0xff, ._green = 0xff, ._blue = 0xff})._display);

    // A strip left out, an empty object, plain text and no render: dark.
    require(decode_screen(R"({"display":"#0000ff"})") == [&] {
        Screen out;
        out._display.fill(Colour{._blue = 0xff});
        return out;
    }());
    require(decode_screen("{}") == Screen{});
    require(decode_screen("Waiting") == Screen{});
    require(decode_screen(std::nullopt) == Screen{});

    // Anything else is refused, wrong sizes included.
    for (const std::string& text : {std::string(R"({"status":"#ff000"})"), std::string(R"({"status":"ff0000"})"),
                                   std::string(R"({"status":"#gg0000"})"),
                                   std::string(R"({"status":"#ff0000","status":"#ff0000"})"),
                                   std::string(R"({"colour":"#ff0000"})"), std::string(R"({"status":1})"),
                                   std::string(R"({"status":"#ff0000",})"), std::string(R"({"status":"#ff0000"} x)"),
                                   std::string(R"({"status":"#ff0000")"), std::string(R"({"st\"atus":"#ff0000"})"),
                                   std::string("{"), "{\"status\":\"" + std::string(24, '0') + "\"}",
                                   "{\"status\":\"" + std::string(36, '0') + "\"}",
                                   "{\"display\":\"" + std::string(594, '0') + "\"}",
                                   "{\"display\":\"" + std::string(30, '0') + "\"}",
                                   "{\"display\":\"" + std::string(599, '0') + "g\"}"})
        require(!decode_screen(text));

    // Ten buttons, each name once.
    for (std::size_t i = 0; i < buttons.size(); ++i)
        for (std::size_t j = i + 1; j < buttons.size(); ++j)
            require(buttons[i] != buttons[j]);

    std::cout << "logic2 screen tests passed\n";
}
