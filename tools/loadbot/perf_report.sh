#!/usr/bin/env bash
# Usage: perf_report.sh RESULT_DIR TITLE  -> flamegraph.svg, self.txt, children.txt in RESULT_DIR
set -euo pipefail
dir=${1:?dir}; title=${2:-tfs}
FLAMEGRAPH_DIR=${FLAMEGRAPH_DIR:-$HOME/FlameGraph} # https://github.com/brendangregg/FlameGraph
perf=$(command -v perf || true)
if [[ -z "$perf" ]] || ! "$perf" --version >/dev/null 2>&1; then
    perf=$(ls /usr/lib/linux-tools-*/perf 2>/dev/null | head -1 || true)
fi
[[ -n "$perf" ]] && "$perf" --version >/dev/null 2>&1 || { echo "perf not found" >&2; exit 2; }
[[ -s "$dir/perf.data" ]] || { echo "no perf.data in $dir" >&2; exit 2; }
cd "$dir"
"$perf" script -i perf.data 2>/dev/null | "$FLAMEGRAPH_DIR"/stackcollapse-perf.pl > stacks.folded
"$FLAMEGRAPH_DIR"/flamegraph.pl --title "$title" --width 1600 stacks.folded > flamegraph.svg
"$perf" report -i perf.data --no-children --sort symbol --stdio --percent-limit 0.4 2>/dev/null \
    | awk '/^ +[0-9]/ && n++ < 45' > self.txt # awk reads everything: no SIGPIPE under pipefail
"$perf" report -i perf.data --children --sort symbol --stdio --percent-limit 2 -g none 2>/dev/null \
    | awk '/^ +[0-9]/ && n++ < 60' > children.txt
echo "samples=$(wc -l < stacks.folded) stacks"
