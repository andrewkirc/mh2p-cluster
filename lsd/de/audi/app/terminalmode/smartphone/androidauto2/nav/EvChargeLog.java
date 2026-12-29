/*
 * EV routing trial (andy83-projects). GPL-3.0-or-later.
 *
 * Stores what EvChargeRecorder measured in evcharge.log, which evroute.so learns the charging curve
 * for Apple Maps from:
 *
 *   C1,<session>,<band 0..19>,<avg W>,<seconds>,<outside temp C|NA>,<max Wh>,<avg A|NA>,<unix time>
 *   E1,<session>,<unix time>                                        charge ended
 *
 * and keeps a copy of it in RAM, followed by a line "Z1": evroute.so runs in CarPlay's process and
 * must not wait for the flash.
 *
 * Session numbers are given here: one more than the largest in the file, or the last one when the
 * MMI was restarted in the middle of a charge. Used by the thread of EvFileWorker only. An exception
 * means that something was not stored; the object stays usable. Java 1.4 source level, and only
 * library methods the other classes in the jar already use.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.File;
import java.io.FileInputStream;
import java.util.StringTokenizer;

class EvChargeLog {

    static final int LAST_EDGE = 20;
    static final double MAX_MISSING = 1.0;           /* points short of the upper edge at the end */
    private static final double RESUME_SOC = 15.0;
    private static final long FILE_MAX = 60000L;     /* trimmed above this */
    private static final int FILE_KEEP = 40000;
    private static final int FILE_LIMIT = 64000;     /* never larger, even when trimming fails */
    private static final long SESSION_MAX = 999999L; /* larger numbers are damage */

    /** A band that was measured, or the end of a charge. Never changes. */
    static final class Event {
        final int charge;        /* counts the charges since the start, from 0 */
        final double firstSoc;   /* state of charge at its first sample, NaN = there was none */
        final int band;          /* -1 = the charge is over */
        final String rest;       /* the line after session and band */
        Event(int charge, double firstSoc, int band, String rest) {
            this.charge = charge;
            this.firstSoc = firstSoc;
            this.band = band;
            this.rest = rest;
        }
    }

    private final EvFiles files;
    private final String path;
    private final String ram;

    private int charge;              /* the one the last event was about */
    private long session;            /* its session with a line in the file, 0 = none open */
    private boolean checked;         /* the session left open before a restart was dealt with */
    private boolean changed = true;  /* the copy is older than the file */
    private boolean full;

    EvChargeLog(EvFiles files, String path, String ram) {
        this.files = files;
        this.path = path;
        this.ram = ram;
    }

    /** Stores one event and updates the copy. */
    void add(Event e) throws Exception {
        try {
            store(e);
        } finally {
            if (changed) copy();
        }
    }

    /** Rewrites the copy in RAM. In place and in one write: rename does not work in /tmp. */
    void copy() throws Exception {
        recover();
        byte[] b = readEnd(path, FILE_LIMIT);
        String end = b.length > 0 && b[b.length - 1] != '\n' ? "\nZ1\n" : "Z1\n";
        byte[] all = new byte[b.length + end.length()];
        System.arraycopy(b, 0, all, 0, b.length);
        System.arraycopy(end.getBytes(), 0, all, b.length, end.length());
        files.write(ram, false, all);
        changed = false;
    }

    private void store(Event e) throws Exception {
        if (e.charge != charge) {
            charge = e.charge;
            session = 0L;            /* normally closed already; not if its end was dropped */
        }
        if (!checked) {
            /* The first event since the start. A session without E1 is this same charge when the
             * state of charge fits, and also when it was over before there was any sample. */
            Tail t = readTail();
            double from = t.lastIsBand ? edge(t.lastBand + 1) - MAX_MISSING : 0.0;
            if (t.lastIsBand && e.charge == 0 && (e.firstSoc != e.firstSoc
                    || (e.firstSoc >= from && e.firstSoc <= from + RESUME_SOC))) {
                session = t.lastSession;
            }
            checked = true;
        }
        if (e.band >= 0) {
            long s = session != 0L ? session : readTail().maxSession + 1L;
            append("C1," + s + "," + e.band + e.rest, s);
        } else if (session != 0L) {
            append("E1," + session + e.rest, 0L);
        }
    }

    static double edge(int i) {
        return i >= LAST_EDGE ? 99.0 : 5.0 * i;
    }

    /* what the end of the file says; damaged lines are skipped */
    private static final class Tail {
        long maxSession;
        boolean lastIsBand;
        long lastSession;
        int lastBand;
        Tail() { }
    }

    private Tail readTail() throws Exception {
        recover();
        return parse(readEnd(path, FILE_LIMIT));
    }

    private static Tail parse(byte[] b) {
        Tail t = new Tail();
        int from = 0;
        for (int i = 0; i <= b.length; i++) {
            if (i < b.length && b[i] != '\n') continue;
            if (i > from && i - from < 200) parseLine(new String(b, from, i - from).trim(), t);
            from = i + 1;
        }
        return t;
    }

    private static void parseLine(String line, Tail t) {
        try {
            StringTokenizer st = new StringTokenizer(line, ",");
            int n = st.countTokens();
            boolean band = line.startsWith("C1,") && n == 9;
            if (!band && !(line.startsWith("E1,") && n == 3)) return;
            st.nextToken();
            long s = Long.parseLong(st.nextToken());
            int k = band ? Integer.parseInt(st.nextToken()) : 0;
            if (s < 1L || s > SESSION_MAX || k < 0 || k >= LAST_EDGE) return;
            if (s > t.maxSession) t.maxSession = s;
            t.lastIsBand = band;
            t.lastSession = s;
            t.lastBand = k;
        } catch (NumberFormatException e) {
            /* damaged */
        }
    }

    /* The last max bytes; nothing when the file does not exist. A file that is there but cannot be
     * read is an error: numbering from 1 again would mix two charges. */
    private static byte[] readEnd(String name, int max) throws Exception {
        File f = new File(name);
        if (!f.exists()) return new byte[0];
        long len = f.length();
        int want = (int) Math.min(len, (long) max);
        byte[] b = new byte[want];
        FileInputStream in = new FileInputStream(f);
        int got = 0;
        try {
            long skip = len - want;
            while (skip > 0L) {
                long n = in.skip(skip);
                if (n <= 0L) throw new IllegalStateException("skip failed in " + name);
                skip -= n;
            }
            while (got < want) {
                int n = in.read(b, got, want - got);
                if (n < 0) throw new IllegalStateException("short read of " + name);
                got += n;
            }
        } finally {
            in.close();
        }
        return b;
    }

    /* openSession: the session this line leaves open. Set only once the line is stored. */
    private void append(String line, long openSession) throws Exception {
        recover();
        byte[] last = readEnd(path, 1);
        /* a line cut off by a power loss must not swallow this one */
        byte[] b = ((last.length > 0 && last[0] != '\n' ? "\n" : "") + line + "\n").getBytes();
        boolean trimmed = false;
        if (!fits(b)) {              /* trimming failed until now: once more */
            String why = "";
            try {
                trim();
                trimmed = true;
            } catch (Exception e) {
                why = ": " + e;
            }
            if (!fits(b)) {
                if (full) return;
                full = true;
                throw new IllegalStateException(path + " is full, nothing more is stored" + why);
            }
        }
        changed = true;              /* a write that fails can leave a part of the line */
        files.write(path, true, b);
        full = false;
        session = openSession;
        File old = new File(path + ".old");
        if (!trimmed && old.exists()) old.delete();
        if (new File(path).length() > FILE_MAX) trim();
    }

    private boolean fits(byte[] b) {
        return new File(path).length() + b.length <= FILE_LIMIT;
    }

    /* Keeps the newest part. The full file stays as .old until the next line was stored: by then
     * the new one has reached the disk. */
    private void trim() throws Exception {
        byte[] b = readEnd(path, FILE_KEEP);
        int from = 0;
        while (from < b.length && b[from] != '\n') from++;
        from++;
        if (from >= b.length) return;
        byte[] keep = new byte[b.length - from];
        System.arraycopy(b, from, keep, 0, keep.length);
        String tmp = path + ".tmp";
        String old = path + ".old";
        files.write(tmp, false, keep);
        if (new File(tmp).length() != keep.length) throw new IllegalStateException("short write of " + tmp);
        new File(old).delete();
        if (!files.rename(path, old)) throw new IllegalStateException("rename to " + old + " failed");
        if (!files.rename(tmp, path)) {
            files.rename(old, path);
            throw new IllegalStateException("rename to " + path + " failed");
        }
    }

    /* Power went away during or right after trim(): the new file is missing, or its end is. The full
     * one ends with the same session, so a lower number means that lines are gone. */
    private void recover() throws Exception {
        String old = path + ".old";
        if (!new File(old).exists()) return;
        long kept = parse(readEnd(path, FILE_KEEP)).maxSession;
        if (kept > 0L && kept >= parse(readEnd(old, FILE_KEEP)).maxSession) return;
        new File(path).delete();
        /* without the history a new line would start at session 1 again and .old would be deleted */
        if (!files.rename(old, path)) throw new IllegalStateException("rename of " + old + " failed");
    }
}
