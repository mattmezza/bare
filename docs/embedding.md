# Embed a bare server

Build the runnable example in the framework checkout:

```sh
make
export BARE_EMBED_TOKEN="$(openssl rand -hex 32)"
./build/embedded
```

In another terminal with the same token, use the server's printed address:

```sh
address=127.0.0.1:PORT
curl -H "Authorization: Bearer $BARE_EMBED_TOKEN" "http://$address/"
curl -X POST -H "Authorization: Bearer $BARE_EMBED_TOKEN" \
  -H "Origin: http://$address" "http://$address/update"
```

## Host threads and lifetimes

Call `bare_server_start` from the host when its routes, app data and dispatcher are initialized. Workers handle HTTP and return their responses. A host dispatcher places accepted tasks in a bounded queue on the host thread. For CUI, wake the GUI loop and service the queue there.

Start closing with `bare_server_stop`. If it returns `BARE_DEADLINE`, keep host data alive, pump accepted tasks and retry. After a successful stop, call `bare_server_destroy` and release the host state. Applications that expose desktop operations over a network should use a separate least-privilege web process and a narrow, authenticated local interface.

The canonical host is [examples/embedded/main.c](../examples/embedded/main.c). `make test` also covers separate server instances and host dispatch while a request is in flight.
