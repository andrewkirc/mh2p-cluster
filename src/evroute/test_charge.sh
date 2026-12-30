#!/bin/sh
# Replays one real DC charge through the recorder and the curve code (no car needed).
# The recorder part needs java and ~/.cache/ecj-3.20.0.jar.
set -e
cd "$(dirname "$0")"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/test_charge.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined -g -o "$tmp/replay" test_charge_replay.c evroute_core.c
charge=testdata/dc-charge-32F.csv

if ! java -version >/dev/null 2>&1 || [ ! -f "$HOME/.cache/ecj-3.20.0.jar" ]; then
    "$tmp/replay" "$charge"
    echo "recorder part skipped (needs java and ~/.cache/ecj-3.20.0.jar)"
    exit 0
fi

# A 50 kW charger: a steady 125 A from 10 to 80 %, then off long enough for the charge to end.
awk 'BEGIN {
    max = 76.0; kwh = 0.095 * max; t = 0
    print "# simulated 50 kW charger"
    for (i = 0; i < 3; i++) { printf "%d,%.2f,%.2f,0,1,0\n", t, kwh, max; t += 5 }
    while (kwh < 0.805 * max) {
        printf "%d,%.2f,%.2f,5,2,125\n", t, int(kwh * 20 + 0.5) / 20, max
        t += 5; kwh += 50 * 5 / 3600
    }
    for (i = 0; i < 40; i++) { printf "%d,%.2f,%.2f,0,1,0\n", t, kwh, max; t += 5 }
}' > "$tmp/50kw.csv"

# the same charge, 25 % slower
awk -F, -v OFS=, '/^[0-9]/ { $1 = sprintf("%.0f", $1 * 1.25) } { print }' "$charge" > "$tmp/slow.csv"

replay() { ../../modkit/test/ev_charge_recorder_test.sh replay "$@"; }
# the recorder's script may run from another folder: give it full paths
full="$PWD/$charge"
replay "$full" 0 "$tmp/cold2.log" 2
replay "$full" 0 "$tmp/cold1.log" 1
replay "$full" NA "$tmp/na2.log" 2
replay "$tmp/50kw.csv" 25 "$tmp/50kw.log" 2
replay "$tmp/slow.csv" 0 "$tmp/slow2.log" 2
replay "$tmp/slow.csv" 0 "$tmp/slow1.log" 1
# one charge of each speed in one file, the second renumbered so they stay two sessions
awk -F, -v OFS=, '$1 == "Z1" { next } FILENAME == ARGV[2] { $2 += 100 } { print } END { print "Z1" }' \
    "$tmp/cold1.log" "$tmp/slow1.log" > "$tmp/mix.log"
"$tmp/replay" "$charge" "$tmp/cold2.log" "$tmp/cold1.log" "$tmp/na2.log" "$tmp/50kw.log" \
    "$tmp/slow2.log" "$tmp/mix.log"
