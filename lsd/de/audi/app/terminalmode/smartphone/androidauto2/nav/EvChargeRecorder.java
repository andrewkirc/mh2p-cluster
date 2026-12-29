/*
 * EV routing trial (andy83-projects). GPL-3.0-or-later.
 *
 * Measures the car's own DC charging power, one 5 % band of the state of charge at a time, and
 * appends it to evcharge.log. evroute.so learns the charging curve for Apple Maps from that file.
 *
 *   C1,<session>,<band 0..19>,<avg W>,<seconds>,<outside temp C|NA>,<max Wh>,<avg A|NA>,<unix time>
 *   E1,<session>,<unix time>                                        charge ended
 *
 * Band k is 5k..5k+5 %; band 19 ends at 99 %. A band is written once both its edges were crossed
 * while DC charging. The band a charge ends in is written too when no more than 1 point is missing
 * (the car stops at "80 %" with 79.3 % by energy). The band it starts in never is: the power is
 * still building up there.
 *
 * Plain Java: no Audi or OSGi types, the time comes in with every call and the file name with the
 * constructor, so it runs in the host test (modkit/test/ev_charge_recorder_test.sh). Not thread
 * safe, EvDataFeed calls it under its own lock. An exception means a line was not stored; the
 * recorder itself stays usable. Java 1.4 source level, and only library methods the other classes
 * in the jar already use.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.StringTokenizer;

class EvChargeRecorder {

    private static final int LAST_EDGE = 20;
    /* the unit's clock starts at 0 on every boot and may be set later: no sane step is longer */
    private static final long MAX_STEP_MS = 120000L;
    private static final long END_AFTER_MS = 120000L;
    /* most a single step adds to the time off, so a clock that is set does not end a session */
    private static final long MAX_OFF_STEP_MS = 60000L;
    private static final double RESUME_SOC = 15.0;
    private static final double MAX_MISSING = 1.0;   /* points short of the upper edge at the end */
    /* energy falling this far below its peak: not charging any more, whatever the state says */
    private static final double FALL_WH = 300.0;
    private static final long FILE_MAX = 60000L;
    private static final int FILE_KEEP = 40000;
    private static final long SESSION_MAX = 999999L;   /* larger numbers are damage */

    private final String path;

    private boolean charging;        /* DC charging */
    private boolean known;           /* a valid charge state was seen since the start */
    private long lastMs = -1L;       /* previous call, -1 = none */
    private long offMs;              /* time without DC charging */

    private long session;            /* session with a line in the file, 0 = none open */
    private boolean fileChecked;     /* the session left open before a restart was dealt with */

    private boolean hasSample;       /* previous energy sample of this charge */
    private long sampleMs;
    private double sampleWh, sampleSoc, sampleAmpMs, sampleAmpSum;
    private double peakWh;

    private int nextEdge;            /* next band edge to cross, 0..20; each one counts once */
    private boolean bandOpen;        /* the band below nextEdge was entered over its lower edge */
    private double bandMs, bandWh, bandAmpMs, bandAmpSum;

    private int amps = -1;           /* -1 = not known */
    private boolean ampCode;
    private double ampMs, ampSum;    /* time with a known current, and current x time */

    private boolean hasTemp;
    private double tempC;

    EvChargeRecorder(String path) {
        this.path = path;
    }

    /** Outside temperature, used for the bands that end from now on. */
    void temperature(boolean valid, double celsius) {
        hasTemp = valid;
        tempC = celsius;
    }

    /** updateBatteryControlChargeState. valid = 1 when valid; -1 for a field that is missing. */
    void charge(long now, int valid, int mode, int state, int current) throws Exception {
        boolean dc = valid == 1 && state == 2 && (mode == 2 || mode == 5);   /* 1 and 4 are AC */
        try {
            tick(now);
            if (charging && !dc) lastBand(now);
        } finally {
            if (valid == 1) known = true;
            amps = valid == 1 ? cleanAmps(current) : -1;
            if (dc && !charging) {
                charging = true;
                hasSample = false;
            } else if (!dc) {
                charging = false;
            }
            if (dc) offMs = 0L;
        }
    }

    /** updateRDEnergyRange, raw: energy and full energy in 0.1 kWh, state 1 = valid, unit 0. */
    void energy(long now, int valid, float value, int state, float max, int maxState, int unit) throws Exception {
        Exception failed = null;
        try {
            tick(now);
        } catch (Exception e) {
            failed = e;
        }
        /* written so that NaN fails as well */
        boolean ok = valid == 1 && state == 1 && maxState == 1 && unit == 0
                && max >= 100f && max <= 2000f && value > 0f && value <= max * 1.05f;
        if (ok && charging) {
            try {
                sample(now, value * 100.0, max * 100.0);
            } catch (Exception e) {
                failed = e;
            }
        }
        if (failed != null) throw failed;
    }

    /** Call at least every minute or so: moves the time on and ends a session that is over. */
    void tick(long now) throws Exception {
        long step = lastMs < 0L ? 0L : now - lastMs;
        lastMs = now;
        if (charging) {
            if (amps >= 0 && step > 0L && step <= MAX_STEP_MS) {
                ampMs += step;
                ampSum += (double) amps * step;
            }
            return;
        }
        if (!known) return;
        if (step > 0L) offMs += Math.min(step, MAX_OFF_STEP_MS);
        if (offMs <= END_AFTER_MS) return;
        if (session != 0L) {
            long s = session;
            session = 0L;
            append("E1," + s + "," + (now / 1000L), 0L);
        } else if (!fileChecked) {
            /* restarted during or after a charge, and it is over */
            fileChecked = true;
            Tail t = readTail();
            if (t.lastIsBand) append("E1," + t.lastSession + "," + (now / 1000L), 0L);
        }
    }

    private void sample(long now, double wh, double maxWh) throws Exception {
        double soc = wh * 100.0 / maxWh;
        long step = now - sampleMs;
        Exception failed = null;

        if (hasSample && peakWh - wh > FALL_WH) {
            charging = false;        /* until the next charge state callback says otherwise */
            return;
        }
        if (!hasSample || step < 0L || step > MAX_STEP_MS) {
            bandOpen = false;
            peakWh = wh;
            nextEdge = 0;
            while (nextEdge <= LAST_EDGE && edge(nextEdge) <= soc) nextEdge++;
        }
        if (wh > peakWh) peakWh = wh;
        if (session == 0L && !fileChecked) {
            try {
                Tail t = readTail();
                fileChecked = true;
                double end = t.lastIsBand ? edge(t.lastBand + 1) - MAX_MISSING : 0.0;
                if (t.lastIsBand && soc >= end && soc <= end + RESUME_SOC) session = t.lastSession;
            } catch (Exception e) {
                failed = e;
            }
        }

        /* Every earlier sample was below edge(nextEdge), so the division is safe. The energy is
         * interpolated on its own: a change of maxWh moves the edge, not the energy gained. */
        while (nextEdge <= LAST_EDGE && soc >= edge(nextEdge)) {
            double f = (edge(nextEdge) - sampleSoc) / (soc - sampleSoc);
            double atMs = sampleMs + f * step;
            double atWh = sampleWh + f * (wh - sampleWh);
            double atAmpMs = sampleAmpMs + f * (ampMs - sampleAmpMs);
            double atAmpSum = sampleAmpSum + f * (ampSum - sampleAmpSum);
            if (bandOpen && atMs > bandMs && atWh > bandWh) {
                try {
                    writeBand(now, nextEdge - 1, atMs - bandMs, atWh - bandWh, maxWh,
                            atAmpMs - bandAmpMs, atAmpSum - bandAmpSum);
                } catch (Exception e) {
                    failed = e;
                }
            }
            bandOpen = true;
            bandMs = atMs;
            bandWh = atWh;
            bandAmpMs = atAmpMs;
            bandAmpSum = atAmpSum;
            nextEdge++;
        }

        hasSample = true;
        sampleMs = now;
        sampleWh = wh;
        sampleSoc = soc;
        sampleAmpMs = ampMs;
        sampleAmpSum = ampSum;
        if (failed != null) throw failed;
    }

    /* the charge is over: the band in progress, if it is as good as complete */
    private void lastBand(long now) throws Exception {
        if (!hasSample || !bandOpen || nextEdge > LAST_EDGE) return;
        bandOpen = false;
        if (sampleSoc < edge(nextEdge) - MAX_MISSING || sampleMs <= bandMs || sampleWh <= bandWh) return;
        writeBand(now, nextEdge - 1, sampleMs - bandMs, sampleWh - bandWh, sampleWh * 100.0 / sampleSoc,
                sampleAmpMs - bandAmpMs, sampleAmpSum - bandAmpSum);
    }

    private static double edge(int i) {
        return i >= LAST_EDGE ? 99.0 : 5.0 * i;
    }

    /* 254 and 255 are codes, not amperes. At the start of a charge 254 alternates with 240 for some
     * seconds (seen on DC and on AC), so a 240 right after a code is one too. */
    private int cleanAmps(int a) {
        if (a == 254 || a == 255) {
            ampCode = true;
            return -1;
        }
        if (a == 240 && ampCode) return -1;
        ampCode = false;
        return a < 0 || a > 1000 ? -1 : a;
    }

    private void writeBand(long now, int band, double ms, double wh, double maxWh, double knownMs, double sum)
            throws Exception {
        long s = session != 0L ? session : readTail().maxSession + 1L;
        StringBuffer sb = new StringBuffer(80);
        sb.append("C1,").append(s).append(',').append(band);
        sb.append(',').append(Math.round(wh * 3600000.0 / ms));
        sb.append(',').append(Math.round(ms / 1000.0));
        sb.append(',').append(hasTemp ? oneDecimal(tempC) : "NA");
        sb.append(',').append(Math.round(maxWh)).append(',');
        if (knownMs > 0.0 && knownMs >= ms / 2.0) {
            sb.append(Math.round(sum / knownMs));
        } else {
            sb.append("NA");
        }
        sb.append(',').append(now / 1000L);
        append(sb.toString(), s);
    }

    /** 0.5, -3.0: one decimal, never -0.0. */
    static String oneDecimal(double v) {
        long t = Math.round(v * 10.0);
        long a = Math.abs(t);
        return (t < 0L ? "-" : "") + (a / 10L) + "." + (a % 10L);
    }

    /* ---- file ---- */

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
        return parse(readEnd(path, (int) FILE_MAX + 4096));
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
    private byte[] readEnd(String name, int max) throws Exception {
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
        String s = (last.length > 0 && last[0] != '\n' ? "\n" : "") + line + "\n";
        write(path, true, s.getBytes());
        session = openSession;
        fileChecked = true;
        File old = new File(path + ".old");
        if (old.exists()) old.delete();
        if (new File(path).length() > FILE_MAX) trim();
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
        write(tmp, false, keep);
        if (new File(tmp).length() != keep.length) throw new IllegalStateException("short write of " + tmp);
        new File(old).delete();
        if (!rename(path, old)) throw new IllegalStateException("rename to " + old + " failed");
        if (!rename(tmp, path)) {
            rename(old, path);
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
        rename(old, path);
    }

    /* overridden by the test to fail at a chosen moment */
    void write(String name, boolean append, byte[] data) throws Exception {
        FileOutputStream os = new FileOutputStream(name, append);
        try {
            os.write(data);
        } finally {
            os.close();
        }
    }

    boolean rename(String from, String to) {
        return new File(from).renameTo(new File(to));
    }
}
