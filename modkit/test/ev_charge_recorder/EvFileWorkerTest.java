/*
 * Host test for EvFileWorker with its real thread: order, slow and failing files, a full queue, the
 * size of evdata.log. Run by ../ev_charge_recorder_test.sh.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;

public final class EvFileWorkerTest {

    private static int passed, failed, files, marks;
    private static File dir;

    /* Files that can be held up or fail. */
    private static final class Disk extends EvFiles {
        boolean held, waiting, noRename;
        Throwable fail;               /* thrown by the next write */
        boolean shortWrites;
        synchronized void hold(boolean on) { held = on; notifyAll(); }
        synchronized void untilWaiting() throws Exception {
            if (!waiting) wait(5000L);
            if (!waiting) throw new IllegalStateException("the worker does not write");
        }
        void write(String name, boolean append, byte[] data) throws Exception {
            synchronized (this) {
                while (held) { waiting = true; notifyAll(); wait(); }
                waiting = false;
                if (fail != null) {
                    Throwable t = fail;
                    fail = null;
                    if (t instanceof Error) throw (Error) t;
                    throw (Exception) t;
                }
            }
            if (shortWrites) {
                byte[] half = new byte[data.length / 2];
                System.arraycopy(data, 0, half, 0, half.length);
                super.write(name, append, half);
                throw new IOException("no space");
            }
            super.write(name, append, data);
        }
        boolean rename(String from, String to) { return !noRename && super.rename(from, to); }
    }

    public static void main(String[] a) throws Exception {
        dir = new File(a[0]);
        orderAndTime();
        fullQueue();
        survives();
        rotation();
        cannotMove();
        System.out.println(passed + " passed, " + failed + " failed");
        System.exit(failed > 0 ? 1 : 0);
    }

    private static void orderAndTime() throws Exception {
        String f = file();
        Disk disk = new Disk();
        disk.hold(true);
        EvFileWorker w = new EvFileWorker(disk, f, 400000L, new EvChargeLog(disk, f + ".c", f + ".ram"));
        w.start();
        disk.untilWaiting();                     /* held up in the first copy of the history */
        long t = System.currentTimeMillis();
        w.log("first");
        w.charge(new EvChargeLog.Event(0, 50.0, 11, ",1,2,NA,3,NA,4"));
        w.charge(new EvChargeLog.Event(0, 50.0, 12, ",1,2,NA,3,NA,4"));
        w.charge(new EvChargeLog.Event(0, 50.0, -1, ",5"));
        for (int i = 0; i < 50; i++) w.log("line " + i);
        w.log(big(5000));
        check("held up: callers do not wait", System.currentTimeMillis() - t < 300L);
        Thread.sleep(2100L);
        disk.hold(false);
        String[] l = flushed(w, f);
        boolean ok = l.length == 52 && l[0].endsWith(" first");
        for (int i = 0; i < 50 && ok; i++) ok = l[i + 1].endsWith(" line " + i);
        check("order is kept", ok);
        check("time is that of the call", Math.abs(Long.parseLong(l[0].substring(0, l[0].indexOf(' '))) - t / 1000L) <= 1L);
        check("lines are cut", l[51].length() < 1050 && l[51].endsWith("x..."));
        check("charge events in order", "C1,1,11,1,2,NA,3,NA,4|C1,1,12,1,2,NA,3,NA,4|E1,1,5|".equals(text(f + ".c")));
        check("copy ends with Z1", (text(f + ".c") + "Z1|").equals(text(f + ".ram")));
        Thread t2 = thread();
        check("daemon with the lowest priority", t2.isDaemon() && t2.getPriority() == Thread.MIN_PRIORITY);
    }

    private static void fullQueue() throws Exception {
        String f = file();
        Disk disk = new Disk();
        disk.hold(true);
        EvFileWorker w = new EvFileWorker(disk, f, 400000L, new EvChargeLog(disk, f + ".c", f + ".ram"));
        w.start();
        disk.untilWaiting();
        long t = System.currentTimeMillis();
        for (int i = 0; i < 1000; i++) w.log("line " + i);
        for (int i = 0; i < 30; i++) w.charge(new EvChargeLog.Event(0, 50.0, i % 20, ",1,2,NA,3,NA," + i));
        check("full queue: nobody waits", System.currentTimeMillis() - t < 1000L);
        disk.hold(false);
        /* the note comes on its own, without another line */
        for (int i = 0; i < 100 && text(f).indexOf("dropped") < 0; i++) Thread.sleep(20L);
        String[] l = text(f).split("\\|");
        check("full queue: the first 112 lines are there, " + l.length, l.length == 113 && l[0].endsWith(" line 0") && l[111].endsWith(" line 111"));
        check("full queue: " + l[l.length - 1], l[l.length - 1].endsWith(" 902 entries dropped: the queue was full"));
        check("full queue: room for 16 charge events", text(f + ".c").split("\\|").length == 16);
        w.log("after");
        l = flushed(w, f);
        java.lang.reflect.Field j = EvFileWorker.class.getDeclaredField("jobs");
        j.setAccessible(true);
        Object[] jobs = (Object[]) j.get(w);
        int kept = 0;
        for (int i = 0; i < jobs.length; i++) if (jobs[i] != null) kept++;
        check("full queue: written entries are let go", kept == 0);
        check("full queue: goes on, counted once", l.length == 114 && l[113].endsWith(" after"));
    }

    private static void survives() throws Exception {
        String f = file();
        Disk disk = new Disk();
        final int[] calls = { 0 };
        disk.fail = new Error("at the start");
        EvFileWorker w = new EvFileWorker(disk, f, 400000L, new EvChargeLog(disk, f + ".c", f + ".ram") {
            void add(Event e) throws Exception {
                calls[0]++;
                if (calls[0] % 2 == 0) throw new Error("odd");
                throw new IOException("even");
            }
        });
        w.start();
        String[] l = flushed(w, f);
        check("fails at the start: logged, goes on", l.length == 1
                && l[0].endsWith(" charge log: failure 1 (continuing): java.lang.Error: at the start"));
        Throwable[] bad = { new IOException("x"), new RuntimeException("x"), new OutOfMemoryError("x"), new ThreadDeath(),
                new InterruptedException("x") };
        for (int i = 0; i < bad.length; i++) {
            synchronized (disk) { disk.fail = bad[i]; }
            w.log("lost");
            w.log("kept " + i);
            l = flushed(w, f);
            check("survives " + bad[i].getClass().getName(), l[l.length - 1].endsWith(" kept " + i) && text(f).indexOf("lost") < 0);
        }
        for (int i = 0; i < 199; i++) {
            w.charge(new EvChargeLog.Event(0, 50.0, 1, ",1"));
            if (i % 50 == 0) flushed(w, f);
        }
        int n = 0;
        l = flushed(w, f);
        for (int i = 0; i < l.length; i++) if (l[i].indexOf("charge log: failure") > 0) n++;
        check("charge log fails 200 times: 7 lines, got " + n, n == 7 && calls[0] == 199);
        /* an interrupt from outside: neither the end nor a busy loop */
        long t = System.currentTimeMillis();
        thread().interrupt();
        Thread.sleep(100L);
        w.log("after the interrupt");
        l = flushed(w, f);
        t = System.currentTimeMillis() - t;
        check("interrupted: pauses, then goes on (" + t + " ms)", l[l.length - 1].endsWith(" after the interrupt") && t > 900L);
    }

    private static void rotation() throws Exception {
        String f = file();
        Disk disk = new Disk();
        EvFileWorker w = new EvFileWorker(disk, f, 3000L, new EvChargeLog(disk, f + ".c", f + ".ram"));
        w.start();
        long most = 0L, sum = 0L;
        for (int i = 0; i < 400; i++) {
            w.log("line " + i);
            if (i % 5 == 0) {
                flushed(w, f);
                most = Math.max(most, new File(f).length());
                sum = Math.max(sum, new File(f).length() + new File(f + ".1").length());
            }
        }
        flushed(w, f);
        String s = text(f + ".1") + text(f);
        int at = s.indexOf(" line "), n = Integer.parseInt(s.substring(at + 6, s.indexOf('|', at)));
        boolean ok = n < 330;
        for (; n < 400; n++) ok &= s.indexOf(" line " + n + "|") > 0;
        check("rotation: up to " + most + ", together " + sum, most <= 2000L && most > 1800L && sum <= 4000L && sum > 3500L);
        check("rotation: the newest lines are all there", ok);
    }

    private static void cannotMove() throws Exception {
        for (int kind = 0; kind < 3; kind++) {
            String f = file();
            String what = kind == 0 ? "rename fails" : kind == 1 ? ".1 cannot be deleted" : "disk full";
            Disk disk = new Disk();
            disk.noRename = kind == 0;
            File block = new File(f + ".1");
            if (kind == 1) new File(block, "x").mkdirs();
            EvFileWorker w = new EvFileWorker(disk, f, 3000L, new EvChargeLog(disk, f + ".c", f + ".ram"));
            w.start();
            flushed(w, f);
            disk.shortWrites = kind == 2;
            long most = 0L;
            for (int i = 0; i < 1000; i++) {
                w.log("line " + i);
                if (i % 50 == 0) settle(w, f);
                most = Math.max(most, new File(f).length() + (kind == 1 ? 0L : new File(f + ".1").length()));
            }
            settle(w, f);
            check(what + ": never above the limit, " + most, most <= (kind == 2 ? 6000L : 3000L) && most > 1900L);
            String s = text(f);
            if (kind != 2) check(what + ": said once, as the last line", s.endsWith(" log full and cannot be moved: nothing more is written|")
                    && s.indexOf("log full") == s.lastIndexOf("log full"));
            disk.noRename = disk.shortWrites = false;
            if (kind == 1) { new File(block, "x").delete(); block.delete(); }
            w.log("again");
            settle(w, f);
            check(what + ": goes on afterwards", text(f).indexOf(" again|") > 0
                    && new File(f).length() < (kind == 2 ? 2000L : 100L) && (kind == 2 || text(f + ".1").indexOf(" line 1") > 0));
            if (kind != 0) continue;
            disk.noRename = true;
            for (int i = 0; i < 200; i++) {
                w.log("line " + i);
                if (i % 50 == 0) settle(w, f);
            }
            settle(w, f);
            check(what + " again: said again", count(text(f), "log full") == 1);
        }
    }

    /* ---- helpers ---- */

    private static String file() { return new File(dir, "worker" + (files++) + ".log").getPath(); }

    private static String big(int n) {
        StringBuffer sb = new StringBuffer();
        for (int i = 0; i < n; i++) sb.append('x');
        return sb.toString();
    }

    /* waits until everything added so far was dealt with: a charge event of its own comes last */
    private static void settle(EvFileWorker w, String f) throws Exception {
        java.lang.reflect.Field c = EvFileWorker.class.getDeclaredField("count");
        java.lang.reflect.Field j = EvFileWorker.class.getDeclaredField("jobs");
        c.setAccessible(true);
        j.setAccessible(true);
        for (int i = 0; i < 500; i++) {
            synchronized (j.get(w)) { if (c.getInt(w) == 0) break; }
            Thread.sleep(2L);
        }
        Thread.sleep(20L);
    }

    /* the lines of the log without the marker, once it was written */
    private static String[] flushed(EvFileWorker w, String f) throws Exception {
        String mark = "mark" + (marks++) + "|";
        w.log(mark.substring(0, mark.length() - 1));
        for (int i = 0; i < 1000 && text(f).indexOf(mark) < 0; i++) Thread.sleep(5L);
        String s = text(f);
        if (s.indexOf(mark) < 0) throw new IllegalStateException("the worker is stuck: " + s);
        StringBuffer sb = new StringBuffer();
        String[] l = s.split("\\|");
        for (int i = 0; i < l.length; i++) if (l[i].indexOf(" mark") < 0) sb.append(l[i]).append('|');
        return sb.length() == 0 ? new String[0] : sb.toString().split("\\|");
    }

    private static Thread thread() {
        Thread[] all = new Thread[100];
        int n = Thread.enumerate(all);
        Thread last = null;
        for (int i = 0; i < n; i++) if ("EvDataFeedFiles".equals(all[i].getName())) last = all[i];
        return last;
    }

    /* lines end with | */
    private static String text(String name) throws Exception {
        if (!new File(name).isFile()) return "";
        StringBuffer sb = new StringBuffer();
        BufferedReader r = new BufferedReader(new FileReader(name));
        String l;
        while ((l = r.readLine()) != null) sb.append(l).append('|');
        r.close();
        return sb.toString();
    }

    private static int count(String s, String what) {
        int n = 0;
        for (int i = s.indexOf(what); i >= 0; i = s.indexOf(what, i + 1)) n++;
        return n;
    }

    private static void check(String what, boolean ok) {
        if (ok) passed++; else failed++;
        System.out.println((ok ? "PASS " : "FAIL ") + what);
    }
}
