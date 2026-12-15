#!/usr/bin/env python3
"""Independent cross-check of one raw measurement campaign. All input is read-only."""
import argparse
import csv
import hashlib
import json
from collections import Counter, defaultdict
from pathlib import Path


def rows(folder, name):
    with (folder / name).open(newline='') as source:
        yield from csv.DictReader(source)


def demand(condition, message):
    if not condition:
        raise ValueError(message)


def verify_run(folder, allow_legacy):
    cfg = {r['key']: r['value'] for r in rows(folder, 'config.csv')}
    exp = cfg['scenario']
    n = int(cfg['devices'])
    window = next(rows(folder, 'window.csv'))
    origin, finish = int(window['sim_origin_ms']), int(window['sim_end_ms'])
    demand(origin % 1000 == finish % 1000 == 0 and finish > origin, 'expected full-second exposure')
    admission = list(rows(folder, 'acquisition.csv'))
    demand(len(admission) == n, 'incomplete acquisition record')
    for r in admission:
        if int(r['scheduled_arrival_later']):
            continue
        demand(r['active'] == r['loaded'] == '1' and float(r['team_points']) >= 10, 'invalid initial state')
        if r['node'] != '0' and (not allow_legacy or 'self_admitted' in r):
            demand(r['root_admitted'] == r['self_admitted'] == '1', 'incomplete initial admission')

    # Two independent observation points must record the same raw broadcast attempts.
    baseline, last = {}, {}
    for r in rows(folder, 'counters.csv'):
        i = int(r['node'])
        point = int(r['time_ms'])
        if point == 0:
            baseline[i] = r
        last[i] = r
    demand(set(baseline) == set(last) == set(range(n)), 'incomplete baseline')
    demand(all(int(r['time_ms']) == finish-origin for r in last.values()), 'counters stop before the end')
    sums = defaultdict(Counter)
    samples = Counter()
    seen_bins = set()
    for r in rows(folder, 'radio_bins.csv'):
        t, i = int(r['t_ms']), int(r['node'])
        if not origin <= t < finish:
            continue
        demand(i in last and (t, i) not in seen_bins, 'invalid or repeated radio bin')
        seen_bins.add((t, i))
        samples[i] += 1
        for key in ('original','forwarded','offered_us','phy_tx','radio_rx','radio_missed'):
            sums[i][key] += int(r[key])
        busy_us = sum(float(r[key]) for key in ('tx_us','rx_us','cca_us'))
        demand(0 <= busy_us <= 1_000_001, f'local busy time outside exposure: node {i} at {t}')
    for i in last:
        demand(samples[i] * 1000 == finish-origin, f'missing radio exposure for node {i}')
        for k, raw in [('local','original'),('forwarded','forwarded'),('offered_us','offered_us')]:
            delta = int(float(last[i][k])) - int(float(baseline[i][k]))
            demand(sums[i][raw] == delta, f'raw vs runtime {k} differ on node {i}: {sums[i][raw]} vs {delta}')
    # A boundary can fall between PHY TX and frame outcome. Each radio has at most
    # one ongoing transmission at a boundary, so at most N(N-1) net peer outcomes
    # can be shifted in either direction, irrespective of total traffic volume.
    all_nodes = sum(sums.values(), Counter())
    edge = all_nodes['radio_rx']+all_nodes['radio_missed']-all_nodes['phy_tx']*(n-1)
    demand(abs(edge) <= n*(n-1), f'peer frame outcomes fail accounting by {edge}')

    # Hash only exogenous inputs. Acknowledgements, game-level sequence numbers and
    # delivery times depend on the protocol and must be allowed to differ by arm.
    workload = hashlib.sha256()
    if exp == 'ttl':
        for r in rows(folder, 'operations.csv'):
            attempt = [r[k] for k in ('id','kind','phase','source','target','issued_ms','distance_m','deadline_ms')]
            workload.update(json.dumps(attempt).encode() + b'\n')
            if r['observed_ms']:
                done = int(r['observed_ms'])
                demand(int(r['accepted']) and int(r['issued_ms'])<=done<=int(r['deadline_ms']), 'operation timestamp outside follow-up')
        with (folder/'locations.csv').open('rb') as mobility:
            workload.update(hashlib.file_digest(mobility,'sha256').digest())
    elif exp == 'traffic':
        for r in rows(folder, 'traffic_operations.csv'):
            attempt = [r[k] for k in ('op_id','kind','device','issued_ms')]
            workload.update(json.dumps(attempt).encode() + b'\n')
    group = (exp,cfg['load'],cfg['layout'],n,cfg['duration_s'],cfg['seed'])
    arm = cfg['management'] if exp == 'traffic' else cfg['policy']
    return group,arm,workload.hexdigest(),edge


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('campaign', type=Path)
    parser.add_argument('--allow-legacy-pilot', action='store_true',help='allow pre-audit pilots without local admission flags')
    args = parser.parse_args()
    paired = defaultdict(dict)
    inspected, failed_runs, errors = 0, [], []
    boundary = 0
    for status in sorted(args.campaign.rglob('status.json')):
        meta = json.loads(status.read_text())
        folder = status.parent
        label = str(folder.relative_to(args.campaign))
        if meta['status'] != 'ok':
            failed_runs.append(label)
            continue
        try:
            group,arm,h,edge = verify_run(folder,args.allow_legacy_pilot)
            inspected += 1
            boundary = max(boundary,abs(edge))
            if group[0] in ('ttl','traffic'):
                demand(arm not in paired[group],f'duplicate treatment {arm} for {group}')
                paired[group][arm] = h
        except (ValueError, KeyError, OSError, StopIteration) as error:
            errors.append(f'{label}: {error}')
    incomplete = {}
    for group,arms in sorted(paired.items()):
        expected = {'adaptive','3','6','10','16'} if group[0]=='ttl' else {'current','no_forward','no_app','neither'}
        if set(arms) != expected:
            incomplete[str(group)] = sorted(expected-set(arms))
        if len(set(arms.values())) > 1:
            errors.append(f'paired input schedules differ for {group}: {arms}')
    print(json.dumps(dict(checked_successful_runs=inspected,failed_simulations=failed_runs,
                          max_absolute_peer_outcomes_shifted_at_window_boundaries=boundary,
                          paired_seed_groups=len(paired),missing_arms=incomplete,errors=errors),indent=2))
    if errors or not inspected:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
