#!/usr/bin/env bash
# TCashMiner - HiveOS stats (sourced by the Hive agent): sets $khs (total, thousands of Sol/s) and $stats (JSON)
TC_STATUS=/run/tcashminer/status.json
TC_EMPTY='{"hs":[],"hs_units":"hs","temp":[],"fan":[],"uptime":0,"ver":"1.0.0","ar":[0,0],"algo":"equihash200_9","bus_numbers":[]}'
khs=0
stats=$TC_EMPTY
if [[ -f $TC_STATUS ]] && (( $(date +%s) - $(stat -c %Y "$TC_STATUS") < 120 )); then
  tc_gs="${gpu_stats:-$(cat /run/hive/gpu-stats.json 2>/dev/null)}"
  mapfile -t tc_busids < <(jq -r '.busids[]?' <<< "$tc_gs" 2>/dev/null)
  mapfile -t tc_temps < <(jq -r '.temp[]?' <<< "$tc_gs" 2>/dev/null)
  mapfile -t tc_fans < <(jq -r '.fan[]?' <<< "$tc_gs" 2>/dev/null)
  tc_hs=() tc_t=() tc_f=() tc_bus=()
  while IFS=$'\t' read -r tc_b tc_v; do
    [[ -z $tc_b ]] && continue
    tc_short=${tc_b#*:}; tc_short=${tc_short,,}          # 0000:06:00.0 -> 06:00.0
    tc_tt=0; tc_ff=0
    for tc_i in "${!tc_busids[@]}"; do
      if [[ ${tc_busids[$tc_i],,} == "$tc_short" ]]; then tc_tt=${tc_temps[$tc_i]:-0}; tc_ff=${tc_fans[$tc_i]:-0}; fi
    done
    tc_hs+=("$tc_v"); tc_t+=("$tc_tt"); tc_f+=("$tc_ff"); tc_bus+=("$((16#${tc_short%%:*}))")
  done < <(jq -r '.devices[]? | [.bus, (.sols * 100 | floor) / 100] | @tsv' "$TC_STATUS" 2>/dev/null)
  khs=$(jq -r '((.total // 0) / 1000)' "$TC_STATUS" 2>/dev/null)
  [[ -z $khs || $khs == null ]] && khs=0
  tc_join() { local IFS=,; echo "[$*]"; }
  stats=$(jq -nc \
    --argjson hs "$(tc_join "${tc_hs[@]}")" \
    --argjson temp "$(tc_join "${tc_t[@]}")" \
    --argjson fan "$(tc_join "${tc_f[@]}")" \
    --argjson bus "$(tc_join "${tc_bus[@]}")" \
    --argjson up "$(jq -r '.uptime // 0' "$TC_STATUS")" \
    --argjson acc "$(jq -r '(.accepted // 0) + (.blocks // 0)' "$TC_STATUS")" \
    --argjson rej "$(jq -r '.rejected // 0' "$TC_STATUS")" \
    '{hs: $hs, hs_units: "hs", temp: $temp, fan: $fan, uptime: $up, ver: "1.0.0", ar: [$acc, $rej], algo: "equihash200_9", bus_numbers: $bus}')
fi
[[ -z $stats ]] && stats=$TC_EMPTY
