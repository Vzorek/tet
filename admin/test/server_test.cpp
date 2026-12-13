// Which Host and Origin the admin service answers (bricks::admin::trusted, docs/admin-internals.md#the-hosts).
#include "bricks/admin/server.hpp"
#include <cassert>
#include <iostream>
using bricks::admin::trusted;
int main() {
    // Bound to loopback: its address, localhost, and the computer's name, at its port alone.
    assert(trusted("127.0.0.1:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(trusted("localhost:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(trusted("LocalHost:8787", "http://localhost:8787", "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(trusted("pi:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(trusted("pi.local:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "Pi", 8787));
    assert(!trusted("127.0.0.1:8788", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(trusted("127.0.0.1", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 80));

    // Bound to every address: the one the request came to; localhost only over loopback.
    assert(trusted("192.168.1.20:8787", std::nullopt, "0.0.0.0", "192.168.1.20", "pi", 8787));
    assert(trusted("127.0.0.1:8787", std::nullopt, "0.0.0.0", "127.0.0.1", "pi", 8787));
    assert(trusted("localhost:8787", std::nullopt, "0.0.0.0", "127.0.0.1", "pi", 8787));
    assert(!trusted("localhost:8787", std::nullopt, "0.0.0.0", "192.168.1.20", "pi", 8787));
    assert(!trusted("192.168.1.21:8787", std::nullopt, "0.0.0.0", "192.168.1.20", "pi", 8787));

    // Another site, or a name of its own that it makes lead here (DNS rebinding), and malformed hosts.
    assert(!trusted("evil.example:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("user@127.0.0.1:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:8787/x", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:x8787", std::nullopt, "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("pi:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "", 8787));
    assert(!trusted(".local:8787", std::nullopt, "127.0.0.1", "127.0.0.1", "", 8787));

    // An Origin is the Host's own.
    assert(trusted("127.0.0.1:8787", "http://127.0.0.1:8787", "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:8787", "http://evil.example", "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:8787", "http://localhost:8787", "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:8787", "https://127.0.0.1:8787", "127.0.0.1", "127.0.0.1", "pi", 8787));
    assert(!trusted("127.0.0.1:8787", "null", "127.0.0.1", "127.0.0.1", "pi", 8787));
    std::cout << "Host and Origin trust passed\n";
}
