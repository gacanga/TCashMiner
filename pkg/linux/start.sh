#!/usr/bin/env bash
# TCashMiner - start (restarts the miner if it stops). Usage: ./start.sh [config file]   (default tcashminer.conf)
cd "$(dirname "$(readlink -f "$0")")" || exit 1
CONF="${1:-tcashminer.conf}"
export CUDA_DEVICE_ORDER=PCI_BUS_ID
while true; do
  ./tcashminer --config "$CONF"
  echo "tcashminer stopped (code $?), restarting in 10 s (Ctrl+C to quit)"
  sleep 10
done
