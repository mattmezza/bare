"""Render benchmark charts and the plain-text table from the same recorded runs."""
import json
import math
from pathlib import Path
from statistics import median

EVIDENCE = Path(__file__).resolve().parents[1] / "docs/evidence/observability-quiet-workload.json"
TABLE = "<!-- observability-table -->"
FIGURE = "<!-- observability-chart -->"
PERCENTILES = ("p50_ms", "p95_ms", "p99_ms")


def summaries():
    runs = json.loads(EVIDENCE.read_text(encoding="utf-8"))["runs_in_order"]
    result = []
    for mode in ("off", "both"):
        sample = [run for run in runs if run["observability"] == mode]
        stats = {key: median(run[key] for run in sample)
                 for key in ("operations_per_second", "requests_per_second", "server_cpu_seconds", *PERCENTILES)}
        stats["rss"] = median(run["memory"]["sampled_peak"]["rss_kib"] for run in sample) / 1024
        stats["requests"] = sum(run["requests"] for run in sample)
        stats["failures"] = sum(sum(run["failures"].values()) for run in sample)
        result.append(stats)
    return result


def table(stats):
    def latency(item):
        return " / ".join(f"{item[key]:.3f}" for key in PERCENTILES) + " ms"

    rows = [
        ("HTTP requests per second", lambda item: f'{item["requests_per_second"]:,.1f}'),
        ("Logical operations per second", lambda item: f'{item["operations_per_second"]:,.1f}'),
        ("Operation latency p50 / p95 / p99", latency),
        ("Peak sampled server RSS", lambda item: f'{item["rss"]:.2f} MiB'),
        ("Server CPU time", lambda item: f'{item["server_cpu_seconds"]:.2f} s'),
        ("HTTP and transport failures across trials", lambda item: f'{item["failures"]:,} of {item["requests"]:,}'),
    ]
    lines = ["| Metric | Metrics and logs off | Metrics and logs on |", "| --- | ---: | ---: |"]
    lines.extend(f"| {label} | {format_value(stats[0])} | {format_value(stats[1])} |" for label, format_value in rows)
    return "\n".join(lines)


def bar_pair(stats, metric, maximum, digits):
    rows = []
    for mode, item in zip(("Off", "On"), stats):
        value = item[metric]
        rows.append(f'<div class="benchmark-row is-{mode.lower()}"><span>{mode}</span>'
                    f'<span class="benchmark-track" aria-hidden="true"><span style="--bar:{100 * value / maximum:.3f}%"></span></span>'
                    f'<strong>{value:,.{digits}f}</strong></div>')
    return "\n".join(rows)


def axis(maximum):
    labels = "".join(f'<span style="--tick:{25 * part}%">{maximum * part // 4:,}</span>' for part in range(5))
    return f'<div class="benchmark-axis" aria-hidden="true">{labels}</div>'


def chart(stats):
    throughput = math.ceil(max(item["requests_per_second"] for item in stats) / 400) * 400
    memory = max(12, math.ceil(max(item["rss"] for item in stats) / 4) * 4)
    latency = math.ceil(max(item["p99_ms"] for item in stats) / 4) * 4
    percentiles = "\n".join(f'<div class="benchmark-percentile"><b>{metric[:3]}</b>'
                            f'{bar_pair(stats, metric, latency, 2)}</div>' for metric in PERCENTILES)
    return f'''<figure class="benchmark-figure" id="observability-chart" aria-labelledby="benchmark-title">
<figcaption id="benchmark-title"><strong>Authenticated team workload</strong>
<span>Median of three runs per setting</span></figcaption>
<div class="benchmark-legend"><span class="is-off">Metrics and logs off</span><span class="is-on">Metrics and logs on</span></div>
<div class="benchmark-grid">
<section class="benchmark-card" aria-label="HTTP throughput in requests per second">
<header><h3>HTTP throughput</h3><span>req/s</span></header>
{bar_pair(stats, "requests_per_second", throughput, 1)}
{axis(throughput)}
</section>
<section class="benchmark-card" aria-label="Peak sampled server RSS in MiB">
<header><h3>Peak server RSS</h3><span>MiB</span></header>
{bar_pair(stats, "rss", memory, 2)}
{axis(memory)}
</section>
<section class="benchmark-card benchmark-latency" aria-label="Operation latency in milliseconds">
<header><h3>Operation latency</h3><span>ms</span></header>
{percentiles}
{axis(latency)}
</section>
</div>
</figure>'''


def on_page_markdown(markdown, *, page, config, files):
    if page.file.src_uri == "performance.md":
        return markdown.replace(TABLE, table(summaries()))


def on_page_content(html, *, page, config, files):
    if page.file.src_uri == "performance.md":
        return html.replace(FIGURE, chart(summaries()))
