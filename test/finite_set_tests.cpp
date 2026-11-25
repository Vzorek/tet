#include "bricks/tet/lvar/finite_set.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

using namespace bricks::tet::lvar;

// Keep verification active in Release builds too.
static void check(bool condition) {
    if (!condition) {
        std::cerr << "finite-set check failed\n";
        std::abort();
    }
}

static std::vector<std::size_t> members_of(unsigned mask) {
    std::vector<std::size_t> members;
    for (std::size_t i = 0; i < 8; ++i) {
        if ((mask & (1u << i)) != 0)
            members.push_back(i);
    }

    return members;
}

static void button_door() {
    const std::array<std::size_t, 3> all{0, 1, 2};
    std::array<std::size_t, 3> order = all;

    do {
        FiniteSet door{3};
        check(door.contains_all(all) == Observation::Pending);

        for (std::size_t i = 0; i < order.size(); ++i) {
            FiniteSet station{3};
            check(station.include(order[i]) == Change::Changed);
            check(station.include(order[i]) == Change::Unchanged);

            check(door.merge(station) == Change::Changed);
            check(door.merge(station) == Change::Unchanged);
            check(door.contains_all(all) == (i == 2 ? Observation::Established : Observation::Pending));
        }

        // Simulate a state checkpoint followed by duplicate modification replay.
        auto restored = door;
        for (std::size_t member : order)
            check(restored.include(member) == Change::Unchanged);

        check(restored.contains_all(all) == Observation::Established);
    } while (std::next_permutation(order.begin(), order.end()));
}

static void lattice_laws() {
    // Exhaust the complete three-member lattice, including every threshold.
    for (unsigned a = 0; a < 8; ++a) {
        FiniteSet left{3};
        left._bits[0] = static_cast<std::uint8_t>(a);

        auto same = left;
        check(same.merge(left) == Change::Unchanged);

        for (unsigned b = 0; b < 8; ++b) {
            FiniteSet right{3};
            right._bits[0] = static_cast<std::uint8_t>(b);

            auto ab = left;
            auto ba = right;
            ab.merge(right);
            ba.merge(left);
            check(ab._bits == ba._bits);
            check(ab._bits[0] == (a | b));

            for (unsigned q = 0; q < 8; ++q) {
                const auto threshold = members_of(q);
                if (left.contains_all(threshold) == Observation::Established)
                    check(ab.contains_all(threshold) == Observation::Established);
            }

            for (unsigned c = 0; c < 8; ++c) {
                FiniteSet third{3};
                third._bits[0] = static_cast<std::uint8_t>(c);

                auto ab_c = ab;
                ab_c.merge(third);

                auto bc = right;
                bc.merge(third);
                auto a_bc = left;
                a_bc.merge(bc);

                check(ab_c._bits == a_bc._bits);
            }
        }
    }
}

static void boundaries() {
    FiniteSet state{65};
    const std::array<std::size_t, 4> members{0, 7, 8, 64};
    for (auto member : members)
        check(state.include(member) == Change::Changed);

    check(state.contains_all(members) == Observation::Established);

    const auto before = state._bits;
    check(state.include(65) == Change::Invalid);
    check(state.include(std::numeric_limits<std::size_t>::max()) == Change::Invalid);
    check(state._bits == before);

    FiniteSet malformed{65};
    malformed._bits[1] = 0xFF;
    malformed._bits.back() = 2; // Padding is not part of the universe.
    check(state.merge(malformed) == Change::Invalid);
    check(state._bits == before); // No valid prefix was applied either.

    const std::array<std::size_t, 1> outside{65};
    check(state.contains_all(outside) == Observation::Invalid);

    const std::array<std::size_t, 2> partly_outside{0, 65};
    check(state.contains_all(partly_outside) == Observation::Invalid);

    check(FiniteSet{65}.contains_all({}) == Observation::Established);

    const std::array<std::size_t, 2> repeated{64, 64};
    check(state.contains_all(repeated) == Observation::Established);

    FiniteSet aligned{8};
    check(aligned.include(7) == Change::Changed);

    FiniteSet full{8};
    full._bits[0] = 0xFF;
    check(aligned.merge(full) == Change::Changed);
    check(aligned._bits[0] == 0xFF);

    FiniteSet single{1};
    check(single.include(0) == Change::Changed);
    check(single.include(1) == Change::Invalid);
}

static void runtime_sizes() {
    for (std::size_t count : {1u, 3u, 8u, 9u, 65u, 257u}) {
        FiniteSet state{count};
        const auto* storage = state._bits.data();

        const std::array<std::size_t, 1> last{count - 1};
        check(state.contains_all(last) == Observation::Pending);
        check(state.include(count - 1) == Change::Changed);
        check(state.contains_all(last) == Observation::Established);

        FiniteSet other{count};
        other.include(0);
        state.merge(other);
        check(state._bits.data() == storage);

        const auto before = state._bits;
        check(state.merge(FiniteSet{count + 1}) == Change::Invalid);

        const std::array<std::size_t, 1> outside{count};
        check(state.contains_all(outside) == Observation::Invalid);
        check(state._bits == before);

        other._bits.clear();
        check(state.merge(other) == Change::Invalid);

        other._bits.resize(state._bits.size() + 1);
        check(state.merge(other) == Change::Invalid);
        check(state._bits == before);
    }

    // Same byte length still does not mean the same universe.
    FiniteSet three{3};
    check(three.merge(FiniteSet{4}) == Change::Invalid);

    FiniteSet zero{0};
    check(zero.include(0) == Change::Invalid);
    check(zero.contains_all({}) == Observation::Invalid);
}

int main() {
    runtime_sizes();
    button_door();
    lattice_laws();
    boundaries();
    std::cout << "finite-set tests passed\n";
}
