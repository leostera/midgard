# Scheduler benchmark: b755b875

b755b875: 2 block · AMD Ryzen Threadripper 2990WX 32-Core Processor

## CPU-bound (64 Isolates)

| workers | b755b875 calls/s |
|---:|---:|
| 1 | 1,275 (1.0×) |
| 2 | 3,383 (2.7×) |
| 4 | 6,584 (5.2×) |
| 8 | 12,702 (10.0×) |
| 16 | 20,584 (16.1×) |
| 32 | 31,502 (24.7×) |

## No-op calls (64 Isolates), calls/s (p99)

Host blocks:

| in flight | commit | 1 w | 2 w | 4 w | 8 w | 16 w | 32 w |
|---:|---|---:|---:|---:|---:|---:|---:|
| 1 | b755b875 | 53k (0.02 ms) | 74k (0.02 ms) | 112k (0.02 ms) | 74k (0.02 ms) | 95k (0.02 ms) | 96k (0.02 ms) |
| 16 | b755b875 | 93k (0.22 ms) | 142k (0.13 ms) | 346k (0.06 ms) | 187k (0.17 ms) | 247k (0.10 ms) | 259k (0.09 ms) |
| 64 | b755b875 | 119k (0.72 ms) | 158k (0.53 ms) | 179k (0.46 ms) | 175k (0.65 ms) | 115k (1.21 ms) | 230k (0.35 ms) |
| 256 | b755b875 | 103k (4.09 ms) | 154k (1.95 ms) | 169k (2.03 ms) | 177k (2.09 ms) | 122k (3.48 ms) | 293k (1.31 ms) |

## Timers (32 workers, 10 ms period)

| Isolates | commit | mean late | max late | ticks lost | cores busy |
|---:|---|---:|---:|---:|---:|
| 100 | b755b875 | 0.28 ms | 0.68 ms | 3% | 0.09 |
| 1000 | b755b875 | 0.24 ms | 1.96 ms | 3% | 0.96 |

## Cross-Isolate ping-pong (32 workers), round trips/s (cores busy)

| pairs | b755b875 |
|---:|---:|
| 1 | 252,822 (1.0) |
| 2 | 331,640 (1.9) |
| 4 | 504,632 (3.4) |
| 8 | 798,594 (6.7) |
