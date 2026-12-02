"""Publish revision-pinned source links and plain-text copies of the guides."""
from pathlib import Path, PurePosixPath
import posixpath
import re
from urllib.parse import quote, urljoin, urlsplit

ROOT = Path(__file__).resolve().parents[1]
LINK = re.compile(r"\[([^\]\n]+)\]\((\.\./[^\s)]+)\)")
MARKDOWN_LINK = re.compile(r"\]\(([^\s)]+)\)")
FENCE = re.compile(r"^\s*(`{3,}|~{3,})")


def on_nav(nav, *, config, files):
    del files
    config.extra["_docs_nav"] = nav


def on_page_markdown(markdown, *, page, config, files):
    del files
    directory = Path(page.file.abs_src_path).parent
    docs = ROOT / "docs"

    def link(match):
        text, destination = match.groups()
        path, separator, anchor = destination.partition("#")
        resolved = (directory / path).resolve()
        if resolved.is_relative_to(docs):
            return match.group(0)
        if not resolved.is_relative_to(ROOT) or not resolved.exists():
            raise ValueError(f"{page.file.src_path}: missing source link {destination}")
        if not config.repo_url:
            return f"`{resolved.relative_to(ROOT)}`"
        view = "tree" if resolved.is_dir() else "blob"
        path = quote(resolved.relative_to(ROOT).as_posix())
        revision = quote(config.extra["repo_ref"], safe="")
        target = f"{config.repo_url.rstrip('/')}/{view}/{revision}/{path}"
        return f"[{text}]({target}{separator}{anchor})"

    return LINK.sub(link, markdown)


def text_url(page):
    return page.file.dest_uri + ".md"


def absolute_links(markdown, page, pages, base):
    def replace(match):
        destination = match[1]
        parsed = urlsplit(destination)
        if parsed.scheme or parsed.netloc:
            return match[0]
        if not parsed.path:
            return "](" + urljoin(base, page.url + destination) + ")"
        source = posixpath.normpath(str(PurePosixPath(page.file.src_uri).parent / parsed.path))
        target = pages.get(source)
        if target:
            url = target.url if parsed.fragment else text_url(target)
            if parsed.fragment:
                url += "#" + parsed.fragment
        else:
            url = source
        return "](" + urljoin(base, url) + ")"

    opening = ""
    result = []
    for line in markdown.splitlines():
        marker = FENCE.match(line)
        if marker:
            fence = marker[1]
            if not opening:
                opening = fence
            elif fence[0] == opening[0] and len(fence) >= len(opening):
                opening = ""
            result.append(line)
        else:
            result.append(line if opening else MARKDOWN_LINK.sub(replace, line))
    return "\n".join(result)


def on_post_build(*, config):
    nav = config.extra["_docs_nav"]
    pages = {page.file.src_uri: page for page in nav.pages}
    site = Path(config.site_dir)
    base = config.site_url or "/"
    summary = config.site_description
    index = ["# bare", f"> {summary}", "",
             "Start with the quick start, then open the guides you need.",
             f"[All guides as one text file]({urljoin(base, 'llms-full.txt')})"]
    full = ["# bare", f"> {summary}", "",
            f"[Documentation index]({urljoin(base, 'llms.txt')})"]
    for section in nav:
        index += ["", f"## {section.title if section.children else 'Overview'}", ""]
        for page in section.children or [section]:
            canonical = urljoin(base, page.url)
            markdown = absolute_links(page.markdown, page, pages, base).strip()
            text = site / text_url(page)
            text.write_text(markdown + "\n", encoding="utf-8")
            description = page.meta.get("description", page.title)
            index.append(f"- [{page.title}]({urljoin(base, text_url(page))}): {description}")
            full += ["", "---", "", f"Source: {canonical}", "", markdown]
    for names, content in ((("llms.txt", "llm.txt"), index),
                           (("llms-full.txt", "llm-full.txt"), full)):
        for name in names:
            (site / name).write_text("\n".join(content) + "\n", encoding="utf-8")
