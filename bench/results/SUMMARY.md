# Scheduler baseline: libbeam 00ae577b, Apple M4 Pro

## CPU-bound

| workers | calls/s | speedup | cores busy |
|---:|---:|---:|---:|
| 1 | 565 | 1.0× | 1.0 |
| 2 | 1,208 | 2.1× | 2.0 |
| 4 | 2,255 | 4.0× | 3.6 |
| 8 | 4,015 | 7.1× | 6.6 |
| 12 | 5,299 | 9.4× | 9.6 |

## No-op calls (64 Isolates)

| host wait | in flight | 1 workers | 2 workers | 4 workers | 8 workers | 12 workers |
|---|---:|---:|---:|---:|---:|---:|
| block | 1 | 0.6k (1.72 ms) | 0.7k (1.62 ms) | 0.7k (1.62 ms) | 0.7k (1.66 ms) | 0.7k (1.66 ms) |
| block | 16 | 10k (1.71 ms) | 474k (0.04 ms) | 199k (0.11 ms) | 133k (0.14 ms) | 133k (0.13 ms) |
| block | 64 | 53k (2.07 ms) | 516k (0.13 ms) | 197k (0.40 ms) | 130k (0.52 ms) | 126k (0.53 ms) |
| block | 256 | 295k (2.07 ms) | 475k (0.49 ms) | 201k (1.38 ms) | 128k (1.98 ms) | 128k (2.02 ms) |
| spin | 1 | 69k (0.02 ms) | 59k (0.03 ms) | 59k (0.03 ms) | 60k (0.03 ms) | 59k (0.03 ms) |
| spin | 16 | 327k (0.08 ms) | 482k (0.04 ms) | 202k (0.11 ms) | 129k (0.14 ms) | 131k (0.14 ms) |
| spin | 64 | 360k (0.26 ms) | 516k (0.12 ms) | 200k (0.40 ms) | 127k (0.53 ms) | 126k (0.54 ms) |
| spin | 256 | 340k (1.21 ms) | 482k (0.47 ms) | 191k (1.44 ms) | 126k (1.99 ms) | 123k (2.06 ms) |

Each cell is calls/s (p99 latency).

## Timers (12 workers, 10 ms period)

| Isolates | mean late | max late | ticks lost | cores busy |
|---:|---:|---:|---:|---:|
| 100 | 0.74 ms | 4.00 ms | 7% | 0.8 |
| 1000 | 1.17 ms | 3.55 ms | 11% | 5.3 |

## Cross-Isolate ping-pong (12 workers)

| pairs | round trips/s | per pair | cores busy |
|---:|---:|---:|---:|
| 1 | 79,325 | 79,325 | 1.9 |
| 2 | 58,332 | 29,166 | 2.9 |
| 4 | 37,325 | 9,331 | 5.0 |
| 8 | 71,985 | 8,998 | 7.7 |
