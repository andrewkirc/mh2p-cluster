#!/bin/ksh
# EvRoute (trial): Apple Maps EV routing over iAP2. GPL-3.0-or-later.
# See src/evroute/README.md and docs/ev-routing/PLAN.md.
#
# OFF unless switched on: only with  ev_routing=1  in Mods/ClusterIntegration/settings.txt.
# Switched on, this copies evroute.so, evroute.conf and the two contracts into the cluster folder;
# the dio_manager wrapper then preloads evroute.so (last, after the other hooks) and EvDataFeed
# starts, both only while evroute.conf is there. Switched off (or the key missing), any copy from
# an earlier run is removed, so CarPlay runs exactly as without it.
# Every file is copied to NAME.new and checked, and only when all four are good they are renamed,
# so an active file is never half written. evroute.conf is renamed last and removed first: without
# it nothing is loaded.
# Needs ClusterIntegration with the evroute lines in its dio_manager wrapper.
DST=/mnt/app/eso/bin/apps/cluster
FILES="evroute.so evroute_charging.json evroute_consumption.json evroute.conf"
SETTINGS="$MOD_PATH/../../ClusterIntegration/settings.txt"

[[ ! -e "/mnt/app" ]] && mount -t qnx6 /dev/mnanda0t177.1 /mnt/app
mount -uw /mnt/app
# part of the unit's tools (awk, wc) is there; appended, so the ModKit's own choices win
export PATH="$PATH:/mnt/app/armle/usr/bin:/mnt/app/armle/bin"

# same size and, where wc works, the same line, word and byte counts (the unit has no cmp)
same_file() {
    typeset a b
    a=$(ls -l "$1" 2>/dev/null | awk '{ print $5 }')
    b=$(ls -l "$2" 2>/dev/null | awk '{ print $5 }')
    [[ -n "$a" && "$a" == "$b" ]] || return 1
    a=$(wc -l -w -c < "$1" 2>/dev/null | awk 'NF == 3 { print $1 "/" $2 "/" $3 }')
    b=$(wc -l -w -c < "$2" 2>/dev/null | awk 'NF == 3 { print $1 "/" $2 "/" $3 }')
    [[ "$a" == "$b" ]]
}
remove_new() {
    typeset n
    for n in $FILES; do rm -f "$DST/$n.new"; done
}

# ev_routing=1 in settings.txt (last occurrence wins, CR and blanks tolerated)
ON=$(awk -F= '{ gsub(/[ \t\r]/, "") } $1 == "ev_routing" { v = $2 } END { print v }' "$SETTINGS" 2>/dev/null)

if [[ "$ON" != "1" ]]; then
    removed=0; failed=0
    for f in evroute.conf evroute.so evroute_charging.json evroute_consumption.json; do
        rm -f "$DST/$f.new"
        [[ -e "$DST/$f" ]] || continue
        rm -f "$DST/$f"
        if [[ -e "$DST/$f" ]]; then echo "ERROR: could not remove $DST/$f"; failed=1; else echo "removed: $DST/$f"; removed=1; fi
    done
    sync
    if [[ $failed == 1 ]]; then
        echo "ERROR: ev routing is not completely removed; it still loads if evroute.so and evroute.conf are both left"
        exit 1
    fi
    echo "ev routing: OFF (put ev_routing=1 into Mods/ClusterIntegration/settings.txt to switch it on)"
    [[ $removed == 1 ]] && echo "active after the next MMI start"
    exit 0
fi

if [[ ! -d "$DST" ]]; then
    echo "ERROR: $DST missing (ClusterIntegration not installed), nothing done"
    exit 1
fi
if ! grep -q evroute /mnt/app/eso/bin/apps/dio_manager 2>/dev/null; then
    echo "warning: the installed dio_manager wrapper does not preload evroute yet; files are copied but stay inactive"
fi
for f in $FILES; do
    if [[ ! -s "$MOD_PATH/$f" ]]; then echo "ERROR: $MOD_PATH/$f missing or empty (evroute.so is built by src/evroute/build.sh), nothing changed"; exit 1; fi
done

# 1. all four next to the active files, with their mode, checked
remove_new
for f in $FILES; do
    mode=644; [[ "$f" == evroute.so ]] && mode=755
    if ! cp -f "$MOD_PATH/$f" "$DST/$f.new" || ! chmod $mode "$DST/$f.new" || ! same_file "$MOD_PATH/$f" "$DST/$f.new"; then
        remove_new
        echo "ERROR: could not copy $f to $DST (is /mnt/app full?); nothing changed, what was installed before stays"
        exit 1
    fi
done
sync
# 2. rename. Stopped in between, some files are new and some old; each is complete and they work together
# (a key evroute.so does not know is ignored, a missing one has a default).
for f in $FILES; do
    if ! mv -f "$DST/$f.new" "$DST/$f"; then
        remove_new
        echo "ERROR: could not rename $DST/$f.new; $f and the files after it stay as they were (order: $FILES)"
        exit 1
    fi
    echo "install: $DST/$f ($(ls -l "$DST/$f" | awk '{print $5}') bytes)"
done
sync
echo "ev routing: ON. evroute config:"
cat "$DST/evroute.conf"
echo "active after the next MMI start; result in Logs/evroute-runtime.log on the next card insert"
