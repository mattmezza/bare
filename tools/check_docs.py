"""Check the HTML and plain-text artifacts that Pages will publish."""
import argparse
from html.parser import HTMLParser
from pathlib import Path
import re
from urllib.parse import urljoin, urlsplit


class Head(HTMLParser):
    def __init__(self, path):
        super().__init__()
        self.link = {}
        self.meta = {}
        self.feed(path.read_text(encoding="utf-8"))

    def handle_starttag(self, tag, attributes):
        attributes = dict(attributes)
        if tag == "link" and "rel" in attributes:
            self.link[attributes["rel"]] = attributes.get("href")
        if tag == "meta" and "property" in attributes:
            self.meta[attributes["property"]] = attributes.get("content")


def check(site):
    home = Head(site / "index.html")
    base = home.link["canonical"]
    assert urlsplit(base).scheme in {"http", "https"} and base.endswith("/")
    index = (site / "llms.txt").read_text(encoding="utf-8")
    full = (site / "llms-full.txt").read_text(encoding="utf-8")
    assert index.startswith("# bare\n> ") and "## Build" in index
    examples = index.split("\n## Examples\n", 1)[1].split("\n## ", 1)[0]
    for guide in ("starter-recipes", "team-starter", "issue-editor", "crud", "team-files", "team-operations"):
        assert f"/{guide}/index.html.md" in examples, guide
    assert (site / "llm.txt").read_text(encoding="utf-8") == index
    assert (site / "llm-full.txt").read_text(encoding="utf-8") == full
    pages = re.findall(r"^\- \[.+?\]\((.+?\.html\.md)\): ", index, re.MULTILINE)
    assert len(pages) >= 10 and len(set(pages)) == len(pages)
    for url in pages:
        assert url.startswith(base), url
        relative = url[len(base):]
        raw = (site / relative).read_text(encoding="utf-8")
        assert raw.strip() and raw.strip() in full, relative
        assert "../starters/" not in raw, relative
        html = site / relative.removesuffix(".md")
        head = Head(html)
        assert head.meta["og:url"] == head.link["canonical"], html
        assert head.meta["og:image"] == urljoin(base, "assets/social-card.jpg"), html
        assert head.meta["og:title"] and head.meta["og:description"], html
        assert urljoin(head.link["canonical"], head.link["alternate"]) == url, html
    assert (site / "assets/social-card.jpg").read_bytes().startswith(b"\xff\xd8")
    assert (site / "assets/bare-mark.svg").read_text(encoding="utf-8").startswith("<svg")
    for font in ("geist.woff2", "geist-mono.woff2"):
        assert (site / "assets/fonts" / font).read_bytes().startswith(b"wOF2")
    assert "SIL OPEN FONT LICENSE" in (site / "assets/fonts/OFL.txt").read_text(encoding="utf-8")
    benchmark = (site / "performance/index.html").read_text(encoding="utf-8")
    assert 'id="observability-chart"' in benchmark and "Peak sampled server RSS" in benchmark
    benchmark_markdown = (site / "performance/index.html.md").read_text(encoding="utf-8")
    assert "| Metric | Metrics and logs off | Metrics and logs on |" in benchmark_markdown
    print(f"Checked sharing metadata and Markdown for {len(pages)} documentation pages.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("site", type=Path)
    check(parser.parse_args().site)
