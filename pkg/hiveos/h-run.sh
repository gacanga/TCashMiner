#!/usr/bin/env bash
# TCashMiner - started by HiveOS (inside the miner screen session)
cd "$(dirname "$(readlink -f "$0")")" || exit 1
. ./h-manifest.conf
mkdir -p /run/tcashminer "$(dirname "$CUSTOM_LOG_BASENAME")"
chmod +x tcashminer *.sh 2>/dev/null
[[ -f $CUSTOM_CONFIG_FILENAME ]] || ./h-config.sh
export CUDA_DEVICE_ORDER=PCI_BUS_ID
exec ./tcashminer --config "$CUSTOM_CONFIG_FILENAME"
