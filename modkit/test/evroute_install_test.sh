#!/usr/bin/env bash
#
# evroute_install_test.sh — host test for Mods/EvRoute (install.sh, uninstall.sh)
# and for install_file() of Mods/ClusterIntegration: interrupted and failing
# installs. No car, no root: the scripts run in a temp folder with /mnt/app and
# /mnt/ota replaced, and with only the tools the unit has.
#
#   modkit/test/evroute_install_test.sh
#   KSH=/bin/mksh modkit/test/evroute_install_test.sh      # another shell
#
# After every run, also one killed at any step, each active file must be
# complete (the old one or the new one) and have its mode, and evroute.conf may
# only be there together with the other three.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODS="$HERE/../Mods"
KSH="${KSH:-/bin/ksh}"
[[ -x "$KSH" ]] || { echo "error: no shell $KSH (set KSH=)" >&2; exit 1; }
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
FILES="evroute.so evroute.conf evroute_charging.json evroute_consumption.json"
DST="$T/app/eso/bin/apps/cluster"; LOGS="$T/ota/modkit/Logs"
CARD="$T/card/Mods"; UPD="$CARD/EvRoute/Update"
BIN="$T/bin"; OLD="$T/old"
checks=0; fails=0
ok()  { checks=$((checks + 1)); }
bad() { checks=$((checks + 1)); fails=$((fails + 1)); echo "FAIL $CASE: $*"; sed 's/^/    | /' "$T/out"; }
want() { if "${@:2}"; then ok; else bad "$1"; fi; }

# ---- tools: the changing ones count their calls and can fail or kill the script
mkdir -p "$BIN"
for t in awk ls grep cat wc; do ln -s "$(command -v $t)" "$BIN/$t"; done
printf '#!/bin/sh\nexit 0\n' > "$BIN/mount"
for t in cp mv chmod rm sync; do
    cat > "$BIN/$t" <<W
#!/bin/sh
n=\$((\$(/bin/cat "$T/n") + 1)); echo \$n > "$T/n"
[ "\${KILL_BEFORE:-0}" = \$n ] && { kill -9 \$PPID; exit 1; }
last=; prev=; for a in "\$@"; do prev=\$last; last=\$a; done
if [ "\${FAIL:-}" = $t ]; then case "\$last" in *\${FAIL_ON:-}*)
    case "\${HOW:-}" in
        flip)  /bin/cp "\$prev" "\$last"; printf '\\n' | /bin/dd of="\$last" bs=1 count=1 conv=notrunc 2>/dev/null; exit 0 ;;
        half*) s=\$((\$(/usr/bin/wc -c < "\$prev") / 2)); /usr/bin/head -c \$s "\$prev" > "\$last"
               [ \$HOW = half_silent ]; exit ;;
        *)     echo "$t: simulated failure" >&2; exit 1 ;;
    esac ;; esac
fi
/bin/$t "\$@"; rc=\$?
[ "\${KILL_AT:-0}" = \$n ] && kill -9 \$PPID
exit \$rc
W
done
chmod 755 "$BIN"/{mount,cp,mv,chmod,rm,sync}

# ---- the scripts with their paths replaced
mkdir -p "$UPD" "$CARD/ClusterIntegration" "$OLD"
for s in install uninstall; do
    sed -e "s#/mnt/app#$T/app#g" -e "s#/mnt/ota#$T/ota#g" "$MODS/EvRoute/Update/$s.sh" > "$T/$s.sh"
    "$KSH" -n "$T/$s.sh" || { echo "FAIL syntax of $s.sh"; exit 1; }
done
for f in $FILES; do
    cp "$MODS/EvRoute/Update/$f" "$UPD/$f"; chmod 777 "$UPD/$f"     # like a FAT card
    printf 'old %s\nline two\n' "$f" > "$OLD/$f"
done

mode_of() { ls -l "$1" | awk '{ print substr($1, 1, 10) }'; }
reset() {   # none | old | new: what is installed before the run
    rm -rf "$T/app" "$T/ota"; mkdir -p "$DST" "$LOGS"
    echo 'DIO_EV=evroute.so' > "$T/app/eso/bin/apps/dio_manager"
    local f src
    if [[ $1 != none ]]; then
        [[ $1 == old ]] && src="$OLD" || src="$UPD"
        for f in $FILES; do cp "$src/$f" "$DST/$f"; chmod 644 "$DST/$f"; done
        chmod 755 "$DST/evroute.so"
    fi
    for f in evcharge.log evcharge.log.old evcharge.log.tmp evroute-runtime.log; do echo x > "$LOGS/$f"; done
}
run() {     # script [VAR=value ...]
    local s="$1"; shift
    echo 0 > "$T/n"
    { env "$@" PATH="$BIN" MOD_PATH="$UPD" "$KSH" "$T/$s.sh" > "$T/out" 2>&1; rc=$?; } 2>/dev/null   # no "Killed" lines
}
settings() { printf "$1" > "$CARD/ClusterIntegration/settings.txt"; }
same() { cmp -s "$1" "$2"; }
all_are() { local f; for f in $FILES; do same "$DST/$f" "$1/$f" || return 1; done; }
none_left() { local f; for f in $FILES; do [[ ! -e "$DST/$f" ]] || return 1; done; }
no_new() { ! ls "$DST"/*.new >/dev/null 2>&1; }
says() { grep -q "$1" "$T/out"; }
logs_there() { [[ -e $LOGS/evcharge.log && -e $LOGS/evcharge.log.old && -e $LOGS/evcharge.log.tmp ]]; }
logs_gone() { ! ls "$LOGS"/evcharge.log* >/dev/null 2>&1 && [[ -e $LOGS/evroute-runtime.log ]]; }
sound() {   # every active file complete and with its mode, evroute.conf only with the others
    local f m
    for f in $FILES; do
        if [[ ! -e "$DST/$f" ]]; then [[ -e "$DST/evroute.conf" && -e "$DST/evroute.so" ]] && return 1; continue; fi
        same "$DST/$f" "$OLD/$f" || same "$DST/$f" "$UPD/$f" || return 1
        m=-rw-r--r--; [[ $f == evroute.so ]] && m=-rwxr-xr-x
        [[ "$(mode_of "$DST/$f")" == "$m" ]] || return 1
    done
    return 0
}

settings 'carplay_map=1\nev_routing=1\n'
for before in none old new; do
    CASE="install over $before"; reset $before; run install
    want "exit 0" [ $rc = 0 ]; want "all new" all_are "$UPD"; want "modes" sound; want "no .new" no_new
    want "logs kept" logs_there; want "no ERROR" eval '! says ERROR'
done
CASE="CR line ends"; settings 'carplay_map=1\r\n ev_routing = 1 \r\n'; reset none; run install
want "installed" all_are "$UPD"
settings 'ev_routing=1\n'
CASE="leftover .new"; reset old; for f in $FILES; do echo junk > "$DST/$f.new"; done; run install
want "all new" all_are "$UPD"; want "no .new" no_new
CASE="file missing on the card"; reset old; mv "$UPD/evroute.conf" "$T/away"; run install
want "exit 1" [ $rc = 1 ]; want "ERROR" says ERROR; want "all old" all_are "$OLD"; mv "$T/away" "$UPD/evroute.conf"
CASE="no wc"; reset old; mv "$BIN/wc" "$T/wc"; run install; want "all new" all_are "$UPD"
CASE="no wc, half a file"; reset old; run install FAIL=cp HOW=half_silent FAIL_ON=evroute.so.new
want "exit 1" [ $rc = 1 ]; want "all old" all_are "$OLD"; mv "$T/wc" "$BIN/wc"

# ---- failures: nothing changed before the first rename
for f in $FILES; do
    for how in "cp fail" "cp half" "cp half_silent" "cp flip" "chmod fail"; do
        for before in none old; do
            CASE="${how} on $f over $before"; reset $before
            run install FAIL="${how% *}" HOW="${how#* }" FAIL_ON="$f.new"
            want "exit 1" [ $rc = 1 ]; want "ERROR" says ERROR; want "no .new" no_new
            if [[ $before == old ]]; then want "all old" all_are "$OLD"; else want "nothing there" none_left; fi
        done
    done
    CASE="mv fails on $f"
    for before in none old; do
        reset $before; run install FAIL=mv FAIL_ON="$f"
        want "exit 1" [ $rc = 1 ]; want "ERROR" says ERROR; want "no .new" no_new; want "sound" sound
        if [[ $before == old ]]; then want "old conf" same "$DST/evroute.conf" "$OLD/evroute.conf"
        else want "off" [ ! -e "$DST/evroute.conf" ]; fi
    done
done

# ---- switched off, uninstall
for s in install uninstall; do
    settings 'ev_routing=1\nev_routing=0\r\n'
    CASE="$s: remove"; reset old; echo junk > "$DST/evroute.conf.new"; run $s
    want "exit 0" [ $rc = 0 ]; want "gone" none_left; want "no .new" no_new
    if [[ $s == install ]]; then want "logs kept" logs_there; else want "charge logs gone" logs_gone; fi
    CASE="$s: nothing to remove"; reset none; run $s; want "exit 0" [ $rc = 0 ]; want "no ERROR" eval '! says ERROR'
    for f in $FILES; do
        CASE="$s: rm fails on $f"; reset old; run $s FAIL=rm FAIL_ON="/$f"
        want "exit 1" [ $rc = 1 ]; want "ERROR" says "ERROR: could not remove .*/$f"
        want "off" eval '[ ! -e "$DST/evroute.conf" ] || [ ! -e "$DST/evroute.so" ]'
    done
done
mkdir -p "$T/card/Logs"
CASE="uninstall: history to the card"; reset old; run uninstall
want "exit 0" [ $rc = 0 ]; want "charge logs gone" logs_gone; want "on the card" [ -s "$T/card/Logs/evcharge.log" ]
CASE="uninstall: card is full"; reset old; run uninstall FAIL=cp FAIL_ON=evcharge.log
want "exit 0" [ $rc = 0 ]; want "history kept" logs_there; want "off" none_left
rm -rf "$T/card/Logs"
CASE="uninstall: rm fails on the log"; reset old; run uninstall FAIL=rm FAIL_ON=evcharge.log.old
want "exit 1" [ $rc = 1 ]; want "files gone" none_left
CASE="no settings.txt"; rm -f "$CARD/ClusterIntegration/settings.txt"; reset old; run install
want "off" none_left

# ---- killed before and after every single step, then run again
for what in on off uninstall; do
    s=install; [[ $what == uninstall ]] && s=uninstall
    [[ $what == off ]] && settings 'ev_routing=0\n' || settings 'ev_routing=1\n'
    for before in none old; do for when in KILL_BEFORE KILL_AT; do
        k=1
        while :; do
            CASE="$what over $before, $when step $k"; reset $before; run $s $when=$k
            [[ $rc == 0 ]] && break
            want "killed" [ $rc -gt 128 ]; want "sound" sound
            if [[ $what != on ]]; then want "conf goes first" eval '[ ! -e "$DST/evroute.conf" ] || all_are "$OLD"'; fi
            if [[ $what == on && $before == none && -e $DST/evroute.conf ]]; then want "on only when complete" all_are "$UPD"; fi
            [[ $what == on && $before == old ]] && want "still on" [ -e "$DST/evroute.so" -a -e "$DST/evroute.conf" ]
            run $s; want "second run exit 0" [ $rc = 0 ]; want "no .new" no_new
            if [[ $what == on ]]; then want "second run complete" all_are "$UPD"; else want "second run off" none_left; fi
            k=$((k + 1)); [[ $k -gt 60 ]] && { bad "never finished"; break; }
        done
        CASE="$what over $before, $when"; case "$what$before" in onnone|onold|offold|uninstallold) want "steps were killed" [ $k -gt 5 ] ;; esac
    done; done
done

# ---- install_file() of ClusterIntegration, taken out of the installer
CI="$MODS/ClusterIntegration/Update/install.sh"
{ echo 'set -u'; echo "BACKUP_DIR=$T/backup"; echo 'FILE_CMP=$CMP_WITH'
  echo 'ts() { echo TS; }; note() { print "$*" >> '"$T/manifest"'; }'
  sed -n '/^have() /p' "$CI"
  for fn in file_size same_content_with files_same files_identical install_file; do sed -n "/^$fn() {/,/^}/p" "$CI"; done
  echo 'install_file "$1" "$2"; exit $?'; } > "$T/one.sh"
for fn in file_size same_content_with files_same files_identical install_file; do
    grep -q "^$fn() {" "$T/one.sh" || { echo "FAIL $fn() not found in $CI"; exit 1; }
done
J="$T/jars/X.jar"; S="$T/src/X.jar"; mkdir -p "$T/src"
printf 'new jar\nmore lines\nand more\n' > "$S"; chmod 755 "$S"; touch -t 202601021200.00 "$S"   # whole seconds, like a card
printf 'old jar\n' > "$T/oldjar"
jreset() { rm -rf "$T/jars" "$T/backup" "$T/manifest"; mkdir -p "$T/jars" "$T/backup"; [[ $1 == old ]] && cp "$T/oldjar" "$J"; return 0; }
one() { echo 0 > "$T/n"; { env "$@" PATH="$BIN" "$KSH" "$T/one.sh" "$S" "$J" > "$T/out" 2>&1; rc=$?; } 2>/dev/null; }
untouched() { if [[ $1 == old ]]; then same "$J" "$T/oldjar"; else [[ ! -e "$J" ]]; fi; }
for c in wc none; do
    [[ $c == wc ]] && CW=CMP_WITH=wc || CW=CMP_WITH=
    for before in none old; do
        CASE="install_file ($c) over $before"; jreset $before; echo junk > "$J.new"; one $CW
        want "exit 0" [ $rc = 0 ]; want "new" same "$J" "$S"; want "mode" [ "$(mode_of "$J")" = -rwxr-xr-x ]
        want "install line" says "^install:           $J\$"; want "no .new" [ ! -e "$J.new" ]
        [[ $before == old ]] && want "backup" same "$T/backup/X.jar.backup.TS" "$T/oldjar"
        [[ $c == wc ]] && { one $CW; want "skipped the second time" says "^skip identical:    $J\$"; }
        for how in "cp fail" "cp half" "cp half_silent" "mv fail"; do
            CASE="install_file ($c) over $before, $how"; jreset $before
            on=X.jar.new; [[ $how == mv* ]] && on=X.jar
            one $CW FAIL="${how% *}" HOW="${how#* }" FAIL_ON="$on"
            want "exit 3" [ $rc = 3 ]; want "ERROR" says '^ERROR: copy failed'; want "untouched" untouched $before
            want "no .new" [ ! -e "$J.new" ]
        done
        for when in KILL_BEFORE KILL_AT; do
            k=1
            while :; do
                CASE="install_file ($c) over $before, $when step $k"; jreset $before; one $CW $when=$k
                [[ $rc == 0 ]] && break
                want "old or new" eval 'untouched $before || same "$J" "$S"'
                one $CW; want "second run" same "$J" "$S"; want "no .new" [ ! -e "$J.new" ]
                k=$((k + 1)); [[ $k -gt 20 ]] && { bad "never finished"; break; }
            done
            want "steps were killed" [ $k -gt 3 ]
        done
    done
done

echo "$checks checks, $fails failed ($KSH)"
[[ $fails -eq 0 ]]
