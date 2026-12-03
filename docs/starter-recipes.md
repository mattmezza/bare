---
description: Run a bearer-protected SQLite API or an HTML app with htmx, Tailwind and Alpine.
---

# REST API and Webmaster starters

Set up the [CLI](quickstart.md#scaffold-from-a-checkout) in your current shell, then choose a project directory.

## REST API

This starter keeps the accepted JSON fields in `contracts.json` and the handlers in `routes.c`. It exposes a small notes resource with GET and PUT. All notes share a deployment credential. Use your application's own account or tenant policy when different callers should have different access.

```sh
bare new inventory --starter rest-api
cd inventory
bare test
./build/app migrate apply
umask 077
test -s build/dev-api-key || openssl rand -hex 32 > build/dev-api-key
export BARE_API_KEY="$(cat build/dev-api-key)"
bare dev
```

In a second terminal in the same project, read the key and send a note.

```sh
url=http://127.0.0.1:8080
BARE_API_KEY="$(cat build/dev-api-key)"
curl -fsS -X PUT "$url/api/notes/first" \
  -H "Authorization: Bearer $BARE_API_KEY" -H "Origin: $url" \
  -H 'Content-Type: application/json' --data '{"title":"Stock the shelves"}'
curl -fsS "$url/api/notes/first" -H "Authorization: Bearer $BARE_API_KEY"
curl -fsS "$url/openapi.json"
```

PUT creates or replaces the note at that ID. Both calls return its ID and title. Try a blank title to see a 422 field error. A request with no valid bearer credential returns 401. Inspect the declared route with `bare explain route PUT '/api/notes/{id}' --json`.

[REST handler](../starters/rest-api/routes.c) · [Input contracts](validation.md)

## Webmaster

This starter reads a message from SQLite and renders a full page or an htmx fragment. Alpine manages the disclosure below the message in the browser. CSS and the scripts are served from the app itself.

```sh
bare new studio --starter webmaster
cd studio
bare test
./build/app migrate apply
bare dev
```

Open `http://127.0.0.1:8080/`. Select **Refresh from SQLite** to replace the message fragment. Open **How this page works** to try the Alpine interaction. Edit `templates/welcome.html` and save to see the browser refresh. Customize utility classes in the templates or edit `assets/app.css` to extend the Tailwind input.

[Webmaster handler](../starters/webmaster/routes.c) · [HTML and htmx](html.md) · [Alpine CSP build](https://www.alpinejs.dev/advanced/csp)
