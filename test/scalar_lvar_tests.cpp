#include "bricks/tet/lvar/flag.hpp"
#include "bricks/tet/lvar/maximum.hpp"
#include "bricks/tet/lvar/gcounter.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <source_location>

using namespace bricks::tet::lvar;

static void check(bool ok, std::source_location at = std::source_location::current()) {
    if (!ok) {
        std::cerr << at.file_name() << ':' << at.line() << ": check failed\n";
        std::abort();
    }
}

static void flags() {
    Flag alarm;
    check(alarm.raised() == Observation::Pending);
    check(alarm.raise() == Change::Changed);
    check(alarm.raise() == Change::Unchanged);
    check(alarm.merge(Flag{}) == Change::Unchanged);
    check(alarm.raised() == Observation::Established);
    Flag other;
    check(other.merge(alarm) == Change::Changed);
    check(other.raised() == Observation::Established);
}

static void maxima() {
    Maximum phase{-2, 4};
    check(phase.at_least(-2) == Observation::Established);
    check(phase.at_least(3) == Observation::Pending);
    check(phase.advance_to(3) == Change::Changed);
    check(phase.advance_to(1) == Change::Unchanged);
    check(phase.advance_to(3) == Change::Unchanged);
    check(phase.advance_to(5) == Change::Invalid);
    check(phase.advance_to(-3) == Change::Invalid);
    check(phase.at_least(3) == Observation::Established);
    check(phase.at_least(5) == Observation::Invalid);
    check(phase.merge(Maximum{0, 4}) == Change::Invalid);
    check(phase.merge(Maximum{-2, 4}) == Change::Unchanged);
    Maximum invalid{4, 0};
    check(invalid.advance_to(4) == Change::Invalid);
    check(phase.merge(invalid) == Change::Invalid);
    check(phase.at_least(3) == Observation::Established);
    Maximum full_range{std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max()};
    check(full_range.advance_to(std::numeric_limits<std::int64_t>::max()) == Change::Changed);
}

static void counters() {
    GCounter a{10}, b{10};
    auto first = a.prepare_add(0, 2);
    check(first.has_value());
    check(a.at_least(1) == Observation::Pending); // Preparing is not committing.
    check(a.apply(*first) == Change::Changed);
    check(a.apply(*first) == Change::Unchanged);
    check(b.apply({.writer = 1, .total = 3}) == Change::Changed);
    check(a.at_least(5) == Observation::Pending);
    check(a.merge(b) == Change::Changed);
    check(a.at_least(5) == Observation::Established);
    check(a.at_least(6) == Observation::Pending);
    check(a.apply({.writer = 1, .total = 1}) == Change::Unchanged); // Out-of-order cumulative total.
    check(a.merge(b) == Change::Unchanged);
    check(!a.prepare_add(0, 9));
    check(a.apply({.writer = 0, .total = 11}) == Change::Invalid);
    check(a.at_least(0) == Observation::Established);
    check(a.at_least(31) == Observation::Pending);
    check(a.merge(GCounter{9}) == Change::Invalid);
    GCounter invalid{10};
    invalid._totals = {{.writer = 0, .total = 10}, {.writer = 1, .total = 10}, {.writer = 2, .total = 11}};
    check(a.merge(invalid) == Change::Invalid);
    check(a.at_least(6) == Observation::Pending); // No partial merge of valid prefix.
    invalid._totals = {{.writer = 1, .total = 2}, {.writer = 1, .total = 3}};
    check(a.merge(invalid) == Change::Invalid); // Duplicate writer identities.
    invalid._totals = {{.writer = 2, .total = 2}, {.writer = 1, .total = 3}};
    check(a.merge(invalid) == Change::Invalid); // Noncanonical order.
    invalid._totals.clear();
    check(a.merge(invalid) == Change::Unchanged);

    const auto* storage = a._totals.data();
    const auto next = a.prepare_add(0, 1);
    check(next.has_value() && next->total == 3);
    check(a.apply(*next) == Change::Changed);
    check(a.at_least(6) == Observation::Established);
    check(a.apply(*first) == Change::Unchanged);
    const auto zero = a.prepare_add(0, 0);
    check(zero.has_value());
    check(a.apply(*zero) == Change::Unchanged);
    check(a.merge(b) == Change::Unchanged);
    check(a._totals.data() == storage);

    const auto max = std::numeric_limits<std::uint64_t>::max();
    GCounter big{max};
    check(big.apply({.writer = 0, .total = max}) == Change::Changed);
    check(!big.prepare_add(0, 1));
    check(big.at_least(max) == Observation::Established);
    check(big.apply({.writer = max, .total = max}) == Change::Changed);
    check(big.at_least(max) == Observation::Established); // Mathematical sum exceeds uint64_t.
    GCounter many{2};
    check(many._totals.empty());
    for (std::uint64_t i = 0; i < 65; ++i)
        check(many.apply({.writer = 100000 + i * 1000, .total = 2}) == Change::Changed);

    check(many._totals.size() == 65);
    check(many.at_least(130) == Observation::Established);
    check(many.at_least(131) == Observation::Pending);
    check(many.apply({.writer = 7, .total = 0}) == Change::Unchanged); // Zero needs no writer entry.
    check(many._totals.size() == 65);

    GCounter north{10}, south{10};
    north.apply({.writer = 900000, .total = 2});
    south.apply({.writer = 42, .total = 3});
    auto ns = north;
    auto sn = south;
    check(ns.merge(south) == Change::Changed);
    check(sn.merge(north) == Change::Changed);
    check(ns._totals == sn._totals);
    check(ns.at_least(5) == Observation::Established);
    auto discovered = ns.prepare_add(123456, 1);
    check(discovered.has_value());
    check(ns.apply(*discovered) == Change::Changed);
    check(ns.at_least(6) == Observation::Established);
    check(ns.merge(sn) == Change::Unchanged);
}

static void join_laws() {
    for (std::uint64_t a = 0; a < 3; ++a)
        for (std::uint64_t b = 0; b < 3; ++b)
            for (std::uint64_t c = 0; c < 3; ++c) {
                GCounter x{2}, y{2}, z{2};
                x.apply({.writer = 0, .total = a});
                y.apply({.writer = 0, .total = b});
                z.apply({.writer = 1, .total = c});
                auto xy = x;
                xy.merge(y);
                auto yx = y;
                yx.merge(x);
                check(xy._totals == yx._totals);
                auto xyz = xy;
                xyz.merge(z);
                auto yz = y;
                yz.merge(z);
                auto x_yz = x;
                x_yz.merge(yz);
                check(xyz._totals == x_yz._totals);
                check(xyz.merge(xyz) == Change::Unchanged);
                for (std::uint64_t q = 0; q <= 4; ++q)
                    if (x.at_least(q) == Observation::Established)
                        check(xyz.at_least(q) == Observation::Established);

                Maximum m{0, 2}, n{0, 2}, p{0, 2};
                m.advance_to(a);
                n.advance_to(b);
                p.advance_to(c);
                auto mn = m;
                mn.merge(n);
                auto nm = n;
                nm.merge(m);
                check(mn._value == nm._value);
                auto mn_p = mn;
                mn_p.merge(p);
                auto np = n;
                np.merge(p);
                auto m_np = m;
                m_np.merge(np);
                check(mn_p._value == m_np._value);
                check(mn_p.merge(mn_p) == Change::Unchanged);
                for (int q = 0; q <= 2; ++q)
                    if (m.at_least(q) == Observation::Established)
                        check(mn_p.at_least(q) == Observation::Established);
            }
}

int main() {
    flags();
    maxima();
    counters();
    join_laws();
    std::cout << "flag, maximum and counter tests passed\n";
}
