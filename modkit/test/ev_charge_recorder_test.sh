#!/usr/bin/env bash
#
# ev_charge_recorder_test.sh — host test for EvDataFeed, EvChargeRecorder,
# EvChargeLog and EvFileWorker (no car, no stock classes, no root). Needs a JDK and the ECJ jar, see
# modkit/build_ev_feed.sh; compiled with the same flags as for the car.
#
#   modkit/test/ev_charge_recorder_test.sh
#   modkit/test/ev_charge_recorder_test.sh replay <csv> <temp_c|NA> <out.log> [runs]
#
# replay feeds lines "t_s,energy_kwh,max_kwh,mode,state,current_a" to the
# recorder and appends what it records to <out.log>, which then is what
# evroute.so reads: evcharge.log and a last line Z1. An empty field means not
# available, other lines are skipped. The charge ends after the last line. runs
# repeats it that many times, each as a session of its own.
# ECJ=<path> selects another compiler jar.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
ECJ="${ECJ:-$HOME/.cache/ecj-3.20.0.jar}"
SRC="$REPO/lsd/de/audi/app/terminalmode/smartphone/androidauto2/nav"
T="$HERE/ev_charge_recorder"
TEST=de.audi.app.terminalmode.smartphone.androidauto2.nav

[[ -f "$ECJ" ]] || { echo "error: ECJ jar not found: $ECJ" >&2; exit 1; }
WORK="$(mktemp -d)"; trap 'rm -rf "$WORK"' EXIT
compile() {   # <classpath> <out dir> <source or source folder> ...
    local cp="$1" out="$2"; shift 2
    java -jar "$ECJ" -1.4 -source 1.4 -target 1.4 -g:lines,source -nowarn -cp "$cp" -d "$out" "$@"
}
mkdir -p "$WORK/rec" "$WORK/rectest"
compile "$WORK/rec" "$WORK/rec" "$SRC/EvChargeRecorder.java" "$SRC/EvChargeLog.java" "$SRC/EvFileWorker.java" "$SRC/EvFiles.java"
compile "$WORK/rec" "$WORK/rectest" "$T/EvChargeRecorderTest.java" "$T/EvFileWorkerTest.java"

if [[ "${1:-}" == replay ]]; then
    [[ $# -eq 4 || $# -eq 5 ]] || { echo "usage: $0 replay <csv> <temp_c|NA> <out.log> [runs]" >&2; exit 2; }
    java -cp "$WORK/rec:$WORK/rectest" $TEST.EvChargeRecorderTest "$@"
    exit
fi
[[ $# -eq 0 ]] || { echo "usage: $0 [replay <csv> <temp_c|NA> <out.log> [runs]]" >&2; exit 2; }

fails=0
echo "### EvChargeRecorder"
mkdir -p "$WORK/files"
java -cp "$WORK/rec:$WORK/rectest" $TEST.EvChargeRecorderTest "$WORK/files" || fails=$((fails + 1))
echo "### EvFileWorker"
java -cp "$WORK/rec:$WORK/rectest" $TEST.EvFileWorkerTest "$WORK/files" || fails=$((fails + 1))

# the same classes with something missing: a class, or no thread to be had
P="${TEST//.//}"
cp -R "$WORK/rec" "$WORK/norecorder_rec"; rm "$WORK/norecorder_rec/$P/EvChargeRecorder.class"
cp -R "$WORK/rec" "$WORK/noworker_rec"; rm "$WORK/noworker_rec/$P/EvFileWorker.class"
cp -R "$WORK/rec" "$WORK/nothread_rec"
mkdir -p "$WORK/nothread_src"
sed 's/^        t\.start();$/        throw new OutOfMemoryError("no thread");/' "$SRC/EvFileWorker.java" > "$WORK/nothread_src/EvFileWorker.java"
grep -q 'no thread' "$WORK/nothread_src/EvFileWorker.java" || { echo "FAIL t.start() not found"; fails=$((fails + 1)); }
compile "$WORK/rec" "$WORK/nothread_rec" "$WORK/nothread_src/EvFileWorker.java"

mkdir -p "$WORK/stubs" "$WORK/fakes" "$WORK/kombi" "$WORK/kombi_other"
compile "$WORK" "$WORK/stubs" "$HERE/../ev_feed_stubs"
compile "$WORK/stubs" "$WORK/fakes" "$T/fakes"
compile "$WORK/stubs" "$WORK/kombi" "$T/fakes_kombi"
compile "$WORK/stubs" "$WORK/kombi_other" "$T/fakes_kombi_other"
for scenario in full other missing norecorder noworker nothread; do
    echo "### EvDataFeed: $scenario"
    d="$WORK/$scenario"
    mkdir -p "$d/logs" "$d/classes"
    printf 'interval_s = 10\n' > "$d/evroute.conf"
    sed -e "s#\"/mnt/app/eso/bin/apps/cluster/evroute.conf\"#\"$d/evroute.conf\"#" \
        -e "s#\"/tmp/evdata\"#\"$d/evdata\"#" -e "s#\"/tmp/evcharge\"#\"$d/evcharge\"#" \
        -e "s#\"/mnt/ota/modkit/Logs/#\"$d/logs/#" "$SRC/EvDataFeed.java" > "$d/EvDataFeed.java"
    if grep -nE '"/(mnt|tmp)/' "$d/EvDataFeed.java" | grep -vF "\"$d/"; then
        echo "FAIL a path of the car is left in the test copy"; fails=$((fails + 1)); continue
    fi
    compile "$WORK/stubs:$WORK/rec" "$d/classes" "$d/EvDataFeed.java" "$T/EvDataFeedTest.java"
    cp="$WORK/stubs:$WORK/fakes:$d/classes"
    case $scenario in
        full)    cp="$cp:$WORK/rec:$WORK/kombi" ;;
        other)   cp="$cp:$WORK/rec:$WORK/kombi_other" ;;
        missing) cp="$cp:$WORK/rec" ;;
        no*)     cp="$cp:$WORK/${scenario}_rec:$WORK/kombi" ;;
    esac
    java -cp "$cp" $TEST.EvDataFeedTest "$d" "$scenario" || fails=$((fails + 1))
done
[[ $fails -eq 0 ]] && echo "### all passed" || { echo "### FAILED"; exit 1; }
