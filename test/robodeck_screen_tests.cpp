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

    // What the render set: a pixel, a rectangle cut to the panel, all of it; what it does not set stays.
    Picture picture;
    require(picture.screen() == Screen{});
    picture.rect(0, 0, 64, 1, 0xff0000);
    picture.set(5, 1, 0x12ab0c);
    require(picture.screen().at(63, 0) == red && picture.screen().at(5, 1) == mixed && picture.screen().at(4, 1) == black);
    picture.rect(60, 60, 10, 10, 0x12ab0c);
    require(picture.screen().at(63, 63) == mixed && picture.screen().at(59, 63) == black);
    const auto version = picture.version();
    picture.set(64, 0, 0xffffff);
    picture.set(0, -1, 0xffffff);
    picture.rect(10, 10, 0, 5, 0xffffff);
    picture.set(0, 0, 0x1000000);
    require(picture.version() == version);
    picture.fill(0xff0000);
    require(picture.screen().at(0, 0) == red && picture.screen().at(63, 63) == red);

    // At most 16 colours: a colour no pixel uses any more makes room; with all 16 in use, the nearest is drawn.
    picture.clear();
    for (int i = 1; i < 16; ++i)
        picture.set(i, 0, i * 0x10);
    require(picture.screen().at(15, 0) == Colour{._blue = 0xf0});
    picture.set(1, 0, 0);
    picture.set(1, 0, 0xff0000);
    require(picture.screen().at(1, 0) == red);
    picture.set(20, 0, 0x0000f1);
    require(picture.screen().at(20, 0) == Colour{._blue = 0xf0});

    std::cout << "robodeck screen tests passed\n";
}
