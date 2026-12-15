#!/usr/bin/env python3
"""Summarise the factorial experiment using paired seeds. Python 3 standard library."""
import argparse
import csv
import gzip
import json
from collections import Counter, defaultdict
from pathlib import Path
from random import Random
from statistics import median


def rows(directory, name):
    p = directory / name
    if p.exists():
        fp = p.open()
    else:
        fp = gzip.open(str(p)+'.gz', 'rt')
    with fp:
        return list(csv.DictReader(fp))


def quantile(data, q):
    xs = sorted(data)
    if not xs: return None
    t = q*(len(xs)-1)
    lo = int(t)
    return xs[lo] + (xs[min(len(xs)-1, lo+1)]-xs[lo])*(t-lo)


def table(path, data):
    fields = dict.fromkeys(k for row in data for k in row)
    with path.open('w') as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(data)


def run(directory):
    status = json.loads((directory / 'status.json').read_text())
    args = dict(zip(status['arguments'][::2],status['arguments'][1::2]))
    policy = args['--management']
    out = {'load':args.get('--load','ordinary'), 'devices':int(args['--devices']), 'management':policy, 'seed':status['seed'], 'status':status['status']}
    if status['status'] != 'ok': return out, None
    events = rows(directory, 'traffic_events.csv')
    operations = rows(directory, 'traffic_operations.csv')
    counters = rows(directory, 'counters.csv')
    ev = defaultdict(list)
    for r in events:
        ev[r['event']].append((int(r['time_ms']), int(r['device']), int(r['value'])))
    for name in ('pause', 'resume'):
        command = [r for r in operations if r['kind'] == name]
        delivered = [int(r['received_ms'])-int(r['issued_ms']) for r in command if r['received_ms']]
        out[name+'_eligible'] = len(command)
        out[name+'_observed'] = len(delivered)
        out[name+'_within_1s'] = sum(t <= 1000 for t in delivered)
        out[name+'_all_ms'] = max(delivered) if delivered and len(delivered) == len(command) else None
    out['download_installed'] = int(bool(ev['package_complete']))
    out['total_package_bytes'] = ev['package_begin'][0][2]
    out['arrival_to_install_ms'] = (ev['package_complete'][0][0] - ev['package_begin'][0][0]) if ev['package_complete'] else None
    out['prefix_bytes_at_end'] = ev['package_progress'][-1][2] if ev['package_progress'] else 0
    if not ev['treatment_started']: return out, None
    time, _, prefix = ev['treatment_started'][0]
    end = ev['window_end'][0][0]
    out.update(switch_ms=time, prefix_bytes=prefix,
               remaining_transfer_ms=ev['package_complete'][0][0]-time if ev['package_complete'] else None)
    selected = [r for r in operations if r['kind'] == 'claim' and int(r['issued_ms']) >= time]
    out['offered_claims'] = len(selected)
    admitted = [r for r in selected if r['outcome'] != 'refused']
    for field in ('received_ms','ack_ms'):
        lat = [int(r[field])-int(r['issued_ms']) for r in admitted if r[field]]
        out[field.replace('_ms','_claims')] = len(lat)
        out['claim_'+field+'_p50'] = quantile(lat, .5)
        out['claim_'+field+'_p95'] = quantile(lat, .95)
    early = [r for r in admitted if time <= int(r['issued_ms']) < time+200 and r.get('stimulus')=='pulse']
    out['pre_pause_pulse_claims'] = len(early)
    early_acks = [int(r['ack_ms'])-int(r['issued_ms']) for r in early if r['ack_ms']]
    out['pre_pause_pulse_acknowledged'] = len(early_acks)
    out['pulse_ack_p95_ms'] = quantile(early_acks,.95)
    out['forward_credit_deferrals'] = ev['post_forward_credit_deferrals'][0][2] if ev['post_forward_credit_deferrals'] else None
    out['bytes_assembled_at_pause'] = ev['prefix_at_pause'][0][2] if ev['prefix_at_pause'] else None
    paused = {j:t for t,j,_ in ev['pause_received']}
    resumed = {j:t for t,j,_ in ev['resume_received']}
    durations = [resumed[j]-t for j,t in paused.items() if j in resumed]
    out['shortest_observed_stop_ms'] = min(durations) if durations else None
    out['longest_observed_stop_ms'] = max(durations) if durations else None
    refused = [r for r in selected if r['outcome']=='refused']
    out['refused_during_observed_pause'] = sum(paused.get(int(r['device']), float('inf')) <= int(r['issued_ms']) < resumed.get(int(r['device']), float('inf')) for r in refused)
    out['refused_outside_observed_pause'] = len(refused)-out['refused_during_observed_pause']
    out['admitted_claims'] = len(admitted)
    out['accepted_unfinished_claims'] = sum(r['outcome'] != 'complete' for r in admitted)
    fields = ['offered_frames','local','forwarded','dropped_expiry','dropped_pool','dropped_egress','dropped_radio','evicted','offered_us']
    totals = Counter()
    if not any(r['phase']=='treatment_start' for r in counters):
        return out, None  # The first feasibility pilot did not record this boundary.
    for r in counters:
        sign = -1 if r['phase'] == 'treatment_start' else 1 if int(r['time_ms']) == end else 0
        for key in fields: totals[key] += sign * float(r[key])
    for key in fields[:-1]: out['after_'+key] = int(totals[key])
    out['post_air_pct'] = 100 * totals['offered_us'] / (1000*(end-time))
    boundary = int(rows(directory, 'window.csv')[0]['sim_origin_ms'])
    if ev['pause_issued']:
        issued, _, seq = ev['pause_issued'][0]
        messages = [r for r in rows(directory, 'radio_messages.csv') if r['origin']=='0' and r['tag']=='82' and r['kind']=='1' and r['register_seq']==str(seq) and float(r['t_ms']) >= boundary+issued]
        if messages:
            first = min(messages, key=lambda r:float(r['t_ms']))
            at = float(first['t_ms'])
            out['pause_issue_to_radio_submit_ms'] = at-(boundary+issued)
            arrivals = [float(r['t_ms']) for r in rows(directory, 'radio_deliveries.csv') if all(r[k]==first[k] for k in ('origin','boot','sequence')) and r['node']!='0']
            out['pause_first_packet_recipient_count'] = len(arrivals)
            out['pause_submit_to_first_receiver_ms'] = min(arrivals)-at if arrivals else None
    inside = [r for r in rows(directory, 'radio_bins.csv') if boundary <= int(r['t_ms']) and int(r['t_ms'])+1000 <= boundary+end]
    all_air = Counter()
    for r in inside: all_air[int(r['t_ms'])] += float(r['offered_us'])/10000
    out['whole_window_peak_air_pct'] = max(all_air.values()) if all_air else None
    bins = [r for r in inside if int(r['t_ms']) >= boundary+time]
    if bins:
        full = Counter()
        for r in bins: full[int(r['t_ms'])] += float(r['offered_us'])/10000
        out['peak_fullsec_air_pct'] = max(full.values())
        out['fullsec_exposures'] = len(full)
        observed = [r for r in bins if all(r.get(k, '') != '' for k in ('tx_us','rx_us','cca_us'))]
        if observed:
            out['fullsec_sensed_busy_pct'] = sum(sum(float(r[k]) for k in ('tx_us','rx_us','cca_us')) for r in observed)/(10000*len(observed))
        for k in ('mac_drop','mac_expired','mac_queue_peak'):
            levels = [int(r[k]) for r in bins if r.get(k,'') != '']
            if levels: out[k] = max(levels) if k == 'mac_queue_peak' else sum(levels)
    snapshots = [r for r in counters if int(r['time_ms']) >= time]
    for k in ('queued_mesh','queued_mesh_bytes','queued_radio'):
        vals = [int(r[k]) for r in snapshots if r.get(k,'') != '']
        if vals: out['largest_sampled_'+k] = max(vals)
    # Before treatment the states and workloads must be byte-for-byte identical across all policies of a seed.
    baseline = tuple((name, tuple(ev[name])) for name in ('treatment_started','pending_game_pieces','pending_rx_frames','pending_mesh_frames'))
    return out, baseline


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('raw', type=Path)
    p.add_argument('out', type=Path)
    a = p.parse_args()
    a.out.mkdir(exist_ok=True, parents=True)
    data, initial = [], defaultdict(set)
    for status in sorted(a.raw.glob('traffic-*/*/status.json')):
        record, baseline = run(status.parent)
        data.append(record)
        initial[record['load'],record['seed']].add(baseline)
    if not data: raise SystemExit('No traffic trials found')
    table(a.out / 'traffic_per_run.csv', data)
    mismatch = [seed for seed, states in initial.items() if len(states)>1]
    if mismatch: raise ValueError(f'Pre-intervention state differs for seeds {mismatch}')
    rng = Random(20261215)
    paired = []
    for load in sorted({r['load'] for r in data}):
        group = [r for r in data if r['load']==load]
        baseline = {r['seed']:r for r in group if r['management']=='current'}
        for policy in ('no_forward','no_app','neither'):
            for metric in ('pause_all_ms','pause_issue_to_radio_submit_ms','pause_submit_to_first_receiver_ms','resume_all_ms','arrival_to_install_ms','remaining_transfer_ms','claim_ack_ms_p95','pulse_ack_p95_ms','forward_credit_deferrals','accepted_unfinished_claims','post_air_pct','whole_window_peak_air_pct','peak_fullsec_air_pct','fullsec_sensed_busy_pct','mac_queue_peak','mac_expired','after_forwarded','after_dropped_radio','after_dropped_pool','after_dropped_expiry'):
                pairs = [(r[metric], baseline[r['seed']][metric]) for r in group if r['management']==policy and r.get(metric) is not None and baseline.get(r['seed'],{}).get(metric) is not None]
                if not pairs: continue
                delta = [v-b for v,b in pairs]
                samples = [median(rng.choices(delta,k=len(delta))) for _ in range(5000)]
                paired.append(dict(load=load,management=policy,metric=metric,paired_seeds=len(delta),baseline_median=median([b for _,b in pairs]),treatment_median=median([v for v,_ in pairs]),paired_diff_median=median(delta),diff_ci_low=quantile(samples,.025),diff_ci_high=quantile(samples,.975)))
    table(a.out / 'traffic_paired.csv', paired)


if __name__ == '__main__':
    main()
