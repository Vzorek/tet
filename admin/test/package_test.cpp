#include "bricks/admin/root.hpp"
#include <bricks/tet/package.hpp>
#include <cassert>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>
using namespace bricks::admin;
namespace {
std::string hex(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    for (auto byte : bytes) {
        out += "0123456789abcdef"[byte >> 4];
        out += "0123456789abcdef"[byte & 15];
    }

    return out;
}

struct BrokenConsole : RootConsole {
    unsigned calls = 0;
    std::string exchange(std::string_view) override {
        ++calls;
        throw std::runtime_error("disconnected");
    }
};
} // namespace
int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream in(argv[1]);
    std::string fixture;
    in >> fixture;
    assert(!fixture.empty());
    RootProxy offline;
    const auto command = "op=inspect-package&artifact=" + fixture;
    auto result = offline.execute(command);
    assert(result.status == 200);
    assert(result.body.find("\"name\":\"golden\"") != std::string::npos);
    assert(result.body.find("\"revision\":7") != std::string::npos);
    assert(result.body.find("\"root\":\"full\"") != std::string::npos);
    assert(result.body.find("\"adapters\":[\"badge\",\"generic\"]") != std::string::npos);
    assert(offline.execute("op=status").status == 503);
    assert(offline.execute("op=inspect-package&artifact=4703").status == 400);
    assert(offline.execute(command + "00").status == 400);
    assert(offline.execute(command.substr(0, command.size() - 2)).status == 400);
    assert(offline.execute(command + "&artifact=00").status == 400);
    assert(offline.execute("op=inspect-package&artifact=zz").status == 400);
    BrokenConsole console;
    RootProxy connected(console);
    assert(connected.execute(command).status == 200 && console.calls == 0);
    assert(connected.execute("op=status").status == 503 && console.calls == 1);
    // Inspection remains local even when network operations are blocked.
    assert(connected.execute(command).status == 200 && console.calls == 1);
    assert(connected.execute("op=status").status == 503 && console.calls == 1);
    std::vector<std::uint8_t> bytes;
    for (std::size_t i = 0; i < fixture.size(); i += 2)
        bytes.push_back(std::stoul(fixture.substr(i, 2), nullptr, 16));

    auto index = bricks::tet::decode_package_index(bytes);
    const auto range = index.classes.front().logic;
    const auto extra = package_size_limit - bytes.size();
    const auto code_size = range.size + extra;
    for (unsigned i = 0; i < 4; ++i)
        bytes[range.offset - 4 + i] = code_size >> (8 * i);

    bytes.insert(bytes.begin() + range.offset, extra, ' ');
    assert(bytes.size() == package_size_limit);
    assert(offline.execute("op=inspect-package&artifact=" + hex(bytes)).status == 200);
    bytes.push_back(0);
    assert(offline.execute("op=inspect-package&artifact=" + hex(bytes)).status == 400);
}
