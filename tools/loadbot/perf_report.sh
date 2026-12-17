#!/usr/bin/env bash
# Usage: perf_report.sh RESULT_DIR TITLE  -> flamegraph.svg, self.txt, children.txt in RESULT_DIR
set -euo pipefail
dir=${1:?dir}; title=${2:-tfs}
FLAMEGRAPH_DIR=${FLAMEGRAPH_DIR:-$HOME/FlameGraph} # https://github.com/brendangregg/FlameGraph
perf=$(ls /usr/lib/linux-tools-*/perf | head -1)
cd "$dir"
"$perf" script -i perf.data 2>/dev/null | "$FLAMEGRAPH_DIR"/stackcollapse-perf.pl > stacks.folded
"$FLAMEGRAPH_DIR"/flamegraph.pl --title "$title" --width 1600 stacks.folded > flamegraph.svg
"$perf" report -i perf.data --no-children --sort symbol --stdio --percent-limit 0.4 2>/dev/null \
    | grep -E "^ +[0-9]" | head -45 > self.txt
"$perf" report -i perf.data --children --sort symbol --stdio --percent-limit 2 -g none 2>/dev/null \
    | grep -E "^ +[0-9]" | head -60 > children.txt
echo "samples=$(wc -l < stacks.folded) stacks"
