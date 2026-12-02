# Build and publish the documentation

The documentation sources are in `docs/`. The MkDocs configuration defines navigation and checks links during the build.

```sh
python3 -m venv build/docs-env
build/docs-env/bin/python -m pip install --require-hashes -r tools/docs-requirements.txt
build/docs-env/bin/python -m mkdocs build --strict
python3 tools/check_docs.py build/docs
build/docs-env/bin/python -m mkdocs serve
```

Open http://127.0.0.1:8000. Static output is written to `build/docs`.

When the GitHub repository is ready, choose **Settings → Pages → Build and deployment → Source → GitHub Actions**. The Documentation workflow builds on pull requests and deploys from `main`. It takes the site address from GitHub Pages and anchors C source and example links to the revision that built the site. Local builds link source to `main` unless you set `BARE_DOCS_REF`. The current theme is in [docs_theme](../docs_theme). [GitHub Pages setup](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages)

The public site for bare is [matteo.merola.co/bare](https://matteo.merola.co/bare/). To configure the same source with GitHub CLI on a new repository, run `gh api --method POST repos/OWNER/REPOSITORY/pages -f build_type=workflow` after pushing the default branch. Then run `gh workflow run docs.yml --ref main`.

## Plain text and link previews

The build produces `llms.txt` as a guide index and `llms-full.txt` as a single file containing all the guides. The singular `llm.txt` and `llm-full.txt` addresses serve the same content. Each guide has an `index.html.md` URL with its Markdown and fenced code. The generator uses the same sources and navigation as the HTML build. [LLM text proposal](https://llmstxt.org/)

Set `description` in a guide's Markdown metadata for its search and sharing description. Open Graph uses the guide title, canonical URL and the generated 1200×630 sharing image. Syntax highlighting is produced during the build. The code copy control uses the browser clipboard API. [Open Graph protocol](https://ogp.me/)

The site serves Geist and Geist Mono as local variable WOFF2 files. The two fonts, original license and pinned package details are in [the font directory](assets/fonts/SOURCE.txt). The [SVG mark](assets/bare-mark.svg) supplies the header, favicon and layered hero. To regenerate the sharing image and README banner from the same palette, install Chromium through Playwright and use ImageMagick 7 to export the screenshots.

```sh
npm --prefix tools/browser ci --no-audit --no-fund
tools/browser/node_modules/.bin/playwright install chromium
node tools/browser/docs-card.mjs
```
