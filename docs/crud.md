---
description: Generate and review an editable workspace resource with SQLite, typed JSON routes, HTML forms and denial tests.
---

# Generate a workspace resource

This guide adds issue labels to a generated team app. A label has a title, an integer rank, and an active flag. The generator writes C, HTML, and a candidate migration so you can review the application policy and data changes in the same diff.

## Generate and review the files

Run this from a [new team app](quickstart.md#scaffold-from-a-checkout).

```sh
bare generate crud issue_label --field title:text:80 --field rank:i64 --field active:bool
```

Open these sources before registering the feature.

| Source | What you can change |
| --- | --- |
| `features/issue_label/resource.c` | Parameterized SQL, transaction boundaries, shared policy and handlers |
| `features/issue_label/routes.inc` | URLs, credential profiles and route contracts |
| `features/issue_label/issue_label_*.html` | Escaped create, read, and edit forms |
| `features/issue_label/model.json` | Fields for drafting later additive migrations |
| `features/issue_label/create.sql.draft` | Schema, foreign keys, and workspace-scoped primary key |
| `features/issue_label/test.py` | Real HTTP tests for authorization, validation and pagination |
| `contracts.json` | Separate form input, JSON input, and response fields |

Members can list and create labels in their own workspace and read labels created by other members of that workspace. The author, an admin, or an owner can update or delete a label. The write transaction rechecks membership and the current author before making changes. Adapt those decisions in the feature service before deploying the resource. If you add private fields, project them out of both the JSON response and the read-only HTML view as needed. [Worked issue policy](issue-editor.md)

## Register the feature and apply the migration

In a fresh starter, `0007` is the next migration. Choose the next unused number if your app already has later migrations.

```sh
cp features/issue_label/create.sql.draft migrations/0007_issue_label.sql
printf '#include "issue_label/routes.inc"\n' >> features/routes.inc
bare test
./build/app migrate plan
./build/app migrate apply
```

Open `/workspaces/demo/issue_label` as a member of the demo workspace. Create a label, edit its rank, and switch Active from Yes to No. The browser sends the form with its session cookie and a CSRF token. With a workspace bearer token, create the same kind of record through the JSON route.

```sh
url=http://127.0.0.1:8080
token=$(./build/app token demo 1)
labels="$url/api/workspaces/demo/issue_label"

curl -fsS "$labels" -H "Authorization: Bearer $token" -H "Origin: $url" \
  -H 'Content-Type: application/json' \
  --data '{"resource_id":"priority","title":"Priority","rank":1,"active":true}'

curl -fsS -X PATCH "$labels/priority" \
  -H "Authorization: Bearer $token" -H "Origin: $url" \
  -H 'Content-Type: application/json' --data '{"active":false}'
```

PATCH changes only the fields supplied. Listing returns workspace and record IDs in order, 25 by default and at most 50. Pass the last ID as `?after=priority` to continue. Read the detail route to get the rest of a record. Inspect the registered input and output contracts, including pagination, in `/openapi.json`.

## Verify authorization and keep editing

```sh
bare explain route PATCH '/api/workspaces/{workspace_id}/issue_label/{resource_id}' --json
python3 features/issue_label/test.py build/app
bare test --profile api
python3 features/issue_label/test.py build/api/app
```

The feature test migrates a temporary database and starts a loopback listener. It verifies all five JSON operations, the author and owner edit rules, and 404 for attempts to reach another workspace. It uses local fixtures and needs no external credentials. Extend it whenever you introduce a product rule.

Use [input contracts](validation.md) to add validation rules. Draft future additive schema changes with `bare schema diff old-model.json features/issue_label/model.json`. The generator creates the source once. Subsequent builds regenerate contract binders and embedded assets under `build/`.

[Browser test source](../tools/browser/crud.mjs) · [Verification workflow](../.github/workflows/verify.yml)
