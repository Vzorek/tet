#include "bricks/tet/lvar/levels.hpp"
#include "bricks/tet/lvar/network.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>
#include <vector>

using namespace bricks::tet::lvar;

namespace {

void check(bool ok, std::source_location at = std::source_location::current()) {
    if (!ok) {
        std::cerr << at.file_name() << ':' << at.line() << ": check failed\n";
        std::abort();
    }
}

Observation connected(const Network& network, std::vector<std::size_t> nodes) {
    return network.connected(nodes);
}

constexpr std::size_t node_count = 4;
constexpr std::array<std::pair<std::size_t, std::size_t>, 6> links{{{0, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}, {2, 3}}};

Network network_of(unsigned link_mask) {
    Network out{node_count};

    for (std::size_t i = 0; i < links.size(); ++i) {
        if (link_mask & (1u << i))
            out.connect(links[i].first, links[i].second);
    }

    return out;
}

/// Connectivity computed independently, by transitive closure of the links.
bool reachable(unsigned link_mask, std::size_t from, std::size_t to) {
    bool reach[node_count][node_count] = {};

    for (std::size_t i = 0; i < node_count; ++i)
        reach[i][i] = true;

    for (std::size_t i = 0; i < links.size(); ++i) {
        if (link_mask & (1u << i))
            reach[links[i].first][links[i].second] = reach[links[i].second][links[i].first] = true;
    }

    for (std::size_t k = 0; k < node_count; ++k)
        for (std::size_t i = 0; i < node_count; ++i)
            for (std::size_t j = 0; j < node_count; ++j)
                reach[i][j] = reach[i][j] || (reach[i][k] && reach[k][j]);

    return reach[from][to];
}

void networks() {
    Network paths{5};
    check(connected(paths, {0, 4}) == Observation::Pending);
    check(connected(paths, {}) == Observation::Established);
    check(connected(paths, {3}) == Observation::Established);
    check(connected(paths, {0, 5}) == Observation::Invalid);

    check(paths.connect(4, 2) == Change::Changed);
    check(paths.connect(2, 4) == Change::Unchanged);
    check(paths.connect(0, 2) == Change::Changed);
    check(connected(paths, {0, 4}) == Observation::Established);
    check(connected(paths, {0, 1, 4}) == Observation::Pending);
    check(connected(paths, {0, 4, 1}) == Observation::Pending);
    check(paths.connect(4, 0) == Change::Unchanged); // A second route between connected nodes.

    check(paths.connect(1, 1) == Change::Invalid);
    check(paths.connect(1, 5) == Change::Invalid);
    check(paths.connect(5, 1) == Change::Invalid);
    check(connected(paths, {0, 1}) == Observation::Pending);

    check(paths.merge(Network{4}) == Change::Invalid);
    check(paths.merge(Network{5}) == Change::Unchanged);
    check(paths.merge(paths) == Change::Unchanged);

    Network invalid{5};
    invalid._leaders = {0, 0, 1, 3, 4}; // Node 2 is led by a node that does not lead itself.
    check(!invalid.valid());
    check(paths.merge(invalid) == Change::Invalid);
    check(invalid.merge(paths) == Change::Invalid);
    invalid._leaders = {0, 2, 2, 3, 4}; // Led by a larger node.
    check(!invalid.valid());
    check(invalid.connect(0, 1) == Change::Invalid);
    check(connected(invalid, {0}) == Observation::Invalid);

    check(!Network{0}.valid());
    check(Network{Network::max_nodes}.valid());
    check(!Network{Network::max_nodes + 1}.valid());

    // Joining two groups that only a third replica links merges them transitively.
    Network chain{Network::max_nodes}, rest{Network::max_nodes};

    for (std::size_t i = 0; i + 1 < Network::max_nodes; ++i)
        (i % 2 ? chain : rest).connect(i + 1, i);

    check(connected(chain, {0, 255}) == Observation::Pending);
    check(chain.merge(rest) == Change::Changed);
    check(connected(chain, {0, 255}) == Observation::Established);
}

void network_laws() {
    constexpr unsigned masks = 1u << links.size();

    for (unsigned a = 0; a < masks; ++a) {
        const auto x = network_of(a);

        for (std::size_t i = 0; i < node_count; ++i)
            for (std::size_t j = 0; j < node_count; ++j)
                check((connected(x, {i, j}) == Observation::Established) == reachable(a, i, j));

        for (unsigned b = 0; b < masks; ++b) {
            const auto y = network_of(b);
            auto xy = x, yx = y;
            xy.merge(y);
            yx.merge(x);
            check(xy._leaders == yx._leaders);
            check(xy._leaders == network_of(a | b)._leaders); // Merging equals applying every link.
            check(xy.merge(y) == Change::Unchanged);
            check(xy.merge(x) == Change::Unchanged);

            for (std::size_t i = 0; i < node_count; ++i)
                for (std::size_t j = 0; j < node_count; ++j)
                    if (connected(x, {i, j}) == Observation::Established)
                        check(connected(xy, {i, j}) == Observation::Established);

            for (unsigned c = 0; c < masks; c += 5) {
                const auto z = network_of(c);
                auto left = xy, right = y;
                left.merge(z);
                right.merge(z);
                auto x_yz = x;
                x_yz.merge(right);
                check(left._leaders == x_yz._leaders);
            }
        }
    }

    // Every order of the same links gives the same state.
    std::array<std::size_t, 4> order{0, 1, 2, 3};
    const std::array<std::pair<std::size_t, std::size_t>, 4> some{{{3, 1}, {5, 4}, {4, 1}, {0, 5}}};
    std::vector<std::uint16_t> expected;

    do {
        Network network{6};

        for (const auto i : order)
            network.connect(some[i].first, some[i].second);

        if (expected.empty())
            expected = network._leaders;

        check(network._leaders == expected);
    } while (std::next_permutation(order.begin(), order.end()));
}

void levels() {
    Levels skills{3};
    check(skills.reached_by(0, 1) == Observation::Established);
    check(skills.reached_by(1, 1) == Observation::Pending);
    check(skills.reach({.writer = 7, .level = 2}) == Change::Changed);
    check(skills.reach({.writer = 7, .level = 2}) == Change::Unchanged);
    check(skills.reach({.writer = 7, .level = 1}) == Change::Unchanged); // Out of order.
    check(skills.reached_by(1, 2) == Observation::Established);
    check(skills.reached_by(2, 1) == Observation::Pending); // One device counts once.
    check(skills.reach({.writer = 3, .level = 1}) == Change::Changed);
    check(skills.reached_by(2, 1) == Observation::Established);
    check(skills.reached_by(2, 2) == Observation::Pending);
    check(skills._entries == std::vector<Levels::Entry>{{.writer = 3, .level = 1}, {.writer = 7, .level = 2}});

    check(skills.reach({.writer = 3, .level = 0}) == Change::Invalid);
    check(skills.reach({.writer = 3, .level = 4}) == Change::Invalid);
    check(skills.reach({.writer = 9, .level = std::numeric_limits<std::uint64_t>::max()}) == Change::Invalid);
    check(skills.reached_by(1, 0) == Observation::Invalid);
    check(skills.reached_by(1, 4) == Observation::Invalid);
    check(skills.reached_by(std::numeric_limits<std::uint64_t>::max(), 1) == Observation::Pending);
    check(skills._entries.size() == 2);

    check(skills.merge(Levels{2}) == Change::Invalid);
    check(skills.merge(Levels{3}) == Change::Unchanged);
    check(skills.merge(skills) == Change::Unchanged);

    Levels invalid{3};

    for (const auto& entries : {std::vector<Levels::Entry>{{.writer = 1, .level = 1}, {.writer = 2, .level = 4}},
                                std::vector<Levels::Entry>{{.writer = 1, .level = 1}, {.writer = 2, .level = 0}},
                                std::vector<Levels::Entry>{{.writer = 1, .level = 1}, {.writer = 1, .level = 2}},
                                std::vector<Levels::Entry>{{.writer = 2, .level = 1}, {.writer = 1, .level = 1}}}) {
        invalid._entries = entries;
        check(skills.merge(invalid) == Change::Invalid);
        check(skills._entries.size() == 2); // No partial merge of a valid prefix.
        check(invalid.reach({.writer = 5, .level = 1}) == Change::Invalid);
        check(invalid.reached_by(0, 1) == Observation::Invalid);
    }

    check(!Levels{0}.valid());
    check(Levels{0}.reach({.writer = 1, .level = 0}) == Change::Invalid);

    Levels many{1};

    for (std::uint64_t i = 65; i > 0; --i)
        check(many.reach({.writer = i * 1000, .level = 1}) == Change::Changed);

    check(many.reached_by(65, 1) == Observation::Established);
    check(many.reached_by(66, 1) == Observation::Pending);
}

Levels levels_of(unsigned index) {
    Levels out{2};

    // Each of three writers is absent or has reached level 1 or 2.
    for (std::uint64_t writer = 0; writer < 3; ++writer, index /= 3) {
        if (index % 3 != 0)
            out.reach({.writer = writer, .level = index % 3});
    }

    return out;
}

void level_laws() {
    for (unsigned a = 0; a < 27; ++a)
        for (unsigned b = 0; b < 27; ++b) {
            const auto x = levels_of(a), y = levels_of(b);
            auto xy = x, yx = y;
            xy.merge(y);
            yx.merge(x);
            check(xy._entries == yx._entries);
            check(xy.merge(x) == Change::Unchanged && xy.merge(y) == Change::Unchanged);

            for (std::uint64_t count = 0; count <= 3; ++count)
                for (std::uint64_t level = 1; level <= 2; ++level)
                    if (x.reached_by(count, level) == Observation::Established)
                        check(xy.reached_by(count, level) == Observation::Established);

            for (unsigned c = 0; c < 27; ++c) {
                const auto z = levels_of(c);
                auto left = xy, yz = y, right = x;
                left.merge(z);
                yz.merge(z);
                right.merge(yz);
                check(left._entries == right._entries);
            }
        }
}

} // namespace

int main() {
    networks();
    network_laws();
    levels();
    level_laws();
    std::cout << "network and levels tests passed\n";
}
