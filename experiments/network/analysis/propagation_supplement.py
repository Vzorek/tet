#!/usr/bin/env python3
"""Verify paired inputs and stratify the two propagation studies by site and traversal."""
import argparse
import csv
import hashlib
import itertools
import json
import math
from collections import defaultdict
from pathlib import Path
import numpy as np
from scipy.stats import t as student
from radio import initial_packets

def read(path):
    with path.open(newline='') as f:
        return list(csv.DictReader(f))

def write(path, rows):
    if not rows:
        return
    with path.open('w',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)

def intervals(values):
    mean=float(np.mean(values))
    if len(values)<2:
        return mean,'',''
    half=float(student.ppf(.975,len(values)-1)*np.std(values,ddof=1)/math.sqrt(len(values)))
    return mean,mean-half,mean+half

def reduce(raw, dest):
    graph={(r['layout'],float(r['x_m']),float(r['y_m'])):int(r['reference_hops'])
           for r in read(Path(__file__).resolve().parents[1]/'calibration/reference_graph.csv')}
    strata_rows, hashes = [], []
    for cfgfile in sorted(raw.rglob('config.csv')):
        cfg={r['key']:r['value'] for r in read(cfgfile)}
        if cfg['scenario'] not in ('propagation','ttl'):
            continue
        d=cfgfile.parent
        if (d/'status.json').exists() and json.loads((d/'status.json').read_text()).get('status')!='ok':
            continue
        if not (d/'operations.csv').exists():
            continue
        ops=read(d/'operations.csv')
        loc=read(d/'locations.csv')
        duration=int(cfg['duration_s']) or (2040 if cfg['layout']=='moving' else 600 if cfg['scenario']=='ttl' else 150)
        for r in ops:
            assert int(r['deadline_ms'])-int(r['issued_ms'])==1000*min(60,duration//3), (d,r)
        # The input schedule hash ignores runtime acceptance, sequences and completion.
        schedule=[[r[k] for k in ('id','kind','phase','source','target','issued_ms','distance_m','deadline_ms')] for r in ops]
        digest=hashlib.sha256(json.dumps(schedule,separators=(',',':')).encode()).hexdigest()
        sample=(cfg['scenario'],cfg['layout'],cfg['policy'],int(cfg['seed']))
        hashes.append(dict(zip(('scenario','layout','policy','seed'),sample),sha256=digest))
        chronology=defaultdict(list)
        for r in ops:
            if r['kind'] in ('ack','request'):
                chronology[r['id']].append(r)
        for pair in chronology.values():
            assert len(pair)==2, pair
            req,ack=sorted(pair,key=lambda r:r['kind'],reverse=True)
            assert int(ack['target']) == int(req['source']) and req['accepted']==ack['accepted']
            if ack['observed_ms']:
                assert req['observed_ms'] and int(req['observed_ms'])<=int(ack['observed_ms']), (d,pair)
        farpos={}
        for row in loc:
            i=int(row['device'])
            if i:
                farpos[i]=max(farpos.get(i,0.),math.hypot(float(row['x_m']),float(row['y_m'])))
        rank=sorted(farpos,key=lambda i:(farpos[i],i))
        n3=math.ceil(len(rank)/3)
        near=set(rank[:n3]); far=set(rank[-n3:])
        locations={int(r['device']):(float(r['x_m']),float(r['y_m'])) for r in loc}
        packets={}
        if cfg['scenario']=='propagation':
            packets={(str(p['id']),p['kind'],p['source'],p['target']):p for p in initial_packets(d,ops)}
        # On-air relay volume by payload type. Each application retry is a new mesh origin
        # packet, while every relay preserves that packet identity.
        stages=[(r['phase'],int(r['start_ms']),int(r['end_ms'])) for r in read(d/'phases.csv')]
        totals=defaultdict(lambda:[0,0])
        for r in read(d/'radio_classes.csv'):
            ts=float(r['t_ms'])
            phase=next((k for k,a,b in stages if a<=ts and ts+1000<=b),None)
            if phase is None: continue
            tag={'82':'register','193':'uplink','194':'ack_frame'}.get(r['tag'])
            if tag:
                group=totals[phase,tag]
                group[0]+=int(r['original'])
                group[1]+=int(r['forwarded'])
        def record(phase,kind,metric,value):
            strata_rows.append(dict(zip(('scenario','layout','policy','seed'),sample),phase=phase,kind=kind,
                                    group='network',metric=metric,value=value))
        for (phase,tag),(orig,fw) in totals.items():
            record(phase,tag,'original_frames',orig)
            record(phase,tag,'forwarded_frames',fw)
            if orig: record(phase,tag,'forwards_per_original',fw/orig)
        # A batching retry can include both new and old events. Distinguish it
        # from a frame whose entire event sequence range had previously been sent.
        seen=defaultdict(set)
        retries=defaultdict(int)
        for r in read(d/'radio_messages.csv'):
            if r['tag']!='193': continue
            key=(r['owner'],r['session'],r['epoch'])
            sequences=set(range(int(r['first']),int(r['last'])+1))
            old=seen[key] & sequences
            cls='pure_retry_frames' if old==sequences else 'mixed_retry_frames' if old else 'new_frames'
            seen[key].update(sequences)
            ts=float(r['t_ms'])
            phase=next((k for k,a,b in stages if a<=ts<b),None)
            if phase: retries[phase,cls]+=1
        for phase,_,_ in stages:
            for cls in ('pure_retry_frames','mixed_retry_frames','new_frames'):
                record(phase,'uplink',cls,retries[phase,cls])
        # Samples use elapsed times; cumulative totals include the common setup.
        node_samples=defaultdict(list)
        for r in read(d/'counters.csv'): node_samples[int(r['node'])].append(r)
        origin=int(read(d/'window.csv')[0]['sim_origin_ms'])
        for phase,beg,end in stages:
            endings=defaultdict(list)
            orig=forwarded=air_us=0
            for i,series in node_samples.items():
                samples={int(r['time_ms'])+origin:r for r in series}
                a,b=samples[beg],samples[end]
                orig+=int(b['local'])-int(a['local'])
                forwarded+=int(b['forwarded'])-int(a['forwarded'])
                air_us+=float(b['offered_us'])-float(a['offered_us'])
                band='root' if not i else 'near' if i in near else 'far' if i in far else 'middle'
                endings[band].append(int(b['ttl']))
            for band,vals in endings.items():
                strata_rows.append(dict(zip(('scenario','layout','policy','seed'),sample),phase=phase,kind='controller',
                                        group=band,metric='mean_end_ttl',value=np.mean(vals)))
            record(phase,'network','offered_airtime_pct',air_us/(10*(end-beg)))
            record(phase,'network','forwarded_frames',forwarded)
            record(phase,'network','original_frames',orig)
            if orig: record(phase,'network','forwards_per_original',forwarded/orig)
        if cfg['layout']=='moving':
            for phase,beg,end in stages:
                if phase not in ('spread','return'): continue
                acks=[r for r in ops if r['kind']=='ack' and r['phase']==phase and int(r['source']) in far]
                recovery=None
                for i in range(len(acks)-2):
                    triple=acks[i:i+3]
                    if any(not r['observed_ms'] for r in triple): continue
                    done=[int(r['observed_ms']) for r in triple]
                    if max(done)<=end and all(t-int(r['issued_ms'])<=2000 for t,r in zip(done,triple)):
                        recovery=(max(done)-beg)/1000
                        break
                record(phase,'recovery','met_pct',100 if recovery is not None else 0)
                if recovery is not None: record(phase,'recovery','elapsed_s',recovery)
        bins=defaultdict(list)
        for r in ops:
            src,tgt=int(r['source']),int(r['target'])
            player=src or tgt
            packet=packets.get((r['id'],r['kind'],src,tgt),{})
            lat=int(r['observed_ms'])-int(r['issued_ms']) if r['observed_ms'] else None
            if lat is not None:
                assert 0<=lat<=int(r['deadline_ms'])-int(r['issued_ms'])
            vals=(lat,packet.get('first_submit_ms'),packet.get('first_receive_ms'),packet.get('traversals'))
            labels=['all','near' if player in near else 'far' if player in far else 'middle']
            if cfg['scenario']=='propagation':
                key=(cfg['layout']+cfg['devices'],*locations[player])
                labels.append('reference_distance_'+str(graph[key]))
            for label in labels:
                bins[(r['phase'],r['kind'],label)].append(vals)
        for (phase,kind,label), cohort in bins.items():
            n=len(cohort)
            finished=[v[0] for v in cohort if v[0] is not None]
            metrics={'offered':n,'eventual_pct':100*len(finished)/n,'within2s_pct':100*sum(x<=2000 for x in finished)/n}
            if finished:
                metrics['conditional_median_ms']=np.median(finished)
                metrics['conditional_p90_ms']=np.percentile(finished,90)
            if packets:
                transmitted=[v for v in cohort if v[1] is not None]
                reached=[v for v in transmitted if v[2] is not None]
                metrics.update(first_emitted_pct=100*len(transmitted)/n,first_delivery_pct=100*len(reached)/n)
                if reached: metrics['mean_traversals_first_received']=np.mean([v[3] for v in reached])
            for metric,value in metrics.items():
                strata_rows.append(dict(zip(('scenario','layout','policy','seed'),sample),phase=phase,kind=kind,
                                        group=label,metric=metric,value=value))
    dest.mkdir(parents=True,exist_ok=True)
    write(dest/'propagation_input_hashes.csv',hashes)
    write(dest/'propagation_site_runs.csv',strata_rows)
    byseed=defaultdict(set)
    for row in hashes:
        byseed[(row['scenario'],row['layout'],row['seed'])].add(row['sha256'])
    for identity, distinct in byseed.items():
        if len(distinct)!=1: raise ValueError(f'Unpaired offered inputs: {identity}')
    rows=[]
    fields=('scenario','layout','policy','phase','kind','group','metric')
    key=lambda r:tuple(r[c] for c in fields)
    for identity,records in itertools.groupby(sorted(strata_rows,key=key),key):
        values=[r['value'] for r in records]
        mean,lo,hi=intervals(values)
        rows.append(dict(zip(fields,identity),n=len(values),mean=mean,lo95=lo,hi95=hi))
    write(dest/'propagation_site_summary.csv',rows)
    # Matched across simulation runs, preserving paired layouts, workloads and run keys.
    pairing=defaultdict(lambda:defaultdict(dict))
    columns=('scenario','layout','phase','kind','group','metric')
    for r in strata_rows:
        if r['scenario']=='ttl':
            pairing[tuple(r[c] for c in columns)][r['policy']][r['seed']]=r['value']
    diff=[]
    for label,policies in sorted(pairing.items()):
        for fixed,byseed in policies.items():
            adaptive=policies.get('adaptive',{})
            if fixed=='adaptive':continue
            seeds=adaptive.keys() & byseed.keys()
            if not seeds: continue
            mean,lo,hi=intervals([adaptive[s]-byseed[s] for s in seeds])
            diff.append(dict(zip(columns,label),fixed=fixed,paired_seeds=len(seeds),adaptive_minus_fixed=mean,lo95=lo,hi95=hi))
    write(dest/'propagation_paired.csv',diff)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('raw',type=Path)
    p.add_argument('dest',type=Path)
    args=p.parse_args()
    reduce(args.raw,args.dest)
