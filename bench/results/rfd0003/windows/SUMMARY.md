# Scheduler benchmark: ac3e1890

ac3e1890: 2 block · AMD Ryzen Threadripper 2990WX 32-Core Processor

## CPU-bound (32 Isolates)

| workers | ac3e1890 calls/s |
|---:|---:|
| 1 | 774 (1.0×) |
| 2 | 2,168 (2.8×) |
| 4 | 3,856 (5.0×) |
| 8 | 5,392 (7.0×) |
| 16 | 9,074 (11.7×) |

## No-op calls (64 Isolates), calls/s (p99)

Host blocks:

| in flight | commit | 1 w | 2 w | 4 w | 8 w | 16 w |
|---:|---|---:|---:|---:|---:|---:|
| 1 | ac3e1890 | 52k (0.24 ms) | 108k (0.04 ms) | 79k (0.05 ms) | 105k (0.04 ms) | 138k (0.04 ms) |
| 16 | ac3e1890 | 86k (0.62 ms) | 202k (0.14 ms) | 181k (0.29 ms) | 142k (0.18 ms) | 150k (0.25 ms) |
| 64 | ac3e1890 | 17k (45.28 ms) | 183k (0.53 ms) | 156k (0.56 ms) | 144k (0.65 ms) | 155k (0.58 ms) |
| 256 | ac3e1890 | 18k (27.59 ms) | 188k (1.74 ms) | 171k (1.76 ms) | 188k (1.67 ms) | 150k (2.45 ms) |

## Timers (16 workers, 10 ms period)

| Isolates | commit | mean late | max late | ticks lost | cores busy |
|---:|---|---:|---:|---:|---:|
| 100 | ac3e1890 | 0.58 ms | 4.16 ms | 6% | 0.10 |
| 1000 | ac3e1890 | 0.63 ms | 10.63 ms | 6% | 1.10 |

## Cross-Isolate ping-pong (16 workers), round trips/s (cores busy)

| pairs | ac3e1890 |
|---:|---:|
| 1 | 121,307 (1.0) |
| 2 | 262,640 (1.8) |
| 4 | 451,118 (3.6) |
| 8 | 841,960 (7.2) |
