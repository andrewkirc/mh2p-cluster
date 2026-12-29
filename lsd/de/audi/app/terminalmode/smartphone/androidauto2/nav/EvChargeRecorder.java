/*
 * EV routing trial (andy83-projects). GPL-3.0-or-later.
 *
 * Measures the car's own DC charging power, one 5 % band of the state of charge at a time.
 * EvChargeLog stores it on the thread of EvFileWorker; the file format is described there. Nothing
 * in here touches a file.
 *
 * Band k is 5k..5k+5 %; band 19 ends at 99 %. A band is written once both its edges were crossed
 * while DC charging. The band a charge ends in is written too when no more than 1 point is missing
 * (the car stops at "80 %" with 79.3 % by energy). The band it starts in never is: the power is
 * still building up there.
 *
 * Plain Java: no Audi or OSGi types, and the time comes in with every call, so it runs in the host
 * test (modkit/test/ev_charge_recorder_test.sh). Not thread safe, EvDataFeed calls it under its own
 * lock. Java 1.4 source level, and only library methods the other classes in the jar already use.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

class EvChargeRecorder {

    private static final int LAST_EDGE = EvChargeLog.LAST_EDGE;
    private static final double MAX_MISSING = EvChargeLog.MAX_MISSING;
    /* the unit's clock starts at 0 on every boot and may be set later: no sane step is longer */
    private static final long MAX_STEP_MS = 120000L;
    private static final long END_AFTER_MS = 120000L;
    /* most a single step adds to the time off, so a clock that is set does not end a session */
    private static final long MAX_OFF_STEP_MS = 60000L;
    /* energy falling this far below its peak: not charging any more, whatever the state says */
    private static final double FALL_WH = 300.0;

    private final EvFileWorker worker;

    private boolean charging;        /* DC charging */
    private boolean known;           /* a valid charge state was seen since the start */
    private long lastMs = -1L;       /* previous call, -1 = none */
    private long offMs;              /* time without DC charging */

    private int chargeNo;            /* charges that are over */
    private boolean endDue = true;   /* the end was not reported yet; true at the start because of a
                                      * charge that ended while the MMI was off */
    private double firstSoc = Double.NaN;   /* first sample of this charge */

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

    EvChargeRecorder(EvFileWorker worker) {
        this.worker = worker;
    }

    /* overridden by the test to store at once */
    void emit(EvChargeLog.Event e) {
        worker.charge(e);
    }

    /** Outside temperature, used for the bands that end from now on. */
    void temperature(boolean valid, double celsius) {
        hasTemp = valid;
        tempC = celsius;
    }

    /** updateBatteryControlChargeState. valid = 1 when valid; -1 for a field that is missing. */
    void charge(long now, int valid, int mode, int state, int current) {
        boolean dc = valid == 1 && state == 2 && (mode == 2 || mode == 5);   /* 1 and 4 are AC */
        tick(now);
        if (charging && !dc) lastBand(now);
        if (valid == 1) known = true;
        amps = valid == 1 ? cleanAmps(current) : -1;
        if (dc) {
            if (!charging) hasSample = false;
            endDue = true;
            offMs = 0L;
        }
        charging = dc;
    }

    /** updateRDEnergyRange, raw: energy and full energy in 0.1 kWh, state 1 = valid, unit 0. */
    void energy(long now, int valid, float value, int state, float max, int maxState, int unit) {
        tick(now);
        /* written so that NaN fails as well */
        boolean ok = valid == 1 && state == 1 && maxState == 1 && unit == 0
                && max >= 100f && max <= 2000f && value > 0f && value <= max * 1.05f;
        if (ok && charging) sample(now, value * 100.0, max * 100.0);
    }

    /** Call at least every minute or so: moves the time on and ends a charge that is over. */
    void tick(long now) {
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
        if (offMs <= END_AFTER_MS || !endDue) return;
        endDue = false;
        EvChargeLog.Event e = new EvChargeLog.Event(chargeNo, firstSoc, -1, "," + (now / 1000L));
        chargeNo++;
        firstSoc = Double.NaN;
        emit(e);
    }

    private void sample(long now, double wh, double maxWh) {
        double soc = wh * 100.0 / maxWh;
        long step = now - sampleMs;

        if (hasSample && peakWh - wh > FALL_WH) {
            charging = false;        /* until the next charge state callback says otherwise */
            return;
        }
        if (!hasSample || step < 0L || step > MAX_STEP_MS) {
            bandOpen = false;
            peakWh = wh;
            nextEdge = 0;
            while (nextEdge <= LAST_EDGE && EvChargeLog.edge(nextEdge) <= soc) nextEdge++;
        }
        if (wh > peakWh) peakWh = wh;
        if (firstSoc != firstSoc) firstSoc = soc;

        /* Every earlier sample was below edge(nextEdge), so the division is safe. The energy is
         * interpolated on its own: a change of maxWh moves the edge, not the energy gained. */
        while (nextEdge <= LAST_EDGE && soc >= EvChargeLog.edge(nextEdge)) {
            double f = (EvChargeLog.edge(nextEdge) - sampleSoc) / (soc - sampleSoc);
            double atMs = sampleMs + f * step;
            double atWh = sampleWh + f * (wh - sampleWh);
            double atAmpMs = sampleAmpMs + f * (ampMs - sampleAmpMs);
            double atAmpSum = sampleAmpSum + f * (ampSum - sampleAmpSum);
            if (bandOpen && atMs > bandMs && atWh > bandWh) {
                band(now, nextEdge - 1, atMs - bandMs, atWh - bandWh, maxWh,
                        atAmpMs - bandAmpMs, atAmpSum - bandAmpSum);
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
    }

    /* the charge is over: the band in progress, if it is as good as complete */
    private void lastBand(long now) {
        if (!hasSample || !bandOpen || nextEdge > LAST_EDGE) return;
        bandOpen = false;
        if (sampleSoc < EvChargeLog.edge(nextEdge) - MAX_MISSING || sampleMs <= bandMs || sampleWh <= bandWh) return;
        band(now, nextEdge - 1, sampleMs - bandMs, sampleWh - bandWh, sampleWh * 100.0 / sampleSoc,
                sampleAmpMs - bandAmpMs, sampleAmpSum - bandAmpSum);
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

    private void band(long now, int band, double ms, double wh, double maxWh, double knownMs, double sum) {
        StringBuffer sb = new StringBuffer(80);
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
        emit(new EvChargeLog.Event(chargeNo, firstSoc, band, sb.toString()));
    }

    /** 0.5, -3.0: one decimal, never -0.0. */
    static String oneDecimal(double v) {
        long t = Math.round(v * 10.0);
        long a = Math.abs(t);
        return (t < 0L ? "-" : "") + (a / 10L) + "." + (a % 10L);
    }
}
