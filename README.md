# TCashMiner

No-fee, open-source NVIDIA GPU miner for **TCASH (TCSH)**, Equihash (200,9) with TCASH's BLAKE3 list hash.
Pool and solo mining, all GPUs in one process. Windows, Linux and HiveOS.

[Version française](README.fr.md)

- **0 % developer fee.** Nothing is mined for anyone else.
- **Pool mining** over stratum (Zcash style), for example `pool.tcash.one:3334` (GPU port, 0 % pool fee), with failover.
- **Solo mining** on your own TCASH node (zebrad): `getblocktemplate` / `submitblock`, the reward goes to the node's
  `[mining] miner_address`.
- **Detects the cards and adapts.** At start, each GPU is identified (name, compute capability, SM count, memory),
  the matching kernel image is loaded, a BLAKE3 self-check runs on the card (the miner refuses to mine on a card
  that disagrees with the CPU), then the CUDA scheduling (blocking or spin) and the number of solver instances per
  GPU (1 to 6) are measured once per card model and kept in `tcashminer_tune.txt`.
- **Maxwell (GTX 9xx) to RTX 50xx.** Kernels are precompiled for sm_50, 52, 60, 61, 70, 75, 80, 86, 89, 90, 100, 120,
  plus PTX for newer cards. No CUDA toolkit to install: only the NVIDIA driver (525 or newer; 570 or newer for RTX 50xx).
- Every solution is checked on the CPU before it is sent.
- HiveOS stats (Sol/s, temperature, fan per GPU, accepted / rejected) through a small JSON status file.

## Performance

| GPU | Sol/s per card | Notes |
|---|---|---|
| P104-100 (Pascal, sm_61) | about 370 | 5 cards on a 4-core CPU, 4 instances per card (auto) |
| RTX 5070 Ti (Blackwell, sm_120), stock | 1,130 to 1,235 (blocking), about 1,300 (spin, 2 instances, core ~2,470 MHz) | user reports |
| RTX 5060 Ti (Blackwell, sm_120) | about 600 (blocking), about 745 (spin, 1 instance) | user report |
| RTX 3080 (Ampere, sm_86) | about 540 | user report, 1.0.0 |
| GTX 1660 (Turing, sm_75) | about 250 at 85 W | user report, power limited |

P104-100 measured by us; the other cards were reported by users (thanks for the scheduling finding). Other generations run the same code and are checked at start
by the on-card self-check; results on other cards are welcome (open an issue with the `--bench 60` output).

## Quick start

### Windows

1. Unzip `TCashMiner-1.1.0-windows.zip`.
2. Edit `tcashminer.conf`: put your TCASH address in `user=YOUR_TCASH_ADDRESS.rig1`.
3. Run `start.bat` (it restarts the miner if it stops).

`test.bat` checks the CPU code and every GPU against the official TCASH vectors; `bench.bat` measures Sol/s.

### Linux

```
tar xzf TCashMiner-1.1.0-linux.tar.gz
cd TCashMiner-1.1.0-linux
nano tcashminer.conf          # your TCASH address in user=
./start.sh
```

The binary runs on any x86-64 Linux with glibc 2.17 or newer and the NVIDIA driver (`libcuda.so.1`).

### HiveOS

Flight sheet:

| Field | Value |
|---|---|
| Coin | TCSH |
| Wallet | your TCASH address |
| Miner | Custom |
| Installation URL | `https://github.com/gacanga/TCashMiner/releases/download/v1.1.0/tcashminer-1.1.0.tar.gz` |
| Hash algorithm | equihash200_9 |
| Wallet and worker template | `%WAL%.%WORKER_NAME%` |
| Pool URL | `pool.tcash.one:3334` (several URLs separated by spaces = failover) |
| Pass | `x` |
| Extra config arguments | optional, one `key=value` per line, for example `gpus=0,1` or `instances=4` |

For solo mining in HiveOS, put your node in the Pool URL: `http://NODE_IP:8532`.

Helper scripts in `/hive/miners/custom/tcashminer/`: `test_gpus.sh`, `bench.sh` (stop the miner first with
`miner stop`) and `retune.sh` (measure the instances again on the next start).

## Troubleshooting (Linux)

- **Very low speed and low power** (for example 90 Sol/s at 70 W on an RTX 5070 Ti): a memory clock locked low by a
  setting made for another algorithm divides the speed by about 10, because Equihash 200,9 is memory bound. Reset the
  clocks with `sudo nvidia-smi -rmc` and `sudo nvidia-smi -rgc` (or remove the lock from your overclocking tool).
- A core clock capped for another algorithm (for example 1,800 MHz) costs about 20 %; around 2,450 MHz is better on
  RTX 50xx.
- After changing cards or settings, delete `tcashminer_tune.txt` (or run `retune.sh` on HiveOS) to measure again.

## Solo mining

1. Run a TCASH node (zebrad from tcash-core) that is fully synced.
2. In its `zebrad.toml`:
   ```toml
   [mining]
   miner_address = "YOUR_TCASH_ADDRESS"

   [rpc]
   listen_addr = "127.0.0.1:8532"
   enable_cookie_auth = false
   ```
   With `enable_cookie_auth = true`, give the miner the content of the node's `.cookie` file with `rpcauth=`.
3. Use `tcashminer_solo.conf` (`start_solo.bat` on Windows, `./start.sh tcashminer_solo.conf` on Linux).

The miner asks the node for a new template every 2 seconds and sends every block it finds with `submitblock`.
`solo: BLOCK ACCEPTED height N` in the log means the node took the block. Until the node is synced it answers
"not synced" and the miner waits.

## Options

Every option can be given on the command line (`--key value`) or as a `key=value` line in the configuration file.

| Option | Meaning |
|---|---|
| `-o`, `--pool URL` | stratum URL `stratum+tcp://host:port`; repeat for failover. `http://host:port` = solo on that node |
| `-u`, `--user ADDRESS.RIG` | your TCASH address and worker name (pool mode) |
| `-p`, `--pass X` | pool password, usually `x` |
| `--solo http://host:port` | solo mining on a TCASH node |
| `--rpcauth user:pass` | RPC credentials of the node (cookie authentication) |
| `--gpus 0,1` or `all` | GPUs to use (numbers as in `nvidia-smi`) |
| `--instances N` | solver instances per GPU; `0` = measured automatically (default) |
| `--sched auto\|spin\|yield\|blocking` | CUDA host scheduling: `auto` (default) measures blocking and spin per card model; spin is faster on fast GPUs when the CPU has a core for each solver thread, blocking is better when it does not |
| `--stats S` | seconds between two speed lines (default 60) |
| `--log FILE` | also write the log to FILE |
| `--status-file FILE` | JSON status (Sol/s per GPU and PCI bus, shares, blocks, uptime) written every stats period |
| `--config FILE` | configuration file (default `tcashminer.conf` next to the executable) |
| `--test` | CPU checks (BLAKE3, SHA-256, official vectors) then every GPU against the vectors |
| `--bench [S]` | Sol/s benchmark for S seconds |

## Building from source

See [BUILD.md](BUILD.md).

## License

TCashMiner as a whole is distributed under the **GNU General Public License v3.0** ([LICENSE](LICENSE)), because its
GPU kernels come from djezo's CUDA Equihash solver (nheqminer, GPL-3.0) as adapted by the TCASH developers.
The host code (stratum, solo, checks) is also available under the Apache License 2.0 ([NOTICE](NOTICE)).
Third-party parts and their licenses are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This software is provided as is, without any warranty. Mining uses a lot of power: watch your cards' temperature.
