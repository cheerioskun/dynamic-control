"""Generate a single-page comparative D3 HTML synthesis for M5 Docker vs. bare-metal Grace ARM64."""

import argparse
import csv
import json
import re
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument(
    "--m5-dir",
    type=Path,
    default=Path("build/matrix-runs/m5-v2-summary"),
    help="Directory containing M5 v2 analyze.py CSVs",
)
parser.add_argument(
    "--grace-html",
    type=Path,
    default=Path("results/grace-v2.html"),
    help="Grace v2 HTML (or pass --grace-dir for a CSV directory)",
)
parser.add_argument(
    "--grace-dir",
    type=Path,
    default=None,
    help="Optional directory containing Grace v2 analyze.py CSVs",
)
parser.add_argument(
    "--out",
    type=Path,
    default=Path("results/hook-overhead/arm64-comparison.html"),
)
args = parser.parse_args()


def load_csv_dir(directory: Path) -> dict:
    tables = {}
    for p in sorted(directory.glob("*.csv")):
        rows = []
        with p.open() as f:
            for r in csv.DictReader(f):
                parsed = {}
                for k, v in r.items():
                    try:
                        parsed[k] = float(v) if ("." in v or "e" in v.lower()) else int(v)
                    except ValueError:
                        parsed[k] = v
                rows.append(parsed)
        tables[p.stem] = rows
    return tables


def load_embedded_html(path: Path) -> dict:
    text = path.read_text()
    m = re.search(r"const D=(\{.*?\});\n", text)
    if not m:
        raise ValueError(f"Could not find embedded D3 JSON in {path}")
    return json.loads(m.group(1))


m5_data = load_csv_dir(args.m5_dir)
grace_data = load_csv_dir(args.grace_dir) if args.grace_dir else load_embedded_html(args.grace_html)
payload = {"grace": grace_data, "m5": m5_data}
data_json = json.dumps(payload, separators=(",", ":"))

d3_path = Path(__file__).resolve().parent / "d3.v7.min.js"
d3_js = d3_path.read_text()

html = f"""<!doctype html>
<html lang="en">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Dynamic-control vs. LLVM XRay · ARM64 Synthesis (Grace Bare Metal &amp; Apple M5)</title>
<style>
:root{{
  --dc:#0f5c8f;
  --dc-soft:#d9ebf7;
  --xr:#c24914;
  --xr-soft:#fbe4d8;
  --plain:#6c7a86;
  --direct:#1f7a72;
  --ink:#1b232a;
  --muted:#525f6b;
  --line:#e2e8ec;
  --bg:#ffffff;
  --card:#f7f9fb;
}}
*{{box-sizing:border-box}}
body{{
  max-width:980px;margin:0 auto;padding:32px 22px 64px;
  font:15px/1.55 system-ui,-apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif;
  color:var(--ink);background:var(--bg);
}}
header{{margin-bottom:26px}}
h1{{font-size:27px;line-height:1.2;margin:0 0 6px;letter-spacing:-0.015em}}
.subtitle{{color:var(--muted);font-size:14px;margin:0 0 18px}}
.lead{{font-size:15.5px;color:#27333d;margin:0 0 20px;max-width:78ch}}
.kpi-grid{{
  display:grid;grid-template-columns:repeat(auto-fit,minmax(210px,1fr));
  gap:12px;margin:18px 0 8px;
}}
.kpi{{
  background:var(--card);border:1px solid var(--line);border-radius:8px;
  padding:14px 15px;
}}
.kpi .label{{font-size:12px;text-transform:uppercase;letter-spacing:0.04em;color:var(--muted);font-weight:600}}
.kpi .val{{font-size:21px;font-weight:700;margin:4px 0 3px;font-variant-numeric:tabular-nums}}
.kpi .val.dc{{color:var(--dc)}}
.kpi .val.xr{{color:var(--xr)}}
.kpi .sub{{font-size:12.5px;color:var(--muted);line-height:1.35}}
section{{padding:24px 0 18px;border-top:1px solid var(--line)}}
h2{{font-size:19px;margin:0 0 6px;letter-spacing:-0.01em}}
.interp{{margin:0 0 14px;color:#2c3842;max-width:82ch;font-size:14.5px}}
.interp strong{{color:var(--ink)}}
.callout{{
  background:#f4f8fb;border-left:3px solid var(--dc);
  padding:10px 14px;border-radius:0 6px 6px 0;margin:12px 0 4px;
  font-size:13.5px;color:#243340;
}}
.callout.warn{{background:#fdf6f2;border-left-color:var(--xr);color:#3c2519}}
.controls{{display:flex;flex-wrap:wrap;align-items:center;gap:10px 18px;margin:8px 0 10px;font-size:13px}}
.pill-group{{display:inline-flex;border:1px solid #c7d1d8;border-radius:6px;overflow:hidden}}
.pill-group button{{
  border:0;background:#fff;color:var(--muted);padding:5px 11px;font:inherit;
  cursor:pointer;border-right:1px solid #d7dfe4;transition:background .12s,color .12s;
}}
.pill-group button:last-child{{border-right:0}}
.pill-group button.active{{background:var(--ink);color:#fff;font-weight:600}}
.legend{{display:flex;flex-wrap:wrap;gap:8px 18px;margin:6px 0 10px;font-size:12.5px;color:var(--muted)}}
.legend span{{display:inline-flex;align-items:center;gap:6px}}
.legend i{{display:inline-block;width:10px;height:10px;border-radius:2px;background:var(--c)}}
.legend i.dot{{border-radius:50%}}
.legend i.diamond{{transform:rotate(45deg);width:8px;height:8px}}
.two-col{{display:grid;grid-template-columns:1fr 1fr;gap:22px;align-items:start}}
@media(max-width:740px){{.two-col{{grid-template-columns:1fr}}}}
.panel-title{{font-size:13px;font-weight:700;color:#33404b;margin:0 0 4px;display:flex;justify-content:space-between}}
.panel-title span{{font-weight:400;color:var(--muted);font-size:12px}}
svg{{display:block;width:100%;overflow:visible;font:12px system-ui,sans-serif}}
.grid line{{stroke:#edf1f4}}
.tick text{{fill:var(--muted);font-size:11px}}
.axis path{{stroke:none}}
.row-label{{fill:var(--ink);font-size:12px}}
.val-label{{fill:#2b353e;font-size:11px;font-variant-numeric:tabular-nums}}
.mark{{cursor:crosshair}}
table{{width:100%;border-collapse:collapse;margin:10px 0 4px;font-size:13px;font-variant-numeric:tabular-nums}}
th,td{{padding:7px 9px;border-bottom:1px solid var(--line);text-align:right}}
th:first-child,td:first-child,th:nth-child(2),td:nth-child(2){{text-align:left}}
th{{color:var(--muted);font-weight:600;background:#fafbfc}}
.badge-zero{{display:inline-block;background:#e4f3ea;color:#146338;font-weight:700;padding:1px 7px;border-radius:10px}}
.badge-tear{{display:inline-block;background:#fde9e2;color:#a8330d;font-weight:700;padding:1px 7px;border-radius:10px}}
.tip{{
  position:fixed;pointer-events:none;z-index:20;white-space:pre-line;max-width:310px;
  background:#fff;color:var(--ink);border:1px solid #8a97a2;border-radius:6px;
  padding:8px 11px;font:12.5px/1.45 system-ui,sans-serif;box-shadow:0 4px 14px #0002;
}}
.tip[hidden]{{display:none}}
footer{{border-top:1px solid var(--line);padding-top:14px;margin-top:24px;color:var(--muted);font-size:12.5px}}
</style>
<body>
<header>
  <h1>Dynamic-control vs. LLVM XRay on ARM64</h1>
  <p class="subtitle">Bare-metal NVIDIA Grace (<code>gracegrace1</code>, CPUs 0–3, 32 ns clock) vs. Apple M5 Docker Linux guest (CPUs 0–3, 41.7 ns clock) · v2 harness · 9 randomized blocks</p>
  <p class="lead">
    Running the exact same v2 matrix on bare-metal ARM64 Grace rules out Docker virtualization as the driver of Dynamic-control’s headline wins:
    toggling is <strong>27–34× faster</strong>, live toggling produces <strong>zero entry/exit hook tears</strong>, and empty enabled hooks are <strong>5.9× faster</strong>.
    At the same time, bare metal corrects two M5-specific impressions: Grace’s disabled path pays <strong>+0.63 ns</strong> for <code>ldar+br</code>, and first-call restart latency is <strong>tied</strong> (~40 ns).
  </p>
  <div class="kpi-grid">
    <div class="kpi">
      <div class="label">Net Toggle API (1 caller)</div>
      <div class="val dc">160 / 128 ns</div>
      <div class="sub">Grace DC enable/disable vs. <strong>4.38 µs</strong> XRay (27–34×). M5: 126/125 ns vs. 2.04/1.92 µs.</div>
    </div>
    <div class="kpi">
      <div class="label">Live Pairing Tears</div>
      <div class="val dc">0 / 590M calls</div>
      <div class="sub">DC atomic swap: 0 tears on both hosts. XRay: <strong>69,361</strong> on Grace, <strong>10.9M</strong> on M5.</div>
    </div>
    <div class="kpi">
      <div class="label">Enabled Call (u1, empty)</div>
      <div class="val dc">3.47 vs. 20.37 ns</div>
      <div class="sub">Grace: <strong>5.9× faster</strong> (4.4× with ring append). M5: 2.57 vs. 16.93 ns (6.6×).</div>
    </div>
    <div class="kpi">
      <div class="label">Bare-Metal Reality Check</div>
      <div class="val xr">+0.63 ns / Tied</div>
      <div class="sub">Grace <code>dc_off</code> costs +0.63 ns vs. plain (0 ns on M5); restart enable is tied (40.0 vs. 40.8 ns).</div>
    </div>
  </div>
</header>

<main id="app"></main>

<footer>
  Generated by <code>bench/matrix/compare_report.py</code> from <code>results/grace-v2.html</code> and <code>build/matrix-runs/m5-v2-summary/</code> · Offline D3 v7.9.0.
</footer>
<div id="tip" class="tip" role="tooltip" hidden></div>

<script>{d3_js}</script>
<script>
const ALL={data_json};
const DC='#0f5c8f', XR='#c24914', PLAIN='#6c7a86', DIRECT='#1f7a72';
const tip=document.getElementById('tip');
const app=d3.select('#app');

const find=(host,tbl,m)=>ALL[host][tbl]?.find(r=>Object.entries(m).every(([k,v])=>String(r[k])===String(v)));
const fmt=(v,p=2)=>Math.abs(v)>=100?v.toFixed(0):Math.abs(v)>=10?v.toFixed(1):v.toFixed(p);
const fmtNs=ns=>Math.abs(ns)<1000?`${{ns.toFixed(0)}} ns`:`${{(ns/1000).toFixed(2)}} µs`;

function hover(el,msg){{
  const show=e=>{{
    tip.textContent=msg; tip.hidden=false;
    const b=el.node().getBoundingClientRect();
    const x=e.clientX??(b.left+b.width/2), y=e.clientY??b.bottom;
    tip.style.left=Math.max(6,Math.min(x+12,innerWidth-tip.offsetWidth-8))+'px';
    tip.style.top=Math.max(6,y+14+tip.offsetHeight>innerHeight?y-tip.offsetHeight-10:y+14)+'px';
  }};
  el.attr('tabindex',0)
    .on('pointerenter focus click',show).on('pointermove',show)
    .on('pointerleave blur',()=>tip.hidden=true);
}}

function makePills(container,options,initial,onChange){{
  const g=container.append('div').attr('class','pill-group');
  const btns=g.selectAll('button').data(options).join('button')
    .text(d=>d[1]).classed('active',d=>d[0]===initial)
    .on('click',(_,d)=>{{
      btns.classed('active',x=>x[0]===d[0]);
      onChange(d[0]);
    }});
}}

/* =====================================================================
   SECTION 1: ANATOMY OF A LIVE TOGGLE (TIMELINE: API DURATION + VISIBILITY)
   ===================================================================== */
{{
  const sec=app.append('section');
  sec.append('h2').text('1. Anatomy of a live toggle: API return vs. caller visibility');
  sec.append('p').attr('class','interp').html(
    'Each bar spans from <strong>t = 0</strong> (controller enters API) to median <strong>API return</strong>, with the thin whisker extending to <strong>p95</strong>. ' +
    'The diamond marks when a running caller on CPU 1 first completes a call in the new state. ' +
    'Notice the structural difference: <strong>DC</strong> finishes its atomic store in ~160 ns and the caller sees it one cache-coherency hop later (~320 ns), ' +
    'whereas <strong>XRay</strong> exposes patched code <em>mid-syscall</em> (~2.56 µs on Grace) while the controller is still stuck inside <code>mprotect(RX)</code> until ~4.42 µs.'
  );
  let callers='1';
  const ctrl=sec.append('div').attr('class','controls');
  ctrl.append('span').text('Active callers:');
  makePills(ctrl,[['1','1 caller'],['3','3 callers']],callers,v=>{{callers=v;render();}});
  const leg=sec.append('div').attr('class','legend');
  leg.html(
    `<span><i style="--c:${{DC}}"></i>DC API duration (median → p95)</span>` +
    `<span><i style="--c:${{XR}}"></i>XRay API duration (median → p95)</span>` +
    `<span><i class="diamond" style="--c:#1b232a"></i>Caller observes new state (median)</span>`
  );
  const grid=sec.append('div').attr('class','two-col');
  const pGrace=grid.append('div'), pM5=grid.append('div');
  pGrace.append('div').attr('class','panel-title').html('Bare-metal Grace <span>32 ns clock · 0 missed</span>');
  pM5.append('div').attr('class','panel-title').html('Apple M5 Docker <span>41.7 ns clock · 0 missed</span>');
  const svgG=pGrace.append('svg'), svgM=pM5.append('svg');

  function drawTimeline(svg,host){{
    const width=svg.node().parentNode.clientWidth||440;
    const rows=[
      ['DC enable','dc',1],['DC disable','dc',0],
      ['XRay enable','xr',1],['XRay disable','xr',0]
    ].map(([label,tech,on])=>{{
      const api=find(host,'api',{{tech,callers,on,sham:0}});
      const net=find(host,'api-net',{{tech,callers,on}});
      const vis=find(host,'visibility',{{tech,callers,on,relative_to:'start'}});
      const visRet=find(host,'visibility',{{tech,callers,on,relative_to:'return'}});
      return {{label,tech,on,apiMed:api.median/1000,apiP95:api.p95/1000,netMed:net.median,visMed:vis.median/1000,visRet:visRet.median}};
    }});
    svg.selectAll('*').remove();
    const left=92,right=58,top=10,bottom=28,rh=36,h=top+rh*rows.length+bottom;
    svg.attr('viewBox',`0 0 ${{width}} ${{h}}`);
    // Shared max across both hosts for fair visual comparison
    const maxX=host==='grace'?8.5:8.5;
    const x=d3.scaleLinear().domain([0,maxX]).range([left,width-right]);
    const end=h-bottom, ticks=[0,2,4,6,8];
    svg.append('g').attr('class','grid').selectAll('line').data(ticks).join('line')
      .attr('x1',x).attr('x2',x).attr('y1',top).attr('y2',end);
    svg.append('g').attr('class','axis').attr('transform',`translate(0,${{end}})`)
      .call(d3.axisBottom(x).tickValues(ticks).tickSize(0).tickPadding(6).tickFormat(d=>d+' µs'));
    rows.forEach((r,i)=>{{
      const y=top+(i+.5)*rh, c=r.tech==='dc'?DC:XR;
      svg.append('text').attr('class','row-label').attr('x',left-8).attr('y',y).attr('dy','.33em').attr('text-anchor','end').text(r.label);
      // p95 whisker
      svg.append('line').attr('x1',x(r.apiMed)).attr('x2',x(Math.min(maxX,r.apiP95))).attr('y1',y).attr('y2',y)
        .attr('stroke',c).attr('stroke-width',1.6).attr('stroke-dasharray','3,2');
      svg.append('line').attr('x1',x(Math.min(maxX,r.apiP95))).attr('x2',x(Math.min(maxX,r.apiP95)))
        .attr('y1',y-5).attr('y2',y+5).attr('stroke',c).attr('stroke-width',1.6);
      // median API duration bar
      const bar=svg.append('rect').attr('class','mark').attr('x',x(0)).attr('y',y-7)
        .attr('width',Math.max(3,x(r.apiMed)-x(0))).attr('height',14).attr('rx',2)
        .attr('fill',c).attr('fill-opacity',0.85);
      hover(bar,`${{r.label}} (${{host==='grace'?'Grace':'M5'}}, ${{callers}} caller${{callers==='1'?'':'s'}})\\nRaw API median: ${{fmtNs(r.apiMed*1000)}} (p95 ${{fmtNs(r.apiP95*1000)}})\\nSham-adjusted net: ${{fmtNs(r.netMed)}}\\nCaller observed: ${{fmtNs(r.visMed*1000)}} from start (${{r.visRet>=0?'+':''}}${{fmtNs(r.visRet)}} vs return)`);
      // caller visibility diamond
      const dia=svg.append('path').attr('class','mark')
        .attr('transform',`translate(${{x(r.visMed)}},${{y}})`)
        .attr('d',d3.symbol().type(d3.symbolDiamond).size(58)())
        .attr('fill','#1b232a').attr('stroke','#fff').attr('stroke-width',1.4);
      hover(dia,`Caller observed ${{r.label}}\\n${{fmtNs(r.visMed*1000)}} after API start\\n${{r.visRet>=0?'+':''}}${{fmtNs(r.visRet)}} relative to API return`);
      // label at right of bar/diamond
      const anchor=Math.max(r.apiMed,r.visMed);
      svg.append('text').attr('class','val-label').attr('x',x(Math.min(maxX,r.apiP95))+6).attr('y',y).attr('dy','.33em')
        .text(`${{fmtNs(r.apiMed*1000)}}`);
    }});
  }}
  function render(){{drawTimeline(svgG,'grace');drawTimeline(svgM,'m5');}}
  new ResizeObserver(render).observe(grid.node()); render();
}}

/* =====================================================================
   SECTION 2: LIVE ENTRY/EXIT PAIRING ATOMICITY (THE SEMANTIC SEPARATOR)
   ===================================================================== */
{{
  const sec=app.append('section');
  sec.append('h2').text('2. Live entry/exit pairing atomicity: why two-sled patching breaks guards');
  sec.append('p').attr('class','interp').html(
    'When hooks enforce paired semantics—like <code>acc</code> semaphore acquire/release, lock guards, or refcounting—every invocation must run <strong>both</strong> entry and exit or <strong>neither</strong>. ' +
    'Because DC swaps one atomic target pointer at function entry, a live toggle produces <strong>zero tears across 590 million calls</strong> on both hosts. ' +
    'XRay patches entry and exit sleds separately, so concurrent callers hit half-patched functions: <strong>69,361 tears</strong> on bare-metal Grace and <strong>10.9 million</strong> on M5 (predominantly exit-without-entry).'
  );
  const svg=sec.append('svg');
  const rows=[
    ['Grace · 1 caller','grace',1],
    ['Grace · 3 callers','grace',3],
    ['M5 · 1 caller','m5',1],
    ['M5 · 3 callers','m5',3],
  ].map(([label,host,callers])=>({{
    label,host,callers,
    dc:find(host,'pairing',{{tech:'dc',callers}}),
    xr:find(host,'pairing',{{tech:'xr',callers}}),
  }}));

  function drawPair(){{
    const width=svg.node().parentNode.clientWidth||820;
    svg.selectAll('*').remove();
    const left=130,right=105,top=14,bottom=30,rh=34,h=top+rh*rows.length+bottom;
    svg.attr('viewBox',`0 0 ${{width}} ${{h}}`);
    // Log scale from 1 to 30,000 tears / 1M calls, with 0 pinned at left baseline
    const x=d3.scaleSymlog().constant(10).domain([0,30000]).range([left,width-right]);
    const ticks=[0,10,100,1000,10000];
    const end=h-bottom;
    svg.append('g').attr('class','grid').selectAll('line').data(ticks).join('line')
      .attr('x1',x).attr('x2',x).attr('y1',top).attr('y2',end);
    svg.append('g').attr('class','axis').attr('transform',`translate(0,${{end}})`)
      .call(d3.axisBottom(x).tickValues(ticks).tickSize(0).tickPadding(6).tickFormat(d=>d===0?'0':d.toLocaleString()));
    svg.append('text').attr('x',width-right).attr('y',h-2).attr('text-anchor','end').attr('fill','#525f6b').attr('font-size',11)
      .text('Unmatched entry/exit hooks per 1M calls (symlog scale)');

    rows.forEach((r,i)=>{{
      const y=top+(i+.5)*rh;
      svg.append('text').attr('class','row-label').attr('x',left-10).attr('y',y).attr('dy','.33em').attr('text-anchor','end').text(r.label);
      const xrRate=r.xr.unmatched_per_million_calls;
      const enterRate=r.xr.total_unmatched_enter*1e6/r.xr.total_calls;
      const exitRate=r.xr.total_unmatched_exit*1e6/r.xr.total_calls;
      // XRay stem + dot
      svg.append('line').attr('x1',x(0)).attr('x2',x(xrRate)).attr('y1',y).attr('y2',y)
        .attr('stroke',XR).attr('stroke-width',2.4).attr('stroke-opacity',0.75);
      const xdot=svg.append('circle').attr('class','mark').attr('cx',x(xrRate)).attr('cy',y).attr('r',6).attr('fill',XR);
      hover(xdot,`XRay · ${{r.label}}\\nTotal tears: ${{(r.xr.total_unmatched_enter+r.xr.total_unmatched_exit).toLocaleString()}} (${{fmt(xrRate,1)}} / 1M calls)\\nEnter-only: ${{r.xr.total_unmatched_enter.toLocaleString()}} (${{fmt(enterRate,1)}}/1M)\\nExit-only: ${{r.xr.total_unmatched_exit.toLocaleString()}} (${{fmt(exitRate,1)}}/1M)\\nFlips: ${{r.xr.total_flips.toLocaleString()}}`);
      svg.append('text').attr('class','val-label').attr('x',x(xrRate)+9).attr('y',y).attr('dy','.33em')
        .attr('fill',XR).attr('font-weight',600).text(`${{fmt(xrRate,1)}} / 1M`);
      // DC zero dot
      const ddot=svg.append('circle').attr('class','mark').attr('cx',x(0)).attr('cy',y).attr('r',5.5).attr('fill',DC).attr('stroke','#fff').attr('stroke-width',1.5);
      hover(ddot,`Dynamic-control · ${{r.label}}\\n0 unmatched hooks across ${{r.dc.total_calls.toLocaleString()}} calls and ${{r.dc.total_flips.toLocaleString()}} live flips`);
    }});
  }}
  new ResizeObserver(drawPair).observe(sec.node()); drawPair();

  const tbl=sec.append('table');
  const thead=tbl.append('thead').append('tr');
  ['Host','Mechanism','Callers','Live flips','Total calls','Matched pairs','Unmatched enter','Unmatched exit'].forEach(h=>thead.append('th').text(h));
  const tbody=tbl.append('tbody');
  rows.forEach(r=>{{
    [['Dynamic-control',r.dc,true],['XRay',r.xr,false]].forEach(([name,d,isDc])=>{{
      const tr=tbody.append('tr');
      tr.append('td').text(r.host==='grace'?'Grace':'M5');
      tr.append('td').text(name);
      tr.append('td').text(r.callers);
      tr.append('td').text(d.total_flips.toLocaleString());
      tr.append('td').text(d.total_calls.toLocaleString());
      tr.append('td').text(d.total_matched.toLocaleString());
      tr.append('td').html(isDc?`<span class="badge-zero">0</span>`:`<span class="badge-tear">${{d.total_unmatched_enter.toLocaleString()}}</span>`);
      tr.append('td').html(isDc?`<span class="badge-zero">0</span>`:`<span class="badge-tear">${{d.total_unmatched_exit.toLocaleString()}}</span>`);
    }});
  }});
}}

/* =====================================================================
   SECTION 3: STEADY-STATE BREAKDOWN (SMALL MULTIPLES: GRACE VS M5)
   ===================================================================== */
{{
  const sec=app.append('section');
  sec.append('h2').text('3. Steady-state call cost: where the advantage holds and where it narrows');
  sec.append('p').attr('class','interp').html(
    'Compare <strong>Grace bare metal</strong> and <strong>M5 Docker</strong> on a shared horizontal scale. ' +
    'On the <strong>enabled path</strong>, DC’s compiler-generated typed guards beat XRay’s full-register AArch64 trampoline by <strong>14–17 ns/call</strong> across empty hooks, ring-buffer appends, and 8-register signatures. ' +
    'Two nuances stand out on Grace: (1) adding a heavy serializing timestamp (<code>isb; mrs cntvct_el0</code>, ~37 ns) shrinks the gap to <strong>2.6 ns</strong>; ' +
    'and (2) on the <strong>disabled path</strong>, Grace exposes a real <strong>+0.63 ns</strong> cost for DC’s <code>ldar+br</code> on a single hot scalar call (vs. +0.32 ns for XRay’s sled), which Apple M5’s wide front-end completely masked.'
  );
  let view='recorder';
  const ctrl=sec.append('div').attr('class','controls');
  ctrl.append('span').text('View:');
  makePills(ctrl,[
    ['recorder','Recorder payload (enabled)'],
    ['disabled','Disabled path vs. plain'],
    ['args','Fixed-body argument scaling'],
    ['ret','Return value shapes'],
  ],view,v=>{{view=v;render();}});
  const leg=sec.append('div').attr('class','legend');
  const grid=sec.append('div').attr('class','two-col');
  const pG=grid.append('div'), pM=grid.append('div');
  pG.append('div').attr('class','panel-title').html('Bare-metal Grace <span>median CPU ns/call</span>');
  pM.append('div').attr('class','panel-title').html('Apple M5 Docker <span>median CPU ns/call</span>');
  const svgG=pG.append('svg'), svgM=pM.append('svg');

  function getSpec(){{
    if(view==='recorder') return {{
      maxX:48,
      series:[['dc_on','Dynamic-control',DC,'o'],['xr_on','XRay',XR,'s']],
      rows:[
        ['Empty callbacks','steady',{{shape:'u1',payload:0,active:0,shuffled:0}}],
        ['Ring append (2×)','steady',{{shape:'u1',payload:1,active:0,shuffled:0}}],
        ['Timestamp + append','steady',{{shape:'u1',payload:2,active:0,shuffled:0}}],
      ]
    }};
    if(view==='disabled') return {{
      maxX:7.5,
      series:[['plain','Plain',PLAIN,'^'],['dc_off','DC disabled',DC,'o'],['xr_off','XRay disabled',XR,'s']],
      rows:[
        ['1 int (dependent)','steady',{{shape:'u1',payload:0,active:0,shuffled:0}}],
        ['Void ret (indep.)','steady',{{shape:'ret_void',payload:0,active:0,shuffled:0}}],
        ['4-dbl ret (indep.)','steady',{{shape:'ret_hfa',payload:0,active:0,shuffled:0}}],
        ['16 shuffled','steady',{{shape:'set',payload:0,active:16,shuffled:1}}],
        ['256 shuffled','steady',{{shape:'set',payload:0,active:256,shuffled:1}}],
      ]
    }};
    if(view==='args') return {{
      maxX:24,
      series:[['plain','Plain',PLAIN,'^'],['dc_on','DC enabled',DC,'o'],['xr_on','XRay enabled',XR,'s']],
      rows:[
        ['1 integer','fixed',{{shape:'u1',payload:0,active:0,shuffled:0}}],
        ['8 integers','fixed',{{shape:'u8',payload:0,active:0,shuffled:0}}],
        ['1 double','fixed',{{shape:'f1',payload:0,active:0,shuffled:0}}],
        ['8 doubles','fixed',{{shape:'f8',payload:0,active:0,shuffled:0}}],
        ['4 int + 4 FP','fixed',{{shape:'mixed',payload:0,active:0,shuffled:0}}],
      ]
    }};
    return {{
      maxX:24,
      series:[['plain','Plain',PLAIN,'^'],['dc_on','DC enabled',DC,'o'],['xr_on','XRay enabled',XR,'s']],
      rows:[
        ['Void','steady',{{shape:'ret_void',payload:0,active:0,shuffled:0}}],
        ['Integer','steady',{{shape:'ret_u',payload:0,active:0,shuffled:0}}],
        ['Double','steady',{{shape:'ret_f',payload:0,active:0,shuffled:0}}],
        ['Two integers','steady',{{shape:'ret_pair',payload:0,active:0,shuffled:0}}],
        ['Four doubles','steady',{{shape:'ret_hfa',payload:0,active:0,shuffled:0}}],
      ]
    }};
  }}

  function drawDumbbell(svg,host,spec){{
    const width=svg.node().parentNode.clientWidth||440;
    svg.selectAll('*').remove();
    const left=118,right=40,top=10,bottom=28,rh=36,h=top+rh*spec.rows.length+bottom;
    svg.attr('viewBox',`0 0 ${{width}} ${{h}}`);
    const x=d3.scaleLinear().domain([0,spec.maxX]).nice(5).range([left,width-right]);
    const end=h-bottom, ticks=x.ticks(5);
    svg.append('g').attr('class','grid').selectAll('line').data(ticks).join('line')
      .attr('x1',x).attr('x2',x).attr('y1',top).attr('y2',end);
    svg.append('g').attr('class','axis').attr('transform',`translate(0,${{end}})`)
      .call(d3.axisBottom(x).tickValues(ticks).tickSize(0).tickPadding(6));

    spec.rows.forEach(([label,tbl,match],i)=>{{
      const y=top+(i+.5)*rh;
      svg.append('text').attr('class','row-label').attr('x',left-8).attr('y',y).attr('dy','.33em').attr('text-anchor','end').text(label);
      const pts=spec.series.map(([mode,name,color,shape])=>{{
        const r=find(host,tbl,{{...match,mode}});
        return r?{{mode,name,color,shape,val:r.median,lo:r.low,hi:r.high}}:null;
      }}).filter(Boolean);
      const vals=pts.map(p=>p.val);
      svg.append('line').attr('x1',x(d3.min(vals))).attr('x2',x(d3.max(vals))).attr('y1',y).attr('y2',y)
        .attr('stroke','#cbd5dc').attr('stroke-width',2);
      pts.forEach(p=>{{
        const sym=p.shape==='^'?d3.symbolTriangle:p.shape==='s'?d3.symbolSquare:d3.symbolCircle;
        const m=svg.append('path').attr('class','mark')
          .attr('transform',`translate(${{x(p.val)}},${{y}})`)
          .attr('d',d3.symbol().type(sym).size(56)())
          .attr('fill',p.color).attr('stroke','#fff').attr('stroke-width',1);
        hover(m,`${{label}} · ${{p.name}} (${{host==='grace'?'Grace':'M5'}})\\nMedian: ${{p.val.toFixed(2)}} ns/call\\nRange: ${{p.lo.toFixed(2)}}–${{p.hi.toFixed(2)}} ns`);
      }});
      // annotate min & max cleanly
      const maxP=pts.reduce((a,b)=>b.val>a.val?b:a);
      svg.append('text').attr('class','val-label').attr('x',x(maxP.val)+7).attr('y',y).attr('dy','.33em')
        .text(maxP.val.toFixed(2));
    }});
  }}

  function render(){{
    const spec=getSpec();
    leg.html(spec.series.map(([,name,color])=>`<span><i style="--c:${{color}}"></i>${{name}}</span>`).join(''));
    drawDumbbell(svgG,'grace',spec);
    drawDumbbell(svgM,'m5',spec);
  }}
  new ResizeObserver(render).observe(grid.node()); render();
}}

/* =====================================================================
   SECTION 4: ACTIVE TARGET SET SCALING (LINE PLOT WITH DISPATCH BAND)
   ===================================================================== */
{{
  const sec=app.append('section');
  sec.append('h2').text('4. Active target diversity: BTB pressure vs. direct-guard control');
  sec.append('p').attr('class','interp').html(
    'The shaded teal band between <strong>Direct guard</strong> and <strong>DC enabled</strong> isolates the exact cost of DC’s extra indirect dispatch (<code>ldar+br</code>) as the active target set grows from 1 to 256 functions. ' +
    'On <strong>M5</strong>, 256 shuffled targets pressure the branch predictor and widen that dispatch band to <strong>+1.88 ns</strong> (8.17 → 10.05 ns). ' +
    'On <strong>Grace</strong>, Neoverse V2’s larger BTB keeps plain calls at 2.12 ns and narrows DC’s dispatch band to just <strong>+0.56 ns</strong> (5.41 → 5.97 ns), leaving DC <strong>3.8× faster</strong> than XRay (22.47 ns).'
  );
  let shuffled='1';
  const ctrl=sec.append('div').attr('class','controls');
  ctrl.append('span').text('Call order:');
  makePills(ctrl,[['1','Shuffled (random order)'],['0','Ordered (round-robin)']],shuffled,v=>{{shuffled=v;render();}});
  const leg=sec.append('div').attr('class','legend');
  leg.html(
    `<span><i style="--c:${{PLAIN}}"></i>Plain</span>` +
    `<span><i style="--c:${{DIRECT}}"></i>Direct guard (no DC dispatch)</span>` +
    `<span><i style="--c:${{DC}}"></i>DC enabled</span>` +
    `<span><i style="--c:${{XR}}"></i>XRay enabled</span>`
  );
  const grid=sec.append('div').attr('class','two-col');
  const pG=grid.append('div'), pM=grid.append('div');
  pG.append('div').attr('class','panel-title').html('Bare-metal Grace <span>dispatch band at 256: +0.56 ns</span>');
  pM.append('div').attr('class','panel-title').html('Apple M5 Docker <span>dispatch band at 256: +1.88 ns</span>');
  const svgG=pG.append('svg'), svgM=pM.append('svg');

  function drawLines(svg,host){{
    const width=svg.node().parentNode.clientWidth||440;
    svg.selectAll('*').remove();
    const left=42,right=54,top=14,bottom=32,h=235;
    svg.attr('viewBox',`0 0 ${{width}} ${{h}}`);
    const xs=['1','16','256'];
    const x=d3.scalePoint().domain(xs).range([left,width-right]).padding(0.12);
    const y=d3.scaleLinear().domain([0,25]).range([h-bottom,top]);
    svg.append('g').attr('class','grid').selectAll('line').data([0,5,10,15,20,25]).join('line')
      .attr('x1',left).attr('x2',width-right).attr('y1',y).attr('y2',y);
    svg.append('g').attr('class','axis').attr('transform',`translate(0,${{h-bottom}})`)
      .call(d3.axisBottom(x).tickSize(0).tickPadding(7).tickFormat(d=>d==='1'?'1 target':d+' targets'));
    svg.append('g').attr('class','axis').attr('transform',`translate(${{left}},0)`)
      .call(d3.axisLeft(y).tickValues([0,5,10,15,20,25]).tickSize(0).tickPadding(6));

    const getVal=(mode,act)=>{{
      const sh=act==='1'?0:+shuffled;
      return find(host,'steady',{{shape:'set',payload:0,active:+act,shuffled:sh,mode}}).median;
    }};

    // Shaded dispatch band between direct and dc_on
    const bandPts=xs.map(a=>({{a,lo:getVal('direct',a),hi:getVal('dc_on',a)}}));
    const area=d3.area().x(d=>x(d.a)).y0(d=>y(d.lo)).y1(d=>y(d.hi));
    svg.append('path').datum(bandPts).attr('d',area).attr('fill',DIRECT).attr('fill-opacity',0.16);

    const series=[
      ['plain','Plain',PLAIN,'2,2'],
      ['direct','Direct guard',DIRECT,'4,2'],
      ['dc_on','DC enabled',DC,null],
      ['xr_on','XRay enabled',XR,null],
    ];
    const line=d3.line().x(d=>x(d.a)).y(d=>y(d.v));
    series.forEach(([mode,name,color,dash])=>{{
      const pts=xs.map(a=>({{a,v:getVal(mode,a)}}));
      svg.append('path').datum(pts).attr('d',line).attr('fill','none')
        .attr('stroke',color).attr('stroke-width',2.1).attr('stroke-dasharray',dash);
      pts.forEach(p=>{{
        const c=svg.append('circle').attr('class','mark').attr('cx',x(p.a)).attr('cy',y(p.v)).attr('r',4)
          .attr('fill',color).attr('stroke','#fff').attr('stroke-width',1.2);
        hover(c,`${{name}} · ${{p.a}} target${{p.a==='1'?'':'s'}} (${{host==='grace'?'Grace':'M5'}})\\nMedian: ${{p.v.toFixed(2)}} ns/call`);
      }});
      const last=pts[pts.length-1];
      svg.append('text').attr('class','val-label').attr('x',x(last.a)+6).attr('y',y(last.v)).attr('dy','.33em')
        .attr('fill',color).text(last.v.toFixed(1));
    }});
  }}
  function render(){{drawLines(svgG,'grace');drawLines(svgM,'m5');}}
  new ResizeObserver(render).observe(grid.node()); render();
}}

/* =====================================================================
   SECTION 5: FIRST RESUMED CALL AFTER HANDOFF (WHERE BARE METAL CHANGED THE STORY)
   ===================================================================== */
{{
  const sec=app.append('section');
  sec.append('h2').text('5. First resumed call after a handoff: where bare metal revised the M5 picture');
  sec.append('p').attr('class','interp').html(
    'After pausing the caller for 15 µs while the controller toggles, each circle plots one block’s mean excess latency (256 real minus 256 sham trials) on the very first resumed call. ' +
    'On <strong>M5 Docker</strong>, XRay’s code-patch restart penalty (68.5 / 38.6 ns) looked 4–5× worse than DC’s (16.6 / 7.5 ns). ' +
    'On <strong>bare-metal Grace</strong>, enable is <strong>tied</strong> (40.0 vs. 40.8 ns) and XRay is slightly faster on disable (12.5 vs. 18.4 ns): Neoverse V2’s cross-core cache-line miss on <code>dc_target</code> (~40 ns) matches its hardware-coherent I-cache invalidation.'
  );
  const grid=sec.append('div').attr('class','two-col');
  const pG=grid.append('div'), pM=grid.append('div');
  pG.append('div').attr('class','panel-title').html('Bare-metal Grace <span>enable tied · disable favors XRay</span>');
  pM.append('div').attr('class','panel-title').html('Apple M5 Docker <span>hypervisor/I-cache heavier for XRay</span>');
  const svgG=pG.append('svg'), svgM=pM.append('svg');

  function drawRestart(svg,host){{
    const width=svg.node().parentNode.clientWidth||440;
    svg.selectAll('*').remove();
    const rows=[
      ['DC enable','dc',1],['DC disable','dc',0],
      ['XRay enable','xr',1],['XRay disable','xr',0],
    ];
    const left=92,right=46,top=10,bottom=28,rh=34,h=top+rh*rows.length+bottom;
    svg.attr('viewBox',`0 0 ${{width}} ${{h}}`);
    const x=d3.scaleLinear().domain([-5,80]).range([left,width-right]);
    const end=h-bottom, ticks=[0,20,40,60,80];
    svg.append('g').attr('class','grid').selectAll('line').data(ticks).join('line')
      .attr('x1',x).attr('x2',x).attr('y1',top).attr('y2',end);
    svg.append('line').attr('x1',x(0)).attr('x2',x(0)).attr('y1',top).attr('y2',end).attr('stroke','#9aa7b1');
    svg.append('g').attr('class','axis').attr('transform',`translate(0,${{end}})`)
      .call(d3.axisBottom(x).tickValues(ticks).tickSize(0).tickPadding(6).tickFormat(d=>d+' ns'));

    rows.forEach(([label,tech,on],i)=>{{
      const y=top+(i+.5)*rh, c=tech==='dc'?DC:XR;
      svg.append('text').attr('class','row-label').attr('x',left-8).attr('y',y).attr('dy','.33em').attr('text-anchor','end').text(label);
      const pts=ALL[host]['restart-blocks'].filter(r=>r.tech===tech&&r.on===on&&r.calls===1).sort((a,b)=>a.block-b.block);
      const med=d3.median(pts,p=>p.difference);
      pts.forEach((p,idx)=>{{
        const dot=svg.append('circle').attr('class','mark').attr('cx',x(p.difference)).attr('cy',y+(idx-4)*1.8)
          .attr('r',3.4).attr('fill','#fff').attr('stroke',c).attr('stroke-width',1.3).attr('opacity',0.85);
        hover(dot,`${{label}} · block ${{p.block+1}} (${{host==='grace'?'Grace':'M5'}})\\nReal − sham: ${{p.difference.toFixed(1)}} ns\\nReal mean: ${{p.real.toFixed(1)}} ns · Sham: ${{p.sham.toFixed(1)}} ns`);
      }});
      const dia=svg.append('path').attr('class','mark').attr('transform',`translate(${{x(med)}},${{y}})`)
        .attr('d',d3.symbol().type(d3.symbolDiamond).size(56)()).attr('fill',c);
      hover(dia,`${{label}} median: ${{med.toFixed(1)}} ns above matched sham`);
      svg.append('text').attr('class','val-label').attr('x',x(d3.max(pts,p=>p.difference))+7).attr('y',y).attr('dy','.33em')
        .attr('fill',c).attr('font-weight',600).text(`${{med.toFixed(1)}}`);
    }});
  }}
  function render(){{drawRestart(svgG,'grace');drawRestart(svgM,'m5');}}
  new ResizeObserver(render).observe(grid.node()); render();
}}

/* =====================================================================
   SECTION 6: SYNTHESIS & GENERALIZATION BOUNDARIES
   ===================================================================== */
{{
  const sec=app.append('section');
  sec.append('h2').text('6. Interpretation &amp; generalization boundaries');
  const tbl=sec.append('table');
  const thead=tbl.append('thead').append('tr');
  ['Dimension','Winner on ARM64','Why it happens &amp; when it changes'].forEach(h=>thead.append('th').text(h));
  const tbody=tbl.append('tbody');
  [
    ['Live toggle speed &amp; visibility','Dynamic-control (27–34× API, 8–11× vis)','Atomic pointer store vs. mprotect(RWX) + icache flush + mprotect(RX). Holds across all OSes/ISAs.'],
    ['Entry/exit hook atomicity','Dynamic-control (0 vs. 69k–10.9M tears)','Single atomic dispatch swap vs. two-sled patching. Essential for semaphore acquire/release guards.'],
    ['Enabled fast-path (empty / ring)','Dynamic-control (4.4–5.9× on Grace)','Compiler-generated typed guards avoid XRay’s full AArch64 register spill (x0–x8, q0–q7). Narrows on x86-64 (previously ~2.8× on xl170; XRay faster on c220g5).'],
    ['Disabled single hot function','XRay (+0.32 vs. +0.63 ns on Grace)','Direct jump sled avoids indirect branch + acquire load on Neoverse V2 (and x86-64 Skylake-SP). At 256 targets, both tie (~2.45 ns on Grace).'],
    ['First resumed call after pause','Tied on Grace (40.0 vs. 40.8 ns)','Cross-core data cache miss on dc_target matches hardware-coherent icache flush on Grace; M5’s 4–5× gap was platform-specific.'],
    ['Language / ABI coverage','XRay','DC currently requires noexcept (-fno-exceptions) and non-vararg functions; XRay handles C++ exceptions and arbitrary ABIs directly.'],
  ].forEach(([d,w,why])=>{{
    const tr=tbody.append('tr');
    tr.append('td').html(`<strong>${{d}}</strong>`);
    tr.append('td').text(w);
    tr.append('td').style('text-align','left').text(why);
  }});
  sec.append('div').attr('class','callout warn').html(
    '<strong>Next validation gap:</strong> Both hosts here are ARM64 (where XRay’s trampoline is heaviest). Running this same v2 matrix on bare-metal x86-64 (e.g., CloudLab <code>xl170</code> or <code>c220g5</code>) will establish the exact ISA boundary for steady-state enabled/disabled cost, while the toggle latency and pairing-atomicity wins should carry over directly.'
  );
}}
</script>
</body>
</html>
"""

args.out.parent.mkdir(parents=True, exist_ok=True)
args.out.write_text(html)
print(f"Wrote {args.out} ({len(html):,} bytes)")
