#!/usr/bin/env bash
# Checks the CPU code and every GPU against the official TCASH vectors.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./tcashminer --test "$@"
