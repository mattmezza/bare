# Embedding bare

Build the canonical host in [examples/embedded/main.c](../../../examples/embedded/main.c) using `make test`. Keep the `bare_app`, route declarations and callback contexts alive until `bare_server_stop` returns `BARE_OK`. Call `bare_server_destroy` after successful stop.

```sh
export BARE_EMBED_TOKEN="$(openssl rand -hex 32)"
./build/embedded
```

Use the printed address in another shell with the same token.

```sh
address=127.0.0.1:PORT
curl -H "Authorization: Bearer $BARE_EMBED_TOKEN" "http://$address/"
curl -X POST -H "Authorization: Bearer $BARE_EMBED_TOKEN" \
  -H "Origin: http://$address" "http://$address/update"
```

For CUI integration, call `bare_server_start` from the host after its state is ready. Use a bounded queue in `dispatch_to_host` and wake the existing CUI event loop. Drain accepted callbacks from that loop on the UI thread. On shutdown, keep pumping the queue and retry `bare_server_stop` after a deadline result. Free GUI state once server stop succeeds.

Deploy remotely exposed web operations in a separate least-privilege process. A desktop host that provides data or operations to that process needs a narrow authenticated local IPC interface. In-process handlers share the host address space.
