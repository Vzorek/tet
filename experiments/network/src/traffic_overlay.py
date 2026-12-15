#!/usr/bin/env python3
"""Generate private experimental headers from the exact selected source trees."""
from pathlib import Path
import sys


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f'Unexpected source revision. Expected one occurrence of {old!r}')
    return source.replace(old, new)


def overlay(root, destination, name, changes):
    source = (root / name).read_text()
    for old, new in changes:
        source = replace_once(source, old, new)
    target = destination / name
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.exists() or target.read_text() != source:
        target.write_text(source)


def generate(tet, bricks, dest):
    setting = '    inline static bool evaluation_unlimited = false;\n'
    overlay(tet / 'include', dest, 'bricks/tet/airtime.hpp', [
        ('    /// Fixed priorities, highest first,', setting + '    /// Fixed priorities, highest first,'),
        ('while (m_credit_ms >= static_cast<std::int64_t>(period_ms()))',
         'while (evaluation_unlimited || m_credit_ms >= static_cast<std::int64_t>(period_ms()))'),
        ('            m_credit_ms -= static_cast<std::int64_t>(cost_ms);',
         '            if (!evaluation_unlimited)\n                m_credit_ms -= static_cast<std::int64_t>(cost_ms);'),
    ])
    overlay(bricks / 'disnet/include', dest, 'bricks/disnet/mesh.hpp', [
        ('    struct Config {', setting + '''    std::size_t evaluation_pending() const { return m_packets.size() - free_slots(); }
    std::size_t evaluation_pending_bytes() const { return m_used; }
    std::uint64_t evaluation_forward_deferrals = 0;
    struct Config {'''),
        ('&& radio && port.credit < selected->size * 1000',
         '&& radio && !evaluation_unlimited && port.credit < selected->size * 1000'),
        ('port.credit < selected->size * 1000)\n                selected = choose(index, false);',
         'port.credit < selected->size * 1000) {\n                ++evaluation_forward_deferrals;\n                selected = choose(index, false);\n            }'),
        ('if (radio && !p.local)\n', 'if (radio && !p.local && !evaluation_unlimited)\n'),
    ])
    overlay(bricks / 'disnet/include', dest, 'bricks/disnet/radio_link.hpp', [
        ('    std::uint64_t overflow() const {', '\n'.join([
            '    std::size_t evaluation_pending() const {',
            '        std::lock_guard lock(m_queue->mutex);',
            '        return m_queue->packets.size();', '    }',
            '    std::uint64_t overflow() const {'])),
    ])
    # Observe the bytes accepted by the receiver, after duplicates and malformed pieces are rejected.
    overlay(tet / 'include', dest, 'bricks/tet/replicator.hpp', [
        ('    /// An object this device needs:', '''    std::size_t evaluation_pending_pieces(std::uint64_t id) const {
        return std::count_if(m_pending.begin(), m_pending.end(),
                             [id](const auto& pending) { return pending.id == id; });
    }

    std::size_t evaluation_assembled_bytes(std::uint64_t id) const {
        const auto pos = m_assemblies.find(id);
        if (pos == m_assemblies.end()) return 0;
        const auto& a = pos->second;
        std::size_t received = 0;
        for (std::size_t i = 0; i < a.missing.size(); ++i)
            if (!a.missing[i]) received += std::min(chunk_size(), a.size - i * chunk_size());
        return received;
    }

    /// An object this device needs:'''),
    ])


if __name__ == '__main__':
    generate(*(Path(arg).resolve() for arg in sys.argv[1:]))
