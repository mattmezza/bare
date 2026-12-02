# Build and publish the documentation

The documentation sources are in `docs/`. The MkDocs configuration defines navigation and checks links during the build.

```sh
python3 -m venv build/docs-env
build/docs-env/bin/python -m pip install --require-hashes -r tools/docs-requirements.txt
build/docs-env/bin/python -m mkdocs build --strict
build/docs-env/bin/python -m mkdocs serve
```

Open http://127.0.0.1:8000. Static output is written to `build/docs`.

When the GitHub repository is ready, choose **Settings → Pages → Build and deployment → Source → GitHub Actions**. The Documentation workflow builds on pull requests and deploys from `main`. It uses the repository URL for reference links to C source and examples. In a local build those references print checkout paths. [GitHub Pages setup](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages)
