"""Point checked-out source links at the GitHub revision for Pages builds."""
from pathlib import Path
import re
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[1]
LINK = re.compile(r"\[([^\]\n]+)\]\((\.\./[^\s)]+)\)")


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
