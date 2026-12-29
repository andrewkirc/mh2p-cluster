/*
 * EV routing trial (andy83-projects). GPL-3.0-or-later.
 *
 * The one thread that writes to /mnt/ota for EvDataFeed: evdata.log and, through EvChargeLog,
 * evcharge.log with its copy in /tmp. A slow or full flash can therefore never hold up a callback
 * of the car or the heartbeat: they only add to a queue. Its lock is held for a few instructions
 * and never during file work, and this thread takes no other lock.
 *
 * The queue holds at most JOBS entries of limited length. When it is full, entries are dropped and
 * their number is logged once the queue is empty again. Entries are written in the order they came;
 * their text and time are fixed when they are added. Java 1.4 source level, and only library
 * methods the other classes in the jar already use.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.File;

class EvFileWorker implements Runnable {

    private static final int JOBS = 128;
    private static final int LOG_JOBS = 112;     /* the rest is kept free for charge events */
    private static final int LINE_MAX = 1000;    /* characters; the longest one seen has 830 */
    /* kept free of logMax: for the line that says that the log is full, and because older versions
     * moved the log only when it was a line longer than logMax */
    private static final int SPARE = 1000;

    private final EvFiles files;
    private final String log;
    private final long logMax;
    private final EvChargeLog charges;

    /* a String for evdata.log or an EvChargeLog.Event; the array is also the lock */
    private final Object[] jobs = new Object[JOBS];
    private int head, count, dropped;

    /* used by the worker only */
    private boolean full;
    private int failures;

    EvFileWorker(EvFiles files, String log, long logMax, EvChargeLog charges) {
        this.files = files;
        this.log = log;
        this.logMax = logMax;
        this.charges = charges;
    }

    void start() {
        Thread t = new Thread(this, "EvDataFeedFiles");
        t.setDaemon(true);
        t.setPriority(Thread.MIN_PRIORITY);
        t.start();
    }

    /** A line for evdata.log. Never waits for a file. */
    void log(String s) {
        synchronized (jobs) {
            add(line(s), LOG_JOBS);
        }
    }

    /** A band or the end of a charge for evcharge.log. Never waits for a file. */
    void charge(EvChargeLog.Event e) {
        synchronized (jobs) {
            add(e, JOBS);
        }
    }

    /* with the lock held */
    private void add(Object job, int limit) {
        if (count >= limit) {
            dropped++;
            return;
        }
        jobs[(head + count) % JOBS] = job;
        count++;
        jobs.notifyAll();
    }

    private static String line(String s) {
        if (s.length() > LINE_MAX) s = s.substring(0, LINE_MAX) + "...";
        return (System.currentTimeMillis() / 1000L) + " " + s + "\n";
    }

    private Object take() throws InterruptedException {
        synchronized (jobs) {
            while (count == 0) {
                if (dropped > 0) {
                    String s = line(dropped + " entries dropped: the queue was full");
                    dropped = 0;
                    return s;
                }
                jobs.wait();
            }
            Object job = jobs[head];
            jobs[head] = null;
            head = (head + 1) % JOBS;
            count--;
            return job;
        }
    }

    public void run() {
        boolean first = true;
        while (true) {
            try {
                Object job = first ? null : take();
                first = false;
                work(job);
            } catch (Throwable t) {
                /* not expected. Whatever it is: go on, but never in a tight loop */
                try { Thread.sleep(1000L); } catch (Throwable ignore) { }
            }
        }
    }

    /* null = at the start: evroute.so waits for the copy of the history */
    private void work(Object job) {
        if (job instanceof String) {
            try {
                store((String) job);
            } catch (Throwable ignore) { }     /* there is no other place to log it */
        } else {
            try {
                if (job == null) charges.copy(); else charges.add((EvChargeLog.Event) job);
            } catch (Throwable t) {
                failed(t);
            }
        }
    }

    private void failed(Throwable t) {
        failures++;
        if (failures <= 5 || failures % 100 == 0) {
            log("charge log: failure " + failures + " (continuing): " + t);
        }
    }

    /* Appends to the log, which is moved to .1 when it is full: both together stay below 2 x logMax.
     * When it cannot be moved nothing more is written. */
    private void store(String s) throws Exception {
        byte[] b = s.getBytes();
        if (!fits(b)) {
            new File(log + ".1").delete();
            files.rename(log, log + ".1");
        }
        if (fits(b)) {
            files.write(log, true, b);
            full = false;
        } else if (!full) {
            full = true;
            files.write(log, true, line("log full and cannot be moved: nothing more is written").getBytes());
        }
    }

    private boolean fits(byte[] b) {
        return new File(log).length() + b.length <= logMax - SPARE;
    }
}
