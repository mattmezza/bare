# Build and publish the documentation

The documentation sources are in `docs/`. The MkDocs configuration defines navigation and checks links during the build.

```sh
python3 -m venv build/docs-env
build/docs-env/bin/python -m pip install --require-hashes -r tools/docs-requirements.txt
build/docs-env/bin/python -m mkdocs build --strict
build/docs-env/bin/python -m mkdocs serve
```

Open http://127.0.0.1:8000. Static output is written to `build/docs`.

When the GitHub repository is ready, choose **Settings → Pages → Build and deployment → Source → GitHub Actions**. The Documentation workflow builds on pull requests and deploys from `main`. It takes the site address from GitHub Pages and anchors C source and example links to the revision that built the site. In a local build those references print checkout paths. [GitHub Pages setup](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages)

The public site for bare is [mattmezza.github.io/bare](https://mattmezza.github.io/bare/). To configure the same source with GitHub CLI on a new repository, run `gh api --method POST repos/OWNER/REPOSITORY/pages -f build_type=workflow` after pushing the default branch. Then run `gh workflow run docs.yml --ref main`.
