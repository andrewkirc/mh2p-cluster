#!/usr/bin/env bash
#
# build_ev_feed.sh — rebuild only EvDataFeed and its helpers (EV routing: the
# classes in SOURCES below) in the Audi (Android-Auto-only) JAR, without the
# unit's stock classes.
#
# build_aa_jar.sh compiles everything and needs the stock classes, which are
# not in this repository. These classes only touch a handful of Audi, DSI
# and OSGi types, so the small stand-ins in modkit/ev_feed_stubs are enough to
# compile them. Checked 2026-12-28: EvDataFeed compiled this way was
# byte-identical to the class shipped then. The stand-ins never go into the jar.
#
# The unit's class library (J9 Foundation 1.1) is not at hand either. Instead
# every java.*/javax.* class, method and field these classes use must already
# be used by another class in the jar, or be on the ALLOWED list below.
#
# Needs: a JDK 9 or newer, python3 and the ECJ jar (see build_aa_jar.sh).
# The same input always gives the same jar, byte for byte.
#
# Usage: modkit/build_ev_feed.sh [ecj.jar]
#        (AA_JAR=<path> selects the jar to rebuild in place; default: the
#        tracked jar under modkit/Mods/ClusterIntegration/Update/aa_only)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
ECJ="${1:-$HOME/.cache/ecj-3.20.0.jar}"
AA_JAR="${AA_JAR:-$HERE/Mods/ClusterIntegration/Update/aa_only/ClusterIntegration_Navigation.jar}"
PKG=de/audi/app/terminalmode/smartphone/androidauto2/nav
SOURCES=(
    "$REPO/lsd/$PKG/EvDataFeed.java"
    "$REPO/lsd/$PKG/EvChargeRecorder.java"
    "$REPO/lsd/$PKG/EvChargeLog.java"
    "$REPO/lsd/$PKG/EvFileWorker.java"
    "$REPO/lsd/$PKG/EvFiles.java"
)
# same compiler flags as build_aa_jar.sh
FLAGS=(-1.4 -source 1.4 -target 1.4 -g:lines,source -nowarn)

[[ -f "$ECJ" ]] || { echo "error: ECJ jar not found: $ECJ" >&2; exit 1; }
[[ -f "$AA_JAR" ]] || { echo "error: jar not found: $AA_JAR" >&2; exit 1; }
command -v java >/dev/null || { echo "error: java not found (a JDK is required)" >&2; exit 1; }
command -v javap >/dev/null || { echo "error: javap not found (a JDK is required)" >&2; exit 1; }

WORK="$(mktemp -d)"; trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/stubs" "$WORK/out"
STUBS=()
while IFS= read -r f; do STUBS+=("$f"); done < <(find "$HERE/ev_feed_stubs" -name '*.java' | LC_ALL=C sort)
java -jar "$ECJ" "${FLAGS[@]}" -d "$WORK/stubs" "${STUBS[@]}"
java -jar "$ECJ" "${FLAGS[@]}" -cp "$WORK/stubs" -d "$WORK/out" "${SOURCES[@]}"

# Every produced class must be a 1.4 class file without post-1.4 constructs.
while IFS= read -r cls; do
    javap -c -p -v "$cls" > "$WORK/javap.txt"
    v="$(awk '/major version/ {print $3; exit}' "$WORK/javap.txt")"
    [[ "$v" == 48 ]] || { echo "error: $cls has class-file version $v, expected 48" >&2; exit 1; }
    if grep -qE 'StringBuilder|invokedynamic|InvokeDynamic' "$WORK/javap.txt"; then
        echo "error: $cls uses post-1.4 constructs" >&2; exit 1
    fi
done < <(find "$WORK/out" -name '*.class')

python3 -I - "$AA_JAR" "$WORK/out" "$WORK/stubs" "$WORK/new.jar" "$PKG" <<'PY'
import os, re, struct, sys, zipfile
src, out, stubs, dst, pkg = sys.argv[1:6]
CLASSES = ("EvDataFeed", "EvChargeRecorder", "EvChargeLog", "EvFileWorker", "EvFiles")
OURS = re.compile(re.escape(pkg) + "/(" + "|".join(CLASSES) + r")(\$[^/]*)?\.class")

# Library references no other class in the jar has, with the reason each is safe on the unit.
RAN = "used by EvDataFeed as shipped on 2026-12-22, which runs on the car"
ALLOWED = dict.fromkeys("""
java/io/FileReader.<init>:(Ljava/lang/String;)V
java/lang/Boolean.valueOf:(Z)Ljava/lang/Boolean;
java/lang/Class.forName:(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;
java/lang/Class.getField:(Ljava/lang/String;)Ljava/lang/reflect/Field;
java/lang/Class.isArray:()Z
java/lang/Long.toString:(J)Ljava/lang/String;
java/lang/System.identityHashCode:(Ljava/lang/Object;)I
java/util/HashMap
java/util/HashMap.<init>:()V
java/util/Map$Entry
java/util/Map$Entry.getKey:()Ljava/lang/Object;
java/util/Map$Entry.getValue:()Ljava/lang/Object;
java/util/Map.entrySet:()Ljava/util/Set;
java/util/Map.get:(Ljava/lang/Object;)Ljava/lang/Object;
java/util/Map.put:(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;
java/util/Set
java/util/Set.iterator:()Ljava/util/Iterator;
java/util/TreeMap
java/util/TreeMap.<init>:()V
""".split(), RAN)
ALLOWED["java/lang/Class.getMethods:()[Ljava/lang/reflect/Method;"] = \
    "used by CarPlayPhoneProbe in ClusterIntegration_Phone.jar, checked against the unit's library"

def refs(b):
    """java.*/javax.* classes and members in a class file's constant pool"""
    n = struct.unpack(">H", b[8:10])[0]
    cp, p, i = [None] * n, 10, 1
    while i < n:
        t = b[p]
        if t == 1:
            ln = struct.unpack(">H", b[p + 1:p + 3])[0]
            cp[i] = (t, b[p + 3:p + 3 + ln].decode("latin-1")); p += 3 + ln
        elif t in (3, 4):
            p += 5
        elif t in (5, 6):
            p += 9; i += 1
        elif t in (7, 8):
            cp[i] = (t, struct.unpack(">H", b[p + 1:p + 3])[0]); p += 3
        elif t in (9, 10, 11, 12):
            cp[i] = (t,) + struct.unpack(">HH", b[p + 1:p + 5]); p += 5
        else:
            sys.exit("error: constant pool tag %d is not Java 1.4" % t)
        i += 1
    found = set()
    for c in cp:
        if c and c[0] == 7:
            name = cp[c[1]][1].lstrip("[")
            found.add(name[1:-1] if name.startswith("L") and name.endswith(";") else name)
        elif c and c[0] in (9, 10, 11):
            nt = cp[c[2]]
            found.add("%s.%s:%s" % (cp[cp[c[1]][1]][1], cp[nt[1]][1], cp[nt[2]][1]))
    return {r for r in found if r.startswith(("java/", "javax/"))}

def tree(d):
    return {os.path.relpath(os.path.join(r, f), d).replace(os.sep, "/"): os.path.join(r, f)
            for r, _, fs in os.walk(d) for f in fs}

new = {n: open(p, "rb").read() for n, p in tree(out).items()}
wrong = [n for n in new if not OURS.fullmatch(n)]
if wrong or not {"%s/%s.class" % (pkg, c) for c in CLASSES} <= set(new):
    sys.exit("error: unexpected compiler output: %s" % sorted(new))

with zipfile.ZipFile(src) as z:
    infos = z.infolist()
    old = {i.filename: z.read(i.filename) for i in infos}
if len(old) != len(infos):
    sys.exit("error: duplicate entries in " + src)

known = set()
for n, b in old.items():
    if n.endswith(".class") and not OURS.fullmatch(n):
        known |= refs(b)
used = set().union(*(refs(b) for b in new.values()))
missing = sorted(used - known - set(ALLOWED))
if missing:
    sys.exit("error: not used by any other class in the jar and not on the ALLOWED list:\n  " + "\n  ".join(missing))
print("  library references: %d, of them %d on the ALLOWED list" % (len(used), len(used - known)))

def fixed(name):
    zi = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
    zi.compress_type = zipfile.ZIP_DEFLATED
    zi.create_system = 3
    zi.external_attr = 0o644 << 16
    return zi

replaced = added = dropped = 0
with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as zout:
    for i in infos:
        if not OURS.fullmatch(i.filename):
            zout.writestr(i, old[i.filename])
        elif i.filename in new:
            zout.writestr(fixed(i.filename), new[i.filename]); replaced += 1
        else:
            dropped += 1        # an inner class an older build had
    for n in sorted(set(new) - set(old)):
        zout.writestr(fixed(n), new[n]); added += 1

# read the result back: ours as compiled, everything else untouched, no stand-in inside
with zipfile.ZipFile(dst) as z:
    if z.testzip() is not None:
        sys.exit("error: the new jar is damaged")
    names = z.namelist()
    result = {n: z.read(n) for n in names}
want = {n: b for n, b in old.items() if not OURS.fullmatch(n)}
want.update(new)
if len(names) != len(result) or result != want:
    sys.exit("error: the new jar does not hold what it should")
if [n for n in names if n in want and n in old] != [i.filename for i in infos if i.filename in want]:
    sys.exit("error: the order of the entries changed")
inside = sorted(set(tree(stubs)) & set(names))
if inside:
    sys.exit("error: stand-in classes in the jar: %s" % inside)
print("  classes replaced: %d, added: %d, dropped: %d; %d other entries unchanged"
      % (replaced, added, dropped, len(want) - len(new)))
PY
cp "$WORK/new.jar" "$AA_JAR"
echo "built: $AA_JAR"
