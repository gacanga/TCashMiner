#!/usr/bin/env bash
# Forgets the measured number of solver instances per GPU model; the next start measures it again (about 1 minute).
cd "$(dirname "$(readlink -f "$0")")" || exit 1
rm -f tcashminer_tune.txt && echo "tcashminer_tune.txt removed: restart the miner (miner restart)"
