#!/bin/ksh
# EvRoute removal: deletes only the files install.sh added. Without them the dio_manager
# wrapper does not preload evroute.so, so CarPlay runs exactly as before. evroute.conf goes
# first: without it nothing is loaded, whatever happens to the rest. The charging history
# (evcharge.log) goes too, after a copy to Logs on the card; ev_routing=0 keeps it.
DST=/mnt/app/eso/bin/apps/cluster
[[ ! -e "/mnt/app" ]] && mount -t qnx6 /dev/mnanda0t177.1 /mnt/app
mount -uw /mnt/app
failed=0
remove() {
    [[ -e "$1" ]] || return 0
    rm -f "$1"
    if [[ -e "$1" ]]; then echo "ERROR: could not remove $1"; failed=1; else echo "removed: $1"; fi
}
for f in evroute.conf evroute.so evroute_charging.json evroute_consumption.json; do
    remove "$DST/$f"
    remove "$DST/$f.new"
done
[[ ! -e /mnt/ota ]] && mount -t qnx6 /dev/mnanda0t177.16 /mnt/ota
mount -uw /mnt/ota
LOGS=/mnt/ota/modkit/Logs
CARD_LOGS="$MOD_PATH/../../../Logs"
if [[ -f "$LOGS/evcharge.log" && -d "$CARD_LOGS" ]] && ! cp -f "$LOGS/evcharge.log" "$CARD_LOGS/evcharge.log"; then
    echo "charging history kept: it could not be copied to the card"
else
    for f in evcharge.log evcharge.log.old evcharge.log.tmp; do
        remove "$LOGS/$f"
    done
fi
sync
if [[ $failed == 1 ]]; then
    echo "ERROR: EvRoute is not completely removed (see the ERROR lines above)"
    exit 1
fi
echo "EvRoute removed; CarPlay runs without it after the next MMI start"
