# Browser GUI

Live dashboard for the ThreadPool Library.

```bash
make gui                                   # build, start, open http://127.0.0.1:8090
python3 gui/server.py --port 9000 --no-browser
```

- `src/gui_engine.c` (C) runs a real pool from `src/threadpool.c` and answers commands on stdin/stdout.
- `gui/server.py` (Python, standard library only) serves the page and forwards requests to `build/gui_engine`.
- `gui/index.html` shows the workers, the bounded queue, live statistics, a timeline and an event log. It can also run the demos, tests and benchmark.
