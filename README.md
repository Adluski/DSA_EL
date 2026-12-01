# Machine Event Log Index

This C11 project answers questions such as “How many events of type X occurred between A and B?” Each input record contains a timestamp and an event type. Records are sorted by time. The PGM-index locates the time window and the wavelet tree counts matching types inside it. The console can also find the first matching event after a given time.

The shared implementation lives in `index/`. The `examples/`, `tests/` and `benchmarks/` directories exercise the same headers as the app. The benchmarks compare indexed queries with alternatives including scanning the records.

From the project root, run `make menu` for the console or `./run_demo.sh` for both demonstrations and the sanitizer-backed test suites. Run `make bench` for the performance benchmarks.

## Interactive app

    make -C app menu    # text console, no extra libraries

The console has a live dataset dashboard and type histogram, paginated record
browsing, defaults on every prompt (press Enter to accept), and shortcuts:
`t` type, `g` generate, `v` view, `c` count, `f` first, `l` load, `q` quit.

    make gui    # launch Event Atlas

The desktop explorer opens the bundled BGL sample. Click a bar to inspect an event type, filter the chart to the last hour or day of the log, generate a dataset, or drop a two-column numeric log file onto the window. On macOS the build uses raylib and pkg-config from Homebrew. On Linux it uses the raylib bundle described in app/Makefile.

## Real data (Loghub BGL 2k sample)

Source: BGL 2k sample from Loghub,
https://raw.githubusercontent.com/logpai/loghub/master/BGL/BGL_2k.log_structured.csv
(saved as `data/loghub/BGL_2k.log_structured.csv`).

    gcc -std=c11 -Wall -Wextra -O2 -o tools/build/loghub_convert tools/loghub_convert.c
    tools/build/loghub_convert data/loghub/BGL_2k.log_structured.csv \
        data/loghub/bgl_records.txt data/loghub/bgl_types.txt

Each line becomes one record `time type`: time = the Unix `Timestamp` (seconds),
type = its `EventTemplate`; the 31 most frequent templates are types 0..30,
all others are type 31 ("other"). `bgl_types.txt` lists type -> count, template.
Load `bgl_records.txt` with option 6 in `app/menu` or by dropping it onto the desktop window.

Citation: Zhu, J., et al. (2023). Loghub: A Large Collection of System Log
Datasets for AI-driven Log Analytics. ISSRE.

## Live website logs (`live/`)

A dummy shop whose traffic is logged into the index while it runs. Python
standard library only; the C index is loaded with `ctypes` from `live/liveindex.so`.

    make -C live run

Then open http://localhost:8080 (the shop) and http://localhost:8080/dashboard.

- Every shop request, and every request from the built-in visitor simulator
  (100 events/s, `python3 server.py --rate N`), adds one record: time in ms since
  start and an event type 0..31 (`live/www/events.json`; 16..31 are errors).
  Records also go to `live/logs/access.log`. Dashboard traffic is not logged.
- `live/liveindex.c`: older records are in the PGM-index + wavelet tree, the newest
  (under 4096) in a buffer scanned directly; a full buffer rebuilds the index.
- The dashboard shows the live feed, errors per type over the last 60 s, and a
  query form that checks the C index answer against brute force.
  "Start outage" makes product and checkout requests fail with
  `DB_TIMEOUT_500` / `SLOW_RESPONSE` for 60 s.
- At startup 2,000,000 past records (7 days, about 5% errors) are preloaded
  before the live clock, so queries show the index against brute force at
  scale (`--preload N`, `--history-days D`; `--preload 0` for none). Query
  times on the dashboard are measured inside C.
- `make -C live test` (sanitizers) and `make -C live bench` (rebuild time).
