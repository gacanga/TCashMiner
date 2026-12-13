#!/usr/bin/env bash
# Sol/s benchmark (60 s) on every GPU.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./tcashminer --bench 60 "$@"
