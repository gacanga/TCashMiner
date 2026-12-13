#!/usr/bin/env bash
# Checks the CPU code and every selected GPU against the official TCASH vectors. Stop the miner first (miner stop).
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./tcashminer --test "$@"
