# Changelog

## 1.1.0 - 2026-12-13

- CUDA host scheduling: new option `--sched auto|spin|yield|blocking` (thanks to a community tester). `auto` (default)
  measures blocking and spin with the solver instances, per card model, and keeps the best; spin is used only when the
  CPU has a core for each solver thread. Measured by users: RTX 5060 Ti ~600 -> ~745 Sol/s, RTX 5070 Ti ~1,300 Sol/s.
- `tcashminer_tune.txt` now stores scheduling and instances (`spin:2`, `blocking:4`); a 1.0.0 file is measured again.
- The GPU line at start shows the scheduling. README: Linux troubleshooting (memory or core clocks locked low).

## 1.0.0 - 2026-12-13

First public release.

- Equihash (200,9) with TCASH's BLAKE3 list hash; every solution checked on the CPU before it is sent.
- Pool mining (stratum, Zcash style, failover) and solo mining on a TCASH node (getblocktemplate / submitblock).
- All GPUs in one process; GPU numbers follow nvidia-smi (PCI bus order).
- No CUDA toolkit needed: CUDA driver API, kernels precompiled for sm_50 to sm_120 plus PTX for newer GPUs.
- Card detection at start (name, compute capability, SMs, memory), BLAKE3 self-check on each card, automatic
  number of solver instances per GPU (measured once per card model, cached in tcashminer_tune.txt).
- JSON status file and HiveOS package (h-manifest, h-config, h-run, h-stats).
- Windows x64, Linux x86-64 (glibc 2.17 or newer), HiveOS.
