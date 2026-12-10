import csv,sys,statistics as stats
rows=list(csv.DictReader(open(sys.argv[1])))
for scope in ('operator','guest_MULX'):
    group=[r for r in rows if r['scope']==scope]
    assert len(group)==21
    a=[float(r['normal_ns_per_product']) for r in group]
    b=[float(r['infinitecore_ns_per_product']) for r in group]
    ratios=[y/x for x,y in zip(a,b)]
    print(scope, 'n=',len(a),'ops_per_sample=',group[0]['products'],
          'normal_ns=',round(stats.median(a),3),'infinitecore_ns=',round(stats.median(b),3),
          'paired_ratio=',round(stats.median(ratios),3),'ratio_q1_q3=',
          [round(stats.quantiles(ratios,method='inclusive')[i],3) for i in (0,2)])
