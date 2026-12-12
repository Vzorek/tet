#include "../devices/robodeck/screen.hpp"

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

using namespace bricks::tet::robodeck;

int main() {
    const Colour black{};
    const Colour red{._red = 0xff};
    const Colour mixed{._red = 0x12, ._green = 0xAB, ._blue = 0x0c};
    Screen out;

    // A palette and runs, as screen.js writes them, in either order and with spaces: row 0 red, then pixel (5, 1)
    // mixed, the rest black.
    require(decode_screen(R"({"palette":"000000ff000012AB0c","pixels":"64b5ac4026a"})", out));
    require(out.at(0, 0) == red && out.at(63, 0) == red);
    require(out.at(4, 1) == black && out.at(5, 1) == mixed && out.at(6, 1) == black && out.at(63, 63) == black);
    Screen same;
    require(decode_screen(" {\n\"pixels\" : \"64b5ac4026a\" , \"palette\": \"000000FF000012ab0C\" } ", same));
    require(same == out);

    // A count of 1 is left out; one run may cover every pixel; the sixteenth colour is p.
    require(decode_screen(R"({"palette":"000000ff0000","pixels":"ba4093ab"})", out));
    require(out.at(0, 0) == red && out.at(1, 0) == black && out.at(62, 63) == black && out.at(63, 63) == red);
    std::string sixteen;
    for (int i = 0; i < 16; ++i)
        sixteen += i == 15 ? "12ab0c" : "000000";
    require(decode_screen("{\"palette\":\"" + sixteen + "\",\"pixels\":\"4096p\"}", out));
    require(out.at(17, 42) == mixed);

    // Without pixels, the palette's first colour everywhere; without a palette, black only.
    require(decode_screen(R"({"palette":"ff0000"})", out) && out.at(0, 0) == red && out.at(63, 63) == red);
    require(decode_screen(R"({"pixels":"4096a"})", out) && out == Screen{});

    // An empty object, plain text and no render: dark.
    require(decode_screen("{}", out) && out == Screen{});
    require(decode_screen("Waiting", out) && out == Screen{});
    require(decode_screen(std::nullopt, out) && out == Screen{});

    // Anything else is refused: too few or too many pixels, a letter past the palette, a leading zero, a count without a
    // letter, a palette of no colours, of 17, or not of whole colours, keys twice or unknown, broken JSON.
    for (const std::string& text :
         {std::string(R"({"pixels":"4095a"})"), std::string(R"({"pixels":"4097a"})"),
          std::string(R"({"palette":"000000ff0000","pixels":"4096c"})"),
          std::string(R"({"pixels":"04096a"})"), std::string(R"({"pixels":"4096a1"})"),
          std::string(R"({"pixels":"40960a"})"), std::string(R"({"pixels":"4096A"})"),
          std::string(R"({"palette":""})"), "{\"palette\":\"" + sixteen + "000000\"}", std::string(R"({"palette":"ff00"})"),
          std::string(R"({"palette":"gg0000"})"), std::string(R"({"palette":"ff0000","palette":"ff0000"})"),
          std::string(R"({"pixels":"4096a","pixels":"4096a"})"), std::string(R"({"colour":"ff0000"})"),
          std::string(R"({"palette":1})"), std::string(R"({"palette":"ff0000",})"),
          std::string(R"({"palette":"ff0000"} x)"), std::string(R"({"palette":"ff0000")"),
          std::string(R"({"pal\"ette":"ff0000"})"), std::string("{")})
        require(!decode_screen(text, out));

    // Five buttons, each name once.
    for (std::size_t i = 0; i < buttons.size(); ++i)
        for (std::size_t j = i + 1; j < buttons.size(); ++j)
            require(buttons[i] != buttons[j]);

    std::cout << "robodeck screen tests passed\n";
}
