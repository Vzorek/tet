#!/usr/bin/env python3
"""Audit per-class service and PHY/queue exposures after the transfer intervention."""
import argparse
import csv
import gzip
import json
import math
from collections import Counter, defaultdict
from pathlib import Path
from statistics import median


def rows(path, name):
    p = path / (name + '.csv')
    f = p.open() if p.exists() else gzip.open(str(p) + '.gz', 'rt')
    with f:
        yield from csv.DictReader(f)


def analyze(path):
    status = json.loads((path / 'status.json').read_text())
    result = dict(case=status['case'], seed=status['seed'], status=status['status'])
    if status['status'] != 'ok':
        return result
    events = defaultdict(list)
    for r in rows(path, 'traffic_events'):
        events[r['event']].append((int(r['time_ms']),int(r['value'])))
    if not events['treatment_started']:
        return dict(result, status='treatment_not_reached')
    start = events['treatment_started'][0][0]
    end = events['window_end'][0][0]
    origin = events['window_start_sim_ms'][0][1]
    complete = events['package_complete']
    package_finish = complete[0][0] if complete else end
    # The observer sums received bytes over all chunks, including out-of-order chunks.
    progression = [t for t, _ in events['package_progress'] if t > start]
    times = [start, *progression, package_finish]
    result.update(package_completed=int(bool(complete)),
                  largest_no_new_package_bytes_ms=max(b-a for a,b in zip(times,times[1:])),
                  assembly_changes_after_treatment=len(progression))
    operations = [r for r in rows(path, 'traffic_operations') if r['issued_ms'] and int(r['issued_ms']) >= start]
    for kind in ('claim', 'pause', 'resume'):
        active = [r for r in operations if r['kind'] == kind and r['outcome'] != 'refused']
        result[kind+'_accepted'] = len(active)
        result[kind+'_still_pending'] = sum(r['outcome'] != 'complete' for r in active)
        result[kind+'_refused'] = sum(r['kind']==kind and r['outcome']=='refused' for r in operations)
    # Exact per-tag application submissions are sampled at the intervention and end.
    generated = defaultdict(Counter)
    for r in rows(path, 'traffic_classes'):
        t = int(r['time_ms'])
        if t in (start, end):
            generated[t][int(r['tag'])] += int(r['generated'])
    start_rel, end_rel = start, end
    origin, end = origin + start, origin + end
    cells = Counter()
    busy = []
    offered = Counter()
    device_count = Counter()
    for r in rows(path, 'radio_bins'):
        t = int(r['t_ms'])
        if t < origin or t + 1000 > end:
            continue
        for k in ('original','forwarded','mac_drop','mac_expired','phy_tx','radio_rx','radio_missed'):
            cells[k] += int(r[k])
        q = int(r['mac_queue_peak'])
        cells['peak_mac_queue_frames'] = max(cells['peak_mac_queue_frames'],q)
        occupied = sum(float(r[k]) for k in ('tx_us','rx_us','cca_us')) / 1e4
        if not 0 <= occupied <= 100.0000001:
            raise ValueError(f'busy intervals overlap in {path} node {r["node"]} t={t}')
        busy.append(occupied)
        offered[t] += int(r['offered_us'])
        device_count[t] += 1
    if not busy or len(set(device_count.values())) != 1:
        raise ValueError(f'incomplete node-by-time bin grid in {path}')
    result.update(cells)
    result.update(complete_seconds=len(offered), local_busy_device_time_mean_pct=sum(busy)/len(busy),
                  max_local_busy_pct=max(busy), peak_offered_pct=max(offered.values())/1e4,
                  mean_offered_pct=sum(offered.values())/len(offered)/1e4)
    tags = defaultdict(Counter)
    partial = defaultdict(int)
    for r in rows(path, 'radio_classes'):
        t = int(r['t_ms'])
        tag = int(r['tag'])
        if t < origin or t + 1000 > end:
            if t < end and t + 1000 > origin:
                partial[tag] += int(r['original'])
            continue
        for k in ('original','forwarded','offered_us'):
            tags[tag][k] += int(r[k])
    for k in ('original','forwarded','offered_us'):
        expected = sum(offered.values()) if k == 'offered_us' else cells[k]
        if sum(v[k] for v in tags.values()) != expected:
            raise ValueError(f'class/bin totals disagree: {path} {k}')
    for tag, name in [(ord('K'),'package_chunk'),(ord('W'),'package_want'),(ord('R'),'register'),(193,'uplink'),(194,'ack')]:
        result[name+'_radio_originals_lower'] = tags[tag]['original']
        result[name+'_radio_originals_upper'] = tags[tag]['original'] + partial[tag]
        if start_rel in generated and end_rel in generated:
            result[name+'_application_submits'] = generated[end_rel][tag] - generated[start_rel][tag]
    return result


def wilson(hits, n):
    z = 1.959963984540054
    center = (hits/n + z*z/(2*n))/(1+z*z/n)
    width = z*math.sqrt(hits/n*(1-hits/n)/n + z*z/(4*n*n))/(1+z*z/n)
    return max(0,center-width), min(1,center+width)


def summarize(data, path):
    columns = ('case','scheduled_runs','analyzable_runs','metric','estimate','low','high','interval')
    with path.open('w',newline='') as f:
        writer=csv.writer(f)
        writer.writerow(columns)
        for case in sorted({r['case'] for r in data}):
            scheduled = [r for r in data if r['case']==case]
            runs = [r for r in scheduled if r['status']=='ok']
            if not runs:
                writer.writerow((case,len(scheduled),0,'no_observations','','','',''))
                continue
            prefix=(case,len(scheduled),len(runs))
            for k, pred in [('any_unfinished_admitted_operation',lambda r: any(r[t+'_still_pending'] for t in ('claim','pause','resume'))),
                            ('package_incomplete',lambda r: not r['package_completed'])]:
                hits=sum(bool(pred(r)) for r in runs)
                lo,hi=wilson(hits,len(runs))
                writer.writerow((*prefix,k,hits/len(runs),lo,hi,'95% Wilson interval over independent runs'))
            for k in ('largest_no_new_package_bytes_ms','peak_mac_queue_frames','mac_drop','mac_expired',
                      'local_busy_device_time_mean_pct','max_local_busy_pct','peak_offered_pct','mean_offered_pct',
                      'claim_accepted','claim_still_pending','claim_refused','package_chunk_application_submits',
                      'register_application_submits','uplink_application_submits','ack_application_submits'):
                if all(k in r for r in runs):
                    values = [r[k] for r in runs]
                    writer.writerow((*prefix,k,median(values),min(values),max(values),'median and observed range across independent runs'))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('raw',type=Path)
    ap.add_argument('out',type=Path)
    args = ap.parse_args()
    data = [analyze(status.parent) for status in sorted(args.raw.glob('traffic-*/*/status.json'))]
    if not data:
        raise SystemExit('No traffic trials in the given raw directory')
    args.out.parent.mkdir(parents=True,exist_ok=True)
    with args.out.open('w',newline='') as f:
        writer=csv.DictWriter(f, fieldnames=dict.fromkeys(k for r in data for k in r))
        writer.writeheader(); writer.writerows(data)
    summarize(data, args.out.with_name(args.out.stem + "_summary.csv"))


if __name__ == '__main__':
    main()
