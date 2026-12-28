# TachyonVM benchmark results

Hypervisor.framework • 512 MiB • 1 vCPU

Each monitor ran 3 rounds. The tables show medians across 33 samples per monitor, except for first pauses and sizes, which use one sample per round. Lower is better.

## Snapshot and restore

| Measure | TachyonVM | BloodVM | BloodVM ÷ TachyonVM |
| --- | ---: | ---: | ---: |
| Full snapshot to a new file | 9.49 ms | 132.12 ms | 13.92× |
| Overwrite an existing file | 9.70 ms | 89.50 ms | 9.23× |
| New file allocation | 35.38 MiB | 115.34 MiB | 3.26× |
| Allocation after overwrite | 35.38 MiB | 512.00 MiB | 14.47× |
| Load acknowledgement | 1.20 ms | 5.37 ms | 4.48× |
| Load to first guest reply | 2.86 ms | 5.96 ms | 2.08× |
| 800 scattered accesses | 1.34 ms | 1.96 ms | 1.46× |
| Write 16 MiB of old memory | 1.86 ms | 3.05 ms | 1.64× |
| First write to 256 MiB of free memory | 59.54 ms | 77.86 ms | 1.31× |

The load acknowledgement precedes the guest reply. The two times overlap. Allocation uses the final fresh and overwritten memory files in each round. TachyonVM includes CPU and device state in the same file. BloodVM has a separate state file of about 126 KiB, excluded here.

## Busy Linux guest

Each cell shows TachyonVM followed by BloodVM, in milliseconds. Both guests filled 200 MiB and wrote to a 64 MiB window. The guest only reports gaps of at least 0.5 ms. A zero in the raw data means no gap reached that threshold.

| Writes per ms | First pause | Later pause | Worst later pause | Later total time |
| --- | ---: | ---: | ---: | ---: |
| 0 | 0.912 / 129.973 | &lt;0.500 / 101.004 | &lt;0.500 / 116.946 | 39.98 / 103.41 |
| 5 | 0.932 / 127.842 | &lt;0.500 / 102.075 | 0.525 / 301.676 | 40.35 / 104.38 |
| Maximum | 0.785 / 128.870 | &lt;0.500 / 102.310 | &lt;0.500 / 111.509 | 41.19 / 104.58 |

TachyonVM uses copy-on-write during the live save. BloodVM uses its macOS Full path. Its KVM-only prepare mode is unavailable here. Total time includes the file write and sync, which can continue after the guest resumes.

## Verification

All 27 additional live snapshots and 3 paused snapshots matched the full 512 MiB of RAM and the captured CPU and device bytes. The live checks counted 149,999 changed 4 KiB pages across the running originals. All 9 busy guest restore probes resumed and reported an induced pause.

The [method and limits](../README.md) explain how these runs differ from the published KVM measurements.

Raw samples and binary hashes are in [round 1](round-1.json), [round 2](round-2.json), [round 3](round-3.json).
