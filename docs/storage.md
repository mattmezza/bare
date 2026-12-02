# SQLite and background jobs

Open a pool with `bare_db_open`. A read or write transaction belongs to the caller until commit or rollback. Use bound values for SQL placeholders. File-backed handles for the same SQLite file share writer admission inside the process. SQLite coordinates with other processes.

```sh
./build/app migrate status
./build/app migrate plan
./build/app backup pre-change.db
./build/app migrate apply
./build/app checkpoint
```

An applied migration and its checksum enter the ledger in one transaction. Make changes in a new ordered migration. SQLite WAL needs local storage. Keep transactions brief and finish network or mail work outside the write lock.

The team starter uses four database connections for four request workers, and one for maintenance commands and the standalone worker. `BARE_DB_CACHE_KIB` sets the suggested SQLite page-cache size per connection. It defaults to 512 KiB. Set it to `0` to use SQLite's default. Use your query mix to measure the tradeoff. [Performance and memory](performance.md)

## Enqueue in the commit

Enqueue with `bare_job_enqueue` on your business transaction. A committed edit and its queued event therefore appear together. Jobs can be delivered more than once, including when a process dies after the delivery but before acknowledgement. Use the job ID as a durable idempotency key when your integration supports one. Keep the selected locale in the job.

```sh
install -d -m 700 mail
BARE_MAIL_DIR="$PWD/mail" ./build/app worker --once
./build/app jobs
```

See [deployment recovery](deployment.md#restore-a-pre-migration-snapshot) to restore a live snapshot.
