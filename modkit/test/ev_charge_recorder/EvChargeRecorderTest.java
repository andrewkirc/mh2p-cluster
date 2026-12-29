/*
 * Host test for EvChargeRecorder and EvChargeLog, and the replay mode. Run by
 * ../ev_charge_recorder_test.sh. Everything runs on one thread here; EvFileWorkerTest has the real one.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.util.ArrayList;
import java.util.List;

public final class EvChargeRecorderTest {

    private static int passed, failed;
    private static File dir;
    private static int files;

    public static void main(String[] a) throws Exception {
        if (a.length >= 4 && "replay".equals(a[0])) {
            replay(a[1], a[2], a[3], a.length > 4 ? Integer.parseInt(a[4]) : 1);
            return;
        }
        dir = new File(a[0]);
        plainCharge();
        lastBand();
        realisticCharge();
        maxEnergyMoves();
        restartMidCharge();
        restartAfterCharge();
        clockJump();
        details();
        clockSetWhileOff();
        unplugReplug();
        acNever();
        invalidValues();
        currentCodes();
        staleState();
        damagedFile();
        fileErrors();
        trimming();
        powerLossWhileTrimming();
        copyAtStart();
        lostEnd();
        neverTooLarge();
        oldFileCannotComeBack();
        check("the copy always was the file and Z1, " + copies + " times", copyWrong == null && copies > 100);
        if (copyWrong != null) System.out.println("    " + copyWrong);
        check("the file never was above 64000 bytes, largest " + largest, largest <= 64000L && largest > 63000L);
        System.out.println(passed + " passed, " + failed + " failed");
        if (failed > 0) System.exit(1);
    }

    /* ---- recorder and store without the thread between them ---- */

    private static int copies;
    private static String copyWrong;
    private static long largest;

    private static class Rec extends EvChargeRecorder {
        final String f;
        final EvFiles files;
        final EvChargeLog log;
        int errors;
        Exception last;
        Rec(String f, EvFiles files) {
            super(null);
            this.f = f;
            this.files = files;
            log = new EvChargeLog(files, f, f + ".ram");
        }
        void emit(EvChargeLog.Event e) {
            try {
                log.add(e);
                copyIsRight(f);
            } catch (Exception x) {
                errors++;
                last = x;
            }
            largest = Math.max(largest, new File(f).length());
        }
    }

    private static Rec rec(String f) { return new Rec(f, new EvFiles()); }

    private static boolean copyIsRight(String f) throws Exception {
        String s = new File(f).exists() ? read(f) : "";
        copies++;
        boolean ok = read(f + ".ram").equals(s + (s.length() == 0 || s.endsWith("\n") ? "" : "\n") + "Z1\n");
        if (!ok && copyWrong == null) copyWrong = f;
        return ok;
    }

    /* ---- a car ---- */

    /* Seconds each band takes. All multiples of the 5 s sample step, so that the edges fall on
     * samples and the expected power is exact: 5 % of the full energy / time. */
    private static final int[] SECS = { 200, 200, 200, 200, 200, 200, 200, 200, 200, 200,
            200, 180, 185, 190, 225, 250, 310, 400, 450, 800 };

    private static class Car {
        final Rec r;
        long now = 1000000L;
        double max = 75000.0;
        double soc;
        Car(Rec r, double soc) { this.r = r; this.soc = soc; }

        static double watts(int band) { return 3750.0 * 3600.0 / SECS[band]; }
        static int band(double soc) { return Math.min(19, (int) Math.floor(soc / 5.0 + 1e-9)); }

        void state(int mode, int state, int amps) throws Exception { r.charge(now, 1, mode, state, amps); }
        void energy() throws Exception {
            r.energy(now, 1, (float) (soc * max / 10000.0), 1, (float) (max / 100.0), 1, 0);
        }
        /* moves on by 5 s of charging */
        void step() throws Exception {
            soc += 5.0 / SECS[band(soc)] * 5.0;
            now += 5000L;
            energy();
        }
        void to(double end) throws Exception {
            while (soc < end - 1e-6) step();
        }
        void wait(int seconds) throws Exception {
            for (int t = 0; t < seconds; t += 10) { now += 10000L; r.tick(now); }
        }
    }

    private static void plainCharge() throws Exception {
        String f = file();
        Rec r = rec(f);
        Car c = new Car(r, 54.0);
        r.temperature(true, 0.4);
        c.state(0, 1, 0);
        c.energy();
        c.state(2, 1, 254);
        c.state(2, 2, 130);
        c.energy();
        c.to(60.0);
        c.state(5, 2, 130);          /* 2 -> 5 as in the real log: still the same charge */
        c.to(91.0);
        c.state(0, 1, 0);
        c.wait(110);
        check("plain: no E1 before 120 s", !read(f).endsWith("E1,1," + c.now / 1000L + "\n"));
        c.wait(20);
        String[] l = lines(f);
        check("plain: bands 11..17 and E1, got " + l.length, l.length == 8);
        for (int i = 0; i < 7 && i < l.length; i++) {
            String[] p = fields(l[i]);
            int band = 11 + i;
            check("plain: line " + l[i], p.length == 9 && p[0].equals("C1") && p[1].equals("1")
                    && p[2].equals("" + band) && near(p[3], Car.watts(band), 1.0)
                    && p[4].equals("" + SECS[band]) && p[5].equals("0.4") && p[6].equals("75000")
                    && p[7].equals("130"));
        }
        check("plain: ends with E1", l[l.length - 1].startsWith("E1,1,"));
        c.wait(600);
        check("plain: only one E1", lines(f).length == 8);
    }

    /* The car stops at "80 %" with 79 point something by energy: that band counts, with the power of
     * the part there was. More than 1 point missing: it does not. */
    private static void lastBand() throws Exception {
        String f = file();
        Car c = charge(f, 68.0, 79.2);
        check("last band: not before the end", lines(f).length == 1);
        c.state(0, 1, 0);
        String[] l = lines(f);
        check("last band: 75 to 79.2 % is stored", l.length == 2 && l[1].startsWith("C1,1,15,"));
        check("last band: its power", near(fields(l[1])[3], Car.watts(15), 200.0));
        c.wait(60);
        c.state(2, 2, 130);
        c.energy();
        c.to(86.0);
        c.state(0, 1, 0);
        l = lines(f);
        check("last band: going on does not store it twice", l.length == 3 && l[2].startsWith("C1,1,16,"));
        c.wait(130);
        check("last band: then E1", lines(f).length == 4 && lines(f)[3].startsWith("E1,1,"));

        f = file();
        c = charge(f, 68.0, 78.8);
        c.state(0, 1, 0);
        check("last band: 78.8 % is too short", lines(f).length == 1);
        /* the MMI restarts right after it: the same charge */
        f = file();
        c = charge(f, 68.0, 79.2);
        c.state(0, 1, 0);
        c = charge(f, 79.2, 86.0);
        l = lines(f);
        check("last band: restart at 79.2 % goes on", l.length == 3 && l[2].startsWith("C1,1,16,"));
    }

    /* 0.05 kWh steps like the car's, a callback only when the value changes, late by up to 2 s */
    private static void realisticCharge() throws Exception {
        String f = file();
        Rec r = rec(f);
        long now = 5000L;
        double wh = 40000.0, max = 75000.0;
        float last = 0f;
        java.util.Random rnd = new java.util.Random(1);
        r.charge(now, 1, 2, 2, 100);
        long due = 0L;
        while (wh < 75000.0 * 0.995) {
            double w = 80000.0 - 60000.0 * wh / max;
            wh += w * 0.1 / 3600.0;
            now += 100L;
            float v = (float) (Math.floor(wh / 50.0) * 0.5);
            if (v != last && due == 0L) due = now + rnd.nextInt(2000);
            if (due != 0L && now >= due) {
                r.energy(now, 1, v, 1, 750f, 1, 0);
                last = v;
                due = 0L;
            }
        }
        String[] l = lines(f);
        check("realistic: bands 11..19, got " + l.length, l.length == 9);
        boolean ok = true;
        for (int i = 0; i < l.length; i++) {
            String[] p = fields(l[i]);
            double from = Integer.parseInt(p[2]) * 0.05, to = p[2].equals("19") ? 0.99 : from + 0.05;
            double mean = 60000.0 * (to - from) / Math.log((80000.0 - 60000.0 * from) / (80000.0 - 60000.0 * to));
            if (!near(p[3], mean, mean * 0.02)) { ok = false; System.out.println("    " + l[i] + " wanted " + mean); }
        }
        check("realistic: power within 2 %", ok);
        check("realistic: no temperature is NA", fields(l[0])[5].equals("NA"));
    }

    /* Full energy rises and wobbles, so the state of charge falls back over edges just crossed. */
    private static void maxEnergyMoves() throws Exception {
        String f = file();
        Rec r = rec(f);
        double wh = 39000.0, max = 73250.0;
        long now = 20000L;
        r.charge(now, 1, 2, 2, 140);
        int n = 0, backwards = 0;
        double lastSoc = 0.0;
        while (wh < 69000.0) {
            now += 5000L;
            wh += 100.0;             /* 72 kW */
            n++;
            max = 73250.0 + n * 8.0 + (n % 4 < 2 ? 0.0 : 500.0);
            double soc = wh / max;
            if (soc < lastSoc) backwards++;
            lastSoc = soc;
            r.energy(now, 1, (float) (wh / 100.0), 1, (float) (max / 100.0), 1, 0);
        }
        String[] l = lines(f);
        boolean ok = l.length == 7 && backwards > 20;
        for (int i = 0; i < l.length; i++) {
            String[] p = fields(l[i]);
            ok &= p[2].equals("" + (11 + i)) && near(p[3], 72000.0, 1.0);
        }
        check("full energy moves: each band once, power stays right (" + backwards + " steps back)", ok);
    }

    private static void restartMidCharge() throws Exception {
        String f = file();
        Car c = charge(f, 42.0, 57.0);
        check("restart: two bands before", lines(f).length == 2);
        /* restarted inside band 11: clock at 0 again, charge state first unknown */
        Car d = new Car(rec(f), 61.0);
        d.now = 11000L;
        d.r.charge(d.now, 2, -1, -1, -1);
        d.energy();
        d.state(5, 2, 130);
        d.energy();
        d.to(71.0);
        String[] l = lines(f);
        check("restart: goes on as session 1, band 13 only", l.length == 3 && l[2].startsWith("C1,1,13,"));
        /* more than 15 points above the last band's end, and below it: a new session */
        d = charge(f, 86.0, 96.0);
        check("restart: 16 points on is a new session", lines(f)[3].startsWith("C1,2,18,"));
        d = charge(f, 80.0, 91.0);
        check("restart: below the last band is a new session", lines(f)[4].startsWith("C1,3,17,"));
        d = charge(f, 90.0, 99.5);
        l = lines(f);
        check("restart: exactly at the last band's end goes on", l.length == 6 && l[5].startsWith("C1,3,19,")
                && fields(l[5])[4].equals("640") && near(fields(l[5])[3], Car.watts(19), 1.0));
    }

    private static void restartAfterCharge() throws Exception {
        String f = file();
        charge(f, 42.0, 57.0);
        Car d = new Car(rec(f), 57.0);
        d.now = 11000L;
        d.wait(300);
        check("off after a restart: no E1 while the state is unknown", lines(f).length == 2);
        d.state(0, 1, 0);
        d.wait(130);
        check("off after a restart: E1 for the open session", lines(f).length == 3 && lines(f)[2].startsWith("E1,1,"));
        d.wait(300);
        check("off after a restart: only once", lines(f).length == 3);
        charge(f, 57.0, 66.0);
        check("after E1 a new session", lines(f)[3].startsWith("C1,2,12,"));
    }

    private static void clockJump() throws Exception {
        long[] jump = { 1700000000000L, -500000L, 121000L };
        for (int i = 0; i < jump.length; i++) {
            String f = file();
            Car c = charge(f, 52.0, 62.0);        /* band 11 written, in band 12 */
            c.now += jump[i];
            c.to(72.0);
            String[] l = lines(f);
            check("clock jump " + jump[i] + ": band 12 dropped, 11 and 13 exact", l.length == 2
                    && l[0].startsWith("C1,1,11,") && l[1].startsWith("C1,1,13,")
                    && near(fields(l[1])[3], Car.watts(13), 1.0) && fields(l[1])[4].equals("190")
                    && fields(l[1])[7].equals("130"));
        }
    }

    /* what is easy to break without a wrong line in the plain charge */
    private static void details() throws Exception {
        /* the car sits idle before it says that the charge is over: that time is not charging */
        String f = file();
        Car c = charge(f, 68.0, 79.2);
        c.wait(100);
        c.state(0, 1, 0);
        check("details: idle time at the end does not count", near(fields(lines(f)[1])[3], Car.watts(15), 200.0));
        /* two breaks of 80 s are not one of 160 s */
        f = file();
        c = charge(f, 52.0, 61.0);
        for (int i = 0; i < 2; i++) {
            c.state(0, 1, 0);
            c.wait(80);
            c.state(2, 2, 130);
            c.wait(10);
        }
        check("details: breaks do not add up", lines(f).length == 1);
        /* the current is known for less than half of the band */
        f = file();
        c = charge(f, 59.0, 60.0);
        c.to(61.0);
        c.state(5, 2, 255);
        c.to(65.0);
        check("details: current known for a fifth is NA", fields(lines(f)[0])[7].equals("NA"));
        /* a small step back of the clock */
        f = file();
        c = charge(f, 59.0, 62.0);
        c.now -= 60000L;
        c.to(71.0);
        check("details: clock 60 s back drops the band", lines(f).length == 1 && lines(f)[0].startsWith("C1,1,13,"));
    }

    private static void clockSetWhileOff() throws Exception {
        String f = file();
        Car c = charge(f, 52.0, 61.0);
        c.state(0, 1, 0);
        c.now += 1700000000000L;
        c.r.tick(c.now);
        check("clock set while off: no E1 at once", lines(f).length == 1);
        c.wait(80);
        check("clock set while off: E1 later", lines(f).length == 2);
    }

    private static void unplugReplug() throws Exception {
        String f = file();
        Car c = charge(f, 52.0, 63.0);
        c.state(0, 1, 0);
        c.wait(60);
        c.state(2, 2, 130);
        c.energy();
        c.to(72.0);
        check("replug after 60 s: same session, no broken band", lines(f).length == 2 && lines(f)[1].startsWith("C1,1,13,"));
        c.state(0, 1, 0);
        c.wait(130);
        c.state(2, 2, 130);
        c.energy();
        c.to(81.0);
        String[] l = lines(f);
        check("replug after 130 s: E1, then session 2", l.length == 4 && l[2].startsWith("E1,1,") && l[3].startsWith("C1,2,15,"));
        c.state(0, 1, 0);
        c.wait(300);
        check("second charge has its E1 too", lines(f).length == 5 && lines(f)[4].startsWith("E1,2,"));
        /* driven down to 40 % and charged again */
        c.soc = 40.0;
        c.state(2, 2, 130);
        c.energy();
        c.to(51.0);
        check("charge after a drive", lines(f).length == 6 && lines(f)[5].startsWith("C1,3,9,"));
        eventsCount();
        /* unplugged before the first band was full: nothing to end */
        f = file();
        c = charge(f, 52.0, 57.0);
        c.state(0, 1, 0);
        c.wait(200);
        check("no band, no E1", !new File(f).exists());
    }

    /* what the store gets to tell the charges apart when an event is lost */
    private static void eventsCount() throws Exception {
        final StringBuffer got = new StringBuffer();
        Car c = new Car(new Rec("unused", new EvFiles()) {
            void emit(EvChargeLog.Event e) { got.append(e.charge + " " + Math.round(e.firstSoc) + " " + e.band + "|"); }
        }, 54.0);
        for (int i = 0; i < 2; i++) {
            c.state(2, 2, 130);
            c.energy();
            c.to(i == 0 ? 66.0 : 81.0);
            c.state(0, 1, 0);
            c.wait(300);
            c.soc = 73.0;
        }
        c.state(2, 2, 130);
        c.state(0, 1, 0);
        c.wait(300);
        /* Math.round(NaN) is 0: there was no sample */
        check("events: " + got, got.toString().equals("0 54 11|0 54 12|0 54 -1|1 73 15|1 73 -1|2 0 -1|"));
    }

    private static void acNever() throws Exception {
        String f = file();
        int[] modes = { 0, 1, 3, 4 };
        for (int i = 0; i < modes.length; i++) {
            Car c = new Car(rec(f), 41.0);
            c.state(modes[i], 2, 32);
            c.to(62.0);
            c.state(0, 1, 0);
            c.wait(200);
        }
        Car c = new Car(rec(f), 41.0);
        c.state(2, 1, 100);          /* DC, but not charging yet */
        c.to(62.0);
        check("AC, conditioning and not yet charging: nothing written", !new File(f).exists());
        c = charge(f, 52.0, 62.0);
        c.state(4, 2, 32);
        c.to(80.0);
        check("DC then AC: the DC band, then E1", lines(f).length == 2 && lines(f)[1].startsWith("E1,1,"));
    }

    private static void invalidValues() throws Exception {
        String f = file();
        Rec r = rec(f);
        Car c = new Car(r, 54.0);
        c.state(5, 2, 130);
        c.energy();
        while (c.soc < 66.0) {
            c.step();
            /* none of these may count as a sample */
            r.energy(c.now, 1, 3276.75f, 4, 3276.75f, 4, 0);
            r.energy(c.now, 1, 3276.75f, 1, 750f, 1, 0);
            r.energy(c.now, 1, Float.NaN, -1, Float.NaN, -1, -1);
            r.energy(c.now, 1, Float.NaN, 1, 750f, 1, 0);
            r.energy(c.now, 1, 700f, 1, Float.NaN, 1, 0);
            r.energy(c.now, 1, 0f, 1, 750f, 1, 0);
            r.energy(c.now, 2, 700f, 1, 750f, 1, 0);
            r.energy(c.now, 1, 700f, 1, 750f, 1, 1);
            r.energy(c.now, 1, 700f, 1, 50f, 1, 0);
        }
        String[] l = lines(f);
        check("invalid energies are ignored", l.length == 2 && fields(l[0])[4].equals("180") && fields(l[1])[4].equals("185"));
    }

    private static void currentCodes() throws Exception {
        String f = file();
        Rec r = rec(f);
        Car c = new Car(r, 54.0);
        c.state(2, 2, 254);
        c.state(2, 2, 240);
        c.energy();
        c.to(56.8);
        c.state(5, 2, 100);          /* 65 of 180 s without a current, then 100 A, later 200 A */
        c.to(58.4);
        c.state(5, 2, 254);
        c.now += 1000L;
        c.state(5, 2, 240);
        c.now += 1000L;
        c.state(5, 2, 200);
        c.now -= 2000L;
        c.to(60.0);
        String[] p = fields(lines(f)[0]);
        check("current: codes left out, weighted by time, got " + p[7], near(p[7], 150.0, 5.0));
        c.state(5, 2, 255);
        c.to(65.0);
        check("current: only codes is NA", fields(lines(f)[1])[7].equals("NA"));
        c.state(5, 2, 240);          /* after a code it does not count */
        c.state(5, 2, 239);
        c.state(5, 2, 240);          /* a real one */
        c.to(70.0);
        check("current: a real 240 A counts", fields(lines(f)[2])[7].equals("240"));
        c.r.temperature(true, -0.04);
        c.state(5, 2, -1);
        c.to(75.0);
        check("current missing is NA, temperature never -0.0", lines(f)[3].indexOf(",0.0,75000,NA,") > 0);
    }

    private static void staleState() throws Exception {
        String f = file();
        Car c = charge(f, 52.0, 62.0);
        c.soc -= 0.2; c.now += 5000L; c.energy();     /* 150 Wh: just a wobble */
        c.soc += 0.2;
        c.to(66.0);
        check("small dip: charge goes on", lines(f).length == 2);
        c.soc -= 0.6; c.now += 5000L; c.energy();     /* 450 Wh, and no charge state callback */
        c.wait(130);
        check("energy falls: charge is over", lines(f).length == 3 && lines(f)[2].startsWith("E1,1,"));
        c.to(76.0);
        check("energy falls: nothing until a new charge state", lines(f).length == 3);
        c.state(5, 2, 130);
        c.energy();
        c.to(86.0);
        check("new charge state: session 2", lines(f).length == 4 && lines(f)[3].startsWith("C1,2,16,"));
    }

    private static void damagedFile() throws Exception {
        String f = file();
        byte[] junk = new byte[3000];
        new java.util.Random(7).nextBytes(junk);
        FileOutputStream os = new FileOutputStream(f);
        os.write("C1,3,10,60000,225,0.5,75000,120,100\nE1,4\nC1,99,x,60000,225,0.5,75000,120,100\n".getBytes());
        os.write("C1,99999999999999999999,10,1,1,1,1,1,1\nC1,4000000000,10,1,1,1,1,1,1\n".getBytes());
        os.write(junk);
        os.write("\nE1,7,200\nC1,8,3,600".getBytes());    /* cut off by a power loss */
        os.close();
        charge(f, 52.0, 61.0);
        String s = read(f);
        check("damaged file: next session is 8, on a line of its own",
                s.indexOf("\nC1,8,3,600\nC1,8,11,") > 0 && s.endsWith("\n"));
        f = file();
        new FileOutputStream(f).close();
        charge(f, 52.0, 61.0);
        check("empty file: session 1", lines(f).length == 1 && lines(f)[0].startsWith("C1,1,11,"));
    }

    private static void fileErrors() throws Exception {
        String f = file();
        final boolean[] full = { true };
        Rec r = new Rec(f, new EvFiles() {
            void write(String name, boolean append, byte[] data) throws Exception {
                if (full[0]) throw new java.io.IOException("disk full");
                super.write(name, append, data);
            }
        });
        Car c = new Car(r, 54.0);
        c.state(5, 2, 130);
        c.energy();
        c.to(61.0);
        int errors = r.errors;
        full[0] = false;
        c.to(66.0);
        String[] l = lines(f);
        check("cannot write: reported once, next band exact", errors == 1 && l.length == 1
                && l[0].startsWith("C1,1,12,") && fields(l[0])[4].equals("185"));
        full[0] = true;
        c.state(0, 1, 0);
        c.wait(300);
        check("cannot write E1: tried once", r.errors == 2);
        /* the folder is missing */
        r = rec(new File(dir, "nowhere/evcharge.log").getPath());
        c = new Car(r, 54.0);
        c.state(5, 2, 130);
        c.energy();
        c.to(71.0);
        check("folder missing: one error per band", r.errors == 3);
        /* there, but not readable: must not start again at session 1 */
        File d = new File(file());
        d.mkdir();
        c = charge(d.getPath(), 54.0, 61.0);
        check("unreadable: an error, no copy", c.r.errors == 1 && !new File(d.getPath() + ".ram").exists());
    }

    /* a file just under the limit: the next line makes it trim */
    private static String fullFile(int[] last) throws Exception {
        String f = file();
        FileOutputStream os = new FileOutputStream(f);
        int size = 0, n = 0;
        while (size < 59950) {
            byte[] b = ("C1," + (1 + n / 10) + "," + n % 10 + ",60000,225,0.5,75000,120," + (100000 + n) + "\n").getBytes();
            if (size + b.length > 60000) break;
            os.write(b);
            size += b.length;
            n++;
        }
        os.write(("E1," + (1 + n / 10) + ",999\n").getBytes());
        os.close();
        last[0] = 1 + n / 10;
        return f;
    }

    private static void trimming() throws Exception {
        int[] last = new int[1];
        String f = fullFile(last);
        String before = read(f);
        Car c = charge(f, 52.0, 61.0);
        String s = read(f);
        check("trim: " + before.length() + " -> " + s.length(), s.length() <= 40000 && s.length() > 39900);
        check("trim: starts at a line, keeps the newest", s.startsWith("C1,") && fields(lines(f)[0]).length == 9
                && (before + s.substring(s.lastIndexOf("C1,"))).endsWith(s));
        check("trim: session goes on", s.substring(s.lastIndexOf("C1,")).startsWith("C1," + (last[0] + 1) + ",11,"));
        check("trim: old file kept until the next line", new File(f + ".old").exists() && !new File(f + ".tmp").exists());
        c.to(66.0);
        check("trim: then removed, same session", !new File(f + ".old").exists()
                && read(f).substring(s.length()).startsWith("C1," + (last[0] + 1) + ",12,"));
    }

    private static void powerLossWhileTrimming() throws Exception {
        /* just after the trim: the new file lost its end */
        int[] lastFull = new int[1];
        String cut = fullFile(lastFull);
        charge(cut, 52.0, 61.0);
        byte[] part = read(cut).substring(0, 12000).getBytes();
        FileOutputStream cutOs = new FileOutputStream(cut);
        cutOs.write(part);
        cutOs.close();
        charge(cut, 52.0, 61.0);
        String after = read(cut);
        check("trim, power loss after it: the full file comes back", after.length() > 35000
                && after.substring(after.lastIndexOf("C1,")).startsWith("C1," + (lastFull[0] + 2) + ","));
        /* stop at the 1st write of .tmp, the 1st rename and the 2nd rename */
        for (int stop = 0; stop < 3; stop++) {
            int[] last = new int[1];
            final String f = fullFile(last);
            String before = read(f);
            final int at = stop;
            final int[] renames = { 0 };
            Rec r = new Rec(f, new EvFiles() {
                boolean dead;
                void write(String name, boolean append, byte[] data) throws Exception {
                    if (dead) throw new Error("dead");
                    if (at == 0 && name.endsWith(".tmp")) {
                        dead = true;
                        byte[] half = new byte[data.length / 2];
                        System.arraycopy(data, 0, half, 0, half.length);
                        super.write(name, append, half);
                        throw new Error("power loss");
                    }
                    super.write(name, append, data);
                }
                boolean rename(String from, String to) {
                    if (++renames[0] == at) throw new Error("power loss");
                    return super.rename(from, to);
                }
            });
            Car c = new Car(r, 54.0);
            c.state(5, 2, 130);
            c.energy();
            boolean lost = false;
            try { c.to(61.0); } catch (Error e) { lost = true; }
            check("power loss " + stop + " while trimming happened", lost);
            charge(f, 62.0, 71.0);
            String s = read(f);
            check("power loss " + stop + ": nothing newer than the limit lost", s.length() > 39900
                    && s.indexOf("C1," + (last[0] + 1) + ",11,") > 0 && s.indexOf("C1," + (last[0] + 1) + ",13,") > 0
                    && before.length() > 59900);
        }
        /* the new file never reached the disk: empty, .old still there */
        int[] last = new int[1];
        String f = fullFile(last);
        charge(f, 52.0, 61.0);
        new FileOutputStream(f).close();
        charge(f, 62.0, 71.0);
        check("power loss right after trimming: old file comes back", read(f).length() > 39900
                && read(f).indexOf("C1," + (last[0] + 1) + ",13,") > 0);
    }

    private static void copyAtStart() throws Exception {
        String f = file();
        new EvChargeLog(new EvFiles(), f, f + ".ram").copy();
        check("copy at the start: no history is just Z1", read(f + ".ram").equals("Z1\n") && !new File(f).exists());
        put(f, "C1,3,10,60000,225,0.5,75000,120,100\nC1,3,11,600");
        new EvChargeLog(new EvFiles(), f, f + ".ram").copy();
        check("copy at the start: a cut line does not swallow Z1", copyIsRight(f) && read(f + ".ram").endsWith("600\nZ1\n"));
        /* power went away in the middle of trimming */
        put(f + ".old", read(f));
        new File(f).delete();
        new EvChargeLog(new EvFiles(), f, f + ".ram").copy();
        check("copy at the start: history from .old", copyIsRight(f) && read(f).startsWith("C1,3,10,"));
        /* the copy fails once: the next event repeats it, even one that stores nothing */
        final boolean[] fail = { true };
        Rec r = new Rec(f, new EvFiles() {
            void write(String name, boolean append, byte[] data) throws Exception {
                if (fail[0] && name.endsWith(".ram")) throw new java.io.IOException("no room");
                super.write(name, append, data);
            }
        });
        r.emit(new EvChargeLog.Event(0, 60.0, 12, ",1,2,NA,3,NA,4"));
        fail[0] = false;
        check("copy failed: the line is stored", r.errors == 1 && read(f).endsWith("\nC1,3,12,1,2,NA,3,NA,4\n") && read(f + ".ram").indexOf(",12,") < 0);
        r.emit(new EvChargeLog.Event(1, Double.NaN, -1, ",5"));
        check("copy failed: made up for later", r.errors == 1 && read(f + ".ram").indexOf(",12,") > 0);
        /* the same when it is the first copy that fails */
        r = new Rec(f, r.files);
        new File(f + ".ram").delete();
        fail[0] = true;
        try { r.log.copy(); } catch (java.io.IOException e) { r.errors++; }
        fail[0] = false;
        r.emit(new EvChargeLog.Event(1, Double.NaN, -1, ",5"));
        check("first copy failed: made up for later", r.errors == 1 && read(f + ".ram").indexOf(",12,") > 0);
        /* larger than it should ever be */
        f = file();
        StringBuffer sb = new StringBuffer();
        for (int i = 0; i < 3000; i++) sb.append("C1,7,10,60000,225,0.5,75000,120," + (1000 + i) + "\n");
        put(f, sb.toString());
        r = rec(f);
        r.log.copy();
        check("too large at the start: only the end is copied", read(f + ".ram").length() < 64100 && read(f + ".ram").endsWith(",3999\nZ1\n"));
        r.emit(new EvChargeLog.Event(0, 90.0, 18, ",1,2,NA,3,NA,4"));
        check("too large at the start: trimmed first", r.errors == 0 && read(f).length() < 41000 && read(f).endsWith("\nC1,8,18,1,2,NA,3,NA,4\n"));
    }

    /* the queue was full when the charge ended: its event never came */
    private static void lostEnd() throws Exception {
        String f = file();
        Rec r = rec(f);
        r.emit(new EvChargeLog.Event(0, 52.0, 11, ",1,2,NA,3,NA,4"));
        r.emit(new EvChargeLog.Event(1, 57.0, 12, ",1,2,NA,3,NA,4"));
        r.emit(new EvChargeLog.Event(1, 57.0, -1, ",9"));
        check("end lost: the next charge is a new session", read(f).endsWith("\nC1,2,12,1,2,NA,3,NA,4\nE1,2,9\n"));
        /* also when it is the first event after a restart */
        put(f, "C1,3,10,60000,225,0.5,75000,120,100\n");
        r = rec(f);
        r.emit(new EvChargeLog.Event(1, 57.0, 12, ",1,2,NA,3,NA,4"));
        check("end lost after a restart: a new session", read(f).endsWith("\nC1,4,12,1,2,NA,3,NA,4\n"));
    }

    private static final String[] TROUBLE = { "rename fails", "the 2nd rename fails", "the temp file cannot be written",
            "the temp file is short", "the disk is full" };

    /* a nearly full file that cannot be trimmed: it grows to the limit and not further */
    private static void neverTooLarge() throws Exception {
        for (int kind = 0; kind < TROUBLE.length; kind++) {
            final int k = kind;
            final boolean[] on = { true };
            final String f = fullFile(new int[1]);
            Rec r = new Rec(f, new EvFiles() {
                void write(String name, boolean append, byte[] data) throws Exception {
                    boolean tmp = name.endsWith(".tmp");
                    if (on[0] && ((tmp && (k == 2 || k == 3)) || (k == 4 && new File(f).length() > 59900L && !name.endsWith(".ram")))) {
                        byte[] half = new byte[k == 2 ? 0 : data.length / 2];
                        System.arraycopy(data, 0, half, 0, half.length);
                        super.write(name, append, half);
                        if (k == 3) return;
                        throw new java.io.IOException("no space");
                    }
                    super.write(name, append, data);
                }
                boolean rename(String from, String to) {
                    if (on[0] && (k == 0 || (k == 1 && from.endsWith(".tmp")))) return false;
                    return super.rename(from, to);
                }
            });
            String full = "";
            int fulls = 0;
            boolean ok = true;
            int seen = 0;
            for (int i = 0; i < 300; i++) {
                r.emit(new EvChargeLog.Event(i / 10, 50.0, i % 10, ",60000,225,0.5,75000,120," + (100000 + i)));
                if (r.errors != seen && String.valueOf(r.last).indexOf("is full") > 0) { fulls++; full = r.last.getMessage().substring(f.length()); }
                seen = r.errors;
                ok &= new File(f).length() <= 64000L;
            }
            String s = read(f);
            check(TROUBLE[k] + ": stops at " + s.length(), ok && s.length() > 60000 && s.length() <= 64000);
            check(TROUBLE[k] + ": said once: " + full, fulls == 1);
            on[0] = false;
            r.emit(new EvChargeLog.Event(9999, 50.0, 3, ",60000,225,0.5,75000,120,999999"));
            s = read(f);
            check(TROUBLE[k] + ": goes on afterwards", s.length() < 41000 && s.endsWith(",3,60000,225,0.5,75000,120,999999\n")
                    && Integer.parseInt(fields(s.substring(s.lastIndexOf("C1,")))[1]) > 100);
            check(TROUBLE[k] + ": the full file stays until the next line", new File(f + ".old").length() > 60000L);
            if (k != 0) continue;
            on[0] = true;
            seen = r.errors;
            fulls = 0;
            for (int i = 0; i < 700; i++) {
                r.emit(new EvChargeLog.Event(10000, 50.0, i % 20, ",60000,225,0.5,75000,120,999999"));
                if (r.errors != seen && String.valueOf(r.last).indexOf("is full") > 0) fulls++;
                seen = r.errors;
            }
            check(TROUBLE[k] + " again: said again", fulls == 1);
        }
    }

    /* .old holds the history and cannot be renamed back: nothing may start again at session 1 */
    private static void oldFileCannotComeBack() throws Exception {
        final boolean[] on = { true };
        String f = file();
        put(f + ".old", "C1,41,10,60000,225,0.5,75000,120,100\nE1,41,200\n");
        Rec r = new Rec(f, new EvFiles() {
            boolean rename(String from, String to) { return !on[0] && super.rename(from, to); }
        });
        r.emit(new EvChargeLog.Event(0, 50.0, 3, ",1,2,NA,3,NA,4"));
        check(".old cannot come back: nothing stored, nothing lost", r.errors == 1 && !new File(f).exists()
                && new File(f + ".old").exists() && !new File(f + ".ram").exists());
        on[0] = false;
        r.emit(new EvChargeLog.Event(0, 50.0, 4, ",1,2,NA,3,NA,4"));
        check(".old came back: numbers go on", read(f).endsWith("E1,41,200\nC1,42,4,1,2,NA,3,NA,4\n"));
    }

    private static void put(String f, String s) throws Exception {
        FileOutputStream os = new FileOutputStream(f);
        os.write(s.getBytes("ISO-8859-1"));
        os.close();
    }

    /* a new recorder charging from .. to at 130 A, still plugged in */
    private static Car charge(String f, double from, double to) throws Exception {
        Car c = new Car(rec(f), from);
        c.state(5, 2, 130);
        c.energy();
        c.to(to);
        return c;
    }

    /* ---- replay ---- */

    /* t_s,energy_kwh,max_kwh,mode,state,current_a: an empty field is "not available" */
    private static void replay(String csv, String temp, String out, int runs) throws Exception {
        List rows = new ArrayList();
        BufferedReader in = new BufferedReader(new FileReader(csv));
        String line;
        while ((line = in.readLine()) != null) {
            line = line.trim();
            if (line.length() == 0 || !(Character.isDigit(line.charAt(0)) || line.charAt(0) == '-')) continue;
            String[] p = line.split(",", -1);
            if (p.length != 6) throw new IllegalArgumentException("not 6 fields: " + line);
            double[] v = new double[6];
            for (int i = 0; i < 6; i++) v[i] = p[i].trim().length() == 0 ? Double.NaN : Double.parseDouble(p[i].trim());
            rows.add(v);
        }
        in.close();
        if (rows.isEmpty()) throw new IllegalArgumentException("no samples in " + csv);
        /* the output is the copy for evroute.so: the history and Z1 */
        if (new File(out).exists() && read(out).endsWith("Z1\n")) put(out, read(out).substring(0, read(out).length() - 3));
        int before = lines(out).length;
        Rec r = rec(out);
        r.log.copy();
        if (!"NA".equals(temp)) r.temperature(true, Double.parseDouble(temp));
        long shift = 0L, now = 0L;
        for (int run = 0; run < runs; run++) {
            r.charge(shift, 1, 0, 1, 0);
            for (int i = 0; i < rows.size(); i++) {
                double[] v = (double[]) rows.get(i);
                now = shift + Math.round(v[0] * 1000.0);
                r.charge(now, 1, code(v[3]), code(v[4]), code(v[5]));
                r.energy(now, 1, (float) (v[1] * 10.0), 1, (float) (v[2] * 10.0), 1, 0);
            }
            now += 1000L;
            r.charge(now, 1, 0, 1, 0);
            for (int i = 0; i < 14; i++) { now += 10000L; r.tick(now); }
            shift = now + 3600000L;
        }
        int after = lines(out).length;
        if (r.errors > 0) throw r.last;
        if (!copyIsRight(out)) throw new IllegalStateException("the copy is not the history and Z1");
        new File(out + ".old").delete();
        if (!new File(out + ".ram").renameTo(new File(out))) throw new IllegalStateException("cannot write " + out);
        System.out.println("replay: " + rows.size() + " samples x " + runs + ", " + (after - before)
                + " lines added to " + out + (before > 0 ? " (had " + before + ")" : ""));
    }

    private static int code(double v) { return v != v ? -1 : (int) Math.round(v); }

    /* ---- helpers ---- */

    private static String file() { return new File(dir, "evcharge" + (files++) + ".log").getPath(); }

    private static String read(String f) throws Exception {
        byte[] b = new byte[(int) new File(f).length()];
        FileInputStream in = new FileInputStream(f);
        int got = 0;
        while (got < b.length) got += in.read(b, got, b.length - got);
        in.close();
        return new String(b, "ISO-8859-1");
    }

    private static String[] lines(String f) throws Exception {
        return new File(f).exists() && new File(f).length() > 0 ? read(f).split("\n") : new String[0];
    }

    private static String[] fields(String line) { return line.split(",", -1); }

    private static boolean near(String v, double want, double tolerance) {
        return Math.abs(Double.parseDouble(v) - want) <= tolerance;
    }

    private static void check(String what, boolean ok) {
        if (ok) passed++; else failed++;
        System.out.println((ok ? "PASS " : "FAIL ") + what);
    }
}
