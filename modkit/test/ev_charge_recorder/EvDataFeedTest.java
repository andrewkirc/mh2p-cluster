/*
 * Host test for EvDataFeed: values that are not valid any more, outside temperature, missing
 * classes, a slow disk, and the wiring to the charge recorder. Run by ../ev_charge_recorder_test.sh, once per scenario and JVM, against a copy
 * of the source whose paths point into the work folder.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.HashMap;
import java.util.Map;

import org.dsi.ifc.base.DSIBase;
import org.dsi.ifc.base.DSIListener;
import org.osgi.framework.ServiceReference;
import org.osgi.util.tracker.ServiceTrackerCustomizer;

import de.audi.app.terminalmode.IContext;
import de.audi.app.terminalmode.osgi.IServiceManager;
import de.audi.app.terminalmode.osgi.IServiceTracker;

public final class EvDataFeedTest {

    public static final class Temp {
        public int state; public float temperatureValue; public int temperatureUnit;
        public Temp(int s, float v, int u) { state = s; temperatureValue = v; temperatureUnit = u; }
    }
    public static final class OddTemp {
        public int state = 1; public Object temperatureValue = new Object(); public int temperatureUnit;
    }
    public static final class Value {
        public float value; public int state;
        public Value(float v, int s) { value = v; state = s; }
    }
    public static final class Range {
        public Value energyRange, maxEnergyRange;
        public Range(Value e, Value m) { energyRange = e; maxEnergyRange = m; }
    }
    public static final class Charge {
        public int chargeMode, chargeState, currentChargeLevel = 54, current;
        public Charge(int m, int s, int c) { chargeMode = m; chargeState = s; current = c; }
    }

    public static final class Energy {
        public float value; public int unit = 1, state;
        public Energy(float v, int s) { value = v; state = s; }
    }
    public static final class Dist {
        public int state, currentRangeValue, currentRangeUnit = 1;
        public Dist(int v, int s) { currentRangeValue = v; state = s; }
    }
    public static final class Dists {
        public Dist primaryRange, secondaryRange, totalRange;
        public Dists(Dist p, Dist t) { primaryRange = p; totalRange = t; }
    }
    public static final class Speeds {
        public Value realValue1 = new Value(3.4f, 1), realValue2 = new Value(2.2f, 1), realValue3 = new Value(2.2f, 1),
                realValue4 = new Value(2.1f, 1), realValue5 = new Value(2.2f, 1), realValue6 = new Value(2.2f, 1),
                realValue7 = new Value(2.3f, 1), realValue8 = new Value(2.5f, 1), realValue9 = new Value(2.5f, 1),
                realValue10 = new Value(3.0f, 1);
    }
    public static final class Consumers {
        public Value tmeInterior = new Value(5.4f, 1), tmeComponents = new Value(0f, 1),
                comfortNetwork = new Value(0f, 1), residualNetwork = new Value(3.8f, 1);
    }
    public static final class Grade {
        public Value riseConsumption = new Value(90.2f, 1), fallConsumption = new Value(43.2f, 1);
    }
    public static final class Target { public int socValue = 80, socValueState = 1; }

    private static final String ECO = "org.dsi.ifc.careco.DSICarEco";

    private static int passed, failed, marks;
    private static File dir;
    private static final Map attrs = new HashMap();       /* interface name -> int[] */
    private static final Map listeners = new HashMap();
    private static final Map customizers = new HashMap();

    public static void main(String[] a) throws Exception {
        dir = new File(a[0]);
        String scenario = a[1];
        EvDataFeed.start(context());
        if ("noworker".equals(scenario) || "nothread".equals(scenario)) {
            noWorker(scenario);
            System.out.println(passed + " passed, " + failed + " failed");
            System.exit(failed > 0 ? 1 : 0);
        }
        String log = log();
        check(scenario + ": copy of the charge history, none yet", text("evcharge").equals("Z1\n"));
        check(scenario + ": eco feed", join("org.dsi.ifc.careco.DSICarEco").equals("30,32,52,56,60,61,62,65"));
        check(scenario + ": hybrid feed", join("org.dsi.ifc.carhybrid.DSICarHybrid").equals("2,8"));
        check(scenario + ": heartbeat", log.indexOf("heartbeat: every 10 s") > 0);
        energy(392.0f, 1);
        check(scenario + ": energy published", text("evdata").indexOf("energy_range.value=392.0\n") >= 0
                && text("evdata").endsWith("end=1\n"));

        if ("full".equals(scenario)) {
            check("temperature: attribute looked up by name", join("org.dsi.ifc.carkombi.DSICarKombi").equals("77"));
            check("temperature: no list of names needed", log.indexOf("with TEMP") < 0);
            temperature();
            staleValues();
            intervals();
            wiring();
            slowDisk();
        } else if ("other".equals(scenario)) {
            check("temperature: not subscribed", attrs.get("org.dsi.ifc.carkombi.DSICarKombi") == null);
            check("temperature: other names logged", log.indexOf("attributes with TEMP: ATTR_OUTERTEMP=12\n") > 0
                    && log.indexOf("callbacks with TEMP: updateOuterTemp\n") > 0 && log.indexOf("ATTR_SPEED") < 0);
        } else if ("missing".equals(scenario)) {
            check("temperature: missing interface logged once", count(log, "outside temperature") == 1
                    && log.indexOf("DSICarKombi") > 0);
        } else if ("norecorder".equals(scenario)) {
            check("no recorder class: logged once", count(log, "charge recorder not available") == 1);
            charge(new Charge(5, 2, 130), 1);
            temp(new Temp(1, 7.0f, 0), 1);
            heartbeat();
            check("no recorder class: feed runs", text("evdata").indexOf("outside_temp.value=7.0\n") > 0
                    && text("evdata").indexOf("charge.chargeMode=5\n") >= 0);
            check("no recorder class: still logs", count(log(), "updateBatteryControlChargeState") == 1);
        }
        System.out.println(passed + " passed, " + failed + " failed");
        System.exit(failed > 0 ? 1 : 0);      /* the heartbeat thread is still there */
    }

    private static void temperature() throws Exception {
        expect("0.3 C", new Temp(1, 0.3f, 0), 1, "0.5");
        expect("struct state unset", new Temp(0, 21.2f, 0), 1, "21.0");
        expect("32 F", new Temp(0, 32.0f, 1), 1, "0.0");
        expect("14 F", new Temp(0, 14.0f, 1), 1, "-10.0");
        expect("33 F", new Temp(0, 33.0f, 1), 1, "0.5");
        expect("-0.1 C is not -0.0", new Temp(0, -0.1f, 0), 1, "0.0");
        expect("limits", new Temp(0, -50.0f, 0), 1, "-50.0");
        expect("flag not valid", new Temp(1, 20.0f, 0), 2, null);
        expect("120 F", new Temp(1, 120.0f, 1), 1, "49.0");
        expect("null", null, 2, null);
        expect("null but valid", null, 1, null);
        expect("unknown unit", new Temp(1, 20.0f, 2), 1, null);
        expect("NaN", new Temp(1, Float.NaN, 0), 1, null);
        expect("61 C", new Temp(1, 61.0f, 0), 1, null);
        expect("-51 C", new Temp(1, -51.0f, 0), 1, null);
        expect("struct of another kind", new Value(3.0f, 1), 1, null);
        /* a value of another type than on MIB2: not valid, and no line for every callback */
        int before = count(log(), "\n");
        for (int i = 0; i < 100; i++) temp(new OddTemp(), 1);
        check("temperature: odd type is not valid", text("evdata").indexOf("outside_temp.state=0\n") > 0);
        check("temperature: odd type does not fill the log", count(log(), "\n") - before < 10);
        temp(new Temp(1, 5.0f, 0), 1);
        for (int i = 0; i < 120; i++) temp(new Temp(1, 5.0f, 0), 1);
        String log = log();
        check("temperature: first 20 callbacks logged, then every 50th", count(log, "updateBCOutsideTemperature (") == 24);
        check("temperature: struct state is in the log", log.indexOf("state=0 temperatureValue=21.2 temperatureUnit=0") > 0);
        ((ServiceTrackerCustomizer) customizers.get("org.dsi.ifc.carkombi.DSICarKombi")).removedService(null, null);
        check("temperature: service gone", text("evdata").indexOf("outside_temp.state=0\n") > 0);
    }

    /* neither a class nor a thread for the files: the feed runs, and writes nothing to the flash */
    private static void noWorker(String scenario) throws Exception {
        for (int i = 0; i < 5; i++) energy(392.0f + i, 1);
        charge(new Charge(5, 2, 130), 1);
        temp(new Temp(1, 7.0f, 0), 1);
        heartbeat();
        String s = text("evdata");
        check(scenario + ": feed runs", s.indexOf("energy_range.value=396.0\n") >= 0 && s.indexOf("charge.chargeMode=5\n") >= 0
                && s.indexOf("outside_temp.value=7.0\n") > 0 && s.endsWith("end=1\n"));
        check(scenario + ": all three feeds", join(ECO).startsWith("30,") && join("org.dsi.ifc.carhybrid.DSICarHybrid").equals("2,8")
                && join("org.dsi.ifc.carkombi.DSICarKombi").equals("77"));
        check(scenario + ": no log, no copy", new File(dir, "logs").list().length == 0 && !new File(dir, "evcharge").exists());
        /* not with the class missing: reflection needs it */
        if ("nothread".equals(scenario)) check("nothread: nothing is collected for it", get("worker") == null && get("recorder") == null);
        check(scenario + ": heartbeat runs", running("EvDataFeedHeartbeat") && !running("EvDataFeedFiles"));
    }

    private static boolean running(String name) {
        Thread[] all = new Thread[100];
        int n = Thread.enumerate(all);
        for (int i = 0; i < n; i++) if (name.equals(all[i].getName())) return true;
        return false;
    }

    /* every value with a state, and the callback it comes with */
    private static final String[][] STATES = {
        { "updateRDResidualEnergy1", "residual_energy.state" },
        { "updateRDMaxRange1", "max_range.state" },
        { "updateRDCurrentRange", "range_total.state", "range_primary.state" },
        { "updateRDEnergyRange", "energy_range.state", "energy_range_max.state" },
        { "updateRDConsumptionSpeedRelatedCurrentMode", "speed_cons_1.state", "speed_cons_2.state", "speed_cons_3.state",
            "speed_cons_4.state", "speed_cons_5.state", "speed_cons_6.state", "speed_cons_7.state", "speed_cons_8.state",
            "speed_cons_9.state", "speed_cons_10.state", "speed_threshold.state" },
        { "updateRDConsumptionConsumersCurrentMode", "aux_tme_interior.state", "aux_tme_components.state", "aux_comfort.state",
            "aux_residual.state" },
        { "updateRDGradeConsumption", "grade_rise.state", "grade_fall.state" },
        { "updateRDTargetSOCCharging", "target_soc.socValueState" },
    };

    private static Object[] good(String name) {
        Integer one = new Integer(1), two = new Integer(2);
        if (name.equals("updateRDResidualEnergy1")) return new Object[] { new Energy(68.1f, 1), one };
        if (name.equals("updateRDMaxRange1")) return new Object[] { new Dist(193, 1), one };
        if (name.equals("updateRDCurrentRange")) return new Object[] { new Dists(new Dist(173, 1), new Dist(174, 1)), one };
        if (name.equals("updateRDEnergyRange")) return new Object[] { two, new Range(new Value(681.0f, 1), new Value(758.0f, 1)), new Integer(0), one };
        if (name.equals("updateRDConsumptionSpeedRelatedCurrentMode")) return new Object[] { two, new Speeds(), new Value(250f, 1), one };
        if (name.equals("updateRDConsumptionConsumersCurrentMode")) return new Object[] { two, new Consumers(), one };
        if (name.equals("updateRDGradeConsumption")) return new Object[] { new Grade(), one };
        return new Object[] { new Target(), one };
    }

    private static void allGood() throws Exception {
        for (int i = 0; i < STATES.length; i++) fire(ECO + "Listener", STATES[i][0], good(STATES[i][0]));
    }

    /* the states of callback "at" (-1 = of all) are 0, all others 1 */
    private static boolean onlyInvalid(int at) throws Exception {
        String s = "\n" + text("evdata");
        for (int i = 0; i < STATES.length; i++) {
            for (int k = 1; k < STATES[i].length; k++) {
                if (s.indexOf("\n" + STATES[i][k] + "=" + (at == i || at == -1 ? "0" : "1") + "\n") < 0) {
                    System.out.println("    wrong: " + STATES[i][k]);
                    return false;
                }
            }
        }
        return true;
    }

    private static void staleValues() throws Exception {
        final String last = "energy_range_max.last=758.0\n";
        allGood();
        check("all values valid", onlyInvalid(-2));
        new File(dir, "evdata").delete();
        allGood();
        check("nothing new: not written", !new File(dir, "evdata").exists());
        heartbeat();
        check("nothing new: the heartbeat writes it", onlyInvalid(-2));
        for (int i = 0; i < STATES.length; i++) {
            String name = STATES[i][0];
            Object[] a = good(name);
            a[a.length - 1] = new Integer(2);                 /* values there, but not valid */
            fire(ECO + "Listener", name, a);
            check(name + ": flag not valid", onlyInvalid(i));
            fire(ECO + "Listener", name, good(name));
            check(name + ": valid again", onlyInvalid(-2));
            for (int k = 0; k < a.length; k++) if (!(a[k] instanceof Integer)) a[k] = null;
            fire(ECO + "Listener", name, a);
            check(name + ": null", onlyInvalid(i));
            fire(ECO + "Listener", name, good(name));
            a[a.length - 1] = new Integer(1);
            fire(ECO + "Listener", name, a);
            check(name + ": null but valid", onlyInvalid(i));
            fire(ECO + "Listener", name, good(name));
            for (int k = 0; k < a.length; k++) if (a[k] == null) a[k] = new Object();
            fire(ECO + "Listener", name, a);
            check(name + ": fields missing", onlyInvalid(i));
            fire(ECO + "Listener", name, good(name));
        }
        /* values that are not valid are not written */
        fire(ECO + "Listener", "updateRDEnergyRange", new Object[] { new Integer(2),
                new Range(new Value(111f, 1), new Value(222f, 1)), new Integer(0), new Integer(2) });
        String s = text("evdata");
        check("energy not valid: the old numbers, state 0, last full energy", s.indexOf("energy_range.value=681.0\n") >= 0
                && s.indexOf("energy_range_max.value=758.0\n") > 0 && s.indexOf(last) > 0 && s.indexOf("energy_range.state=0\n") >= 0);
        /* the car's own "not available yet" */
        fire(ECO + "Listener", "updateRDEnergyRange", new Object[] { new Integer(2),
                new Range(new Value(3276.75f, 4), new Value(3276.75f, 4)), new Integer(0), new Integer(1) });
        s = text("evdata");
        check("energy state 4: as sent, last full energy stays", s.indexOf("energy_range.state=4\n") >= 0 && s.indexOf(last) > 0);
        /* only the full energy is missing */
        fire(ECO + "Listener", "updateRDEnergyRange", new Object[] { new Integer(2),
                new Range(new Value(680f, 1), null), new Integer(0), new Integer(1) });
        s = text("evdata");
        check("full energy missing: state 0", s.indexOf("energy_range.state=1\n") >= 0 && s.indexOf("energy_range_max.state=0\n") > 0
                && s.indexOf(last) > 0);
        fire(ECO + "Listener", "updateRDEnergyRange", new Object[] { new Integer(2),
                new Range(new Value(680f, 1), new Value(761f, 1)), new Integer(0), new Integer(1) });
        check("last full energy follows", text("evdata").indexOf("energy_range_max.last=761.0\n") > 0);

        allGood();
        charge(new Charge(4, 1, 0), 1);
        temp(new Temp(1, 5.0f, 0), 1);
        ((ServiceTrackerCustomizer) customizers.get("org.dsi.ifc.carhybrid.DSICarHybrid")).removedService(null, null);
        charge(null, 2);
        fire("org.dsi.ifc.carhybrid.DSICarHybridListener", "updateHybridCharge", new Object[] { new Integer(0), new Integer(2) });
        s = text("evdata");
        check("hybrid service gone: the others stay, no state made up", onlyInvalid(-2) && s.indexOf("outside_temp.state=1\n") > 0
                && s.indexOf("charge.currentChargeLevel=54\n") >= 0 && s.indexOf("charge.state") < 0 && s.indexOf("hybrid_charge") < 0);
        ((ServiceTrackerCustomizer) customizers.get(ECO)).removedService(null, null);
        s = text("evdata");
        check("eco service gone: all its states are 0", onlyInvalid(-1));
        check("eco service gone: last full energy and temperature stay", s.indexOf(last) > 0 && s.indexOf("outside_temp.state=1\n") > 0
                && s.endsWith("end=1\n"));
        allGood();
        check("service is back", onlyInvalid(-2));
    }

    private static void intervals() throws Exception {
        String[][] c = { { "interval_s=7", "7" }, { "interval_s = 20", "20" }, { "  interval_s\t=\t30  ", "30" }, { "interval_s=40 s", "40" },
            { "interval_s=3", "5" }, { "interval_s=x", "5" }, { "#interval_s=50", "10" }, { "xinterval_s=50", "10" },
            { "interval_s", "10" }, { "interval_s=99999999999", "10" }, { "status=1\ninterval_s = 15\nname=a", "15" } };
        Method m = EvDataFeed.class.getDeclaredMethod("readIntervalS", null);
        m.setAccessible(true);
        for (int i = 0; i < c.length; i++) {
            java.io.FileOutputStream os = new java.io.FileOutputStream(new File(dir, "evroute.conf"));
            os.write((c[i][0] + "\n").getBytes());
            os.close();
            String got = String.valueOf(m.invoke(null, null));
            check("conf \"" + c[i][0].replace('\n', '|') + "\" -> " + got, got.equals(c[i][1]));
        }
    }

    /* every write to the flash takes 500 ms: nothing of that may reach the car's threads */
    private static void slowDisk() throws Exception {
        final int[] writes = { 0 };
        EvFiles slow = new EvFiles() {
            void write(String name, boolean append, byte[] data) throws Exception {
                writes[0]++;
                Thread.sleep(500L);
                super.write(name, append, data);
            }
            boolean rename(String from, String to) {
                try { Thread.sleep(500L); } catch (InterruptedException e) { }
                return super.rename(from, to);
            }
        };
        String logs = new File(dir, "logs").getPath();
        EvFileWorker w = new EvFileWorker(slow, logs + "/slow.log", 2000L, new EvChargeLog(slow, logs + "/slowcharge.log", dir + "/slowcopy"));
        w.start();
        set("worker", w);
        set("recorder", new EvChargeRecorder(w));
        long longest = 0L, heart = 0L;
        temp(new Temp(1, 5.0f, 0), 1);
        for (int i = 0; i < 200; i++) {
            long t = System.currentTimeMillis();
            charge(new Charge(5, 2, 100 + i), 1);
            energy(300f + i, 1);
            longest = Math.max(longest, System.currentTimeMillis() - t);
            t = System.currentTimeMillis();
            heartbeat();
            heart = Math.max(heart, System.currentTimeMillis() - t);
            if (i % 20 == 0) Thread.sleep(100L);
        }
        check("slow disk: callbacks took up to " + longest + " ms", longest < 250L);
        check("slow disk: heartbeat took up to " + heart + " ms", heart < 250L);
        check("slow disk: was in use, " + writes[0] + " writes", writes[0] >= 2 && writes[0] < 20);
        check("slow disk: the feed has the newest values", text("evdata").indexOf("energy_range.value=499.0\n") >= 0);
    }

    private static Object get(String field) throws Exception {
        Field f = EvDataFeed.class.getDeclaredField(field);
        f.setAccessible(true);
        return f.get(null);
    }

    private static void set(String field, Object v) throws Exception {
        Field f = EvDataFeed.class.getDeclaredField(field);
        f.setAccessible(true);
        f.set(null, v);
    }

    private static void expect(String what, Object t, int valid, String value) throws Exception {
        temp(t, valid);
        String s = text("evdata");
        check("temperature: " + what + " -> " + value, value == null
                ? s.indexOf("outside_temp.state=0\n") > 0
                : s.indexOf("outside_temp.state=1\n") > 0 && s.indexOf("outside_temp.value=" + value + "\n") > 0);
    }

    private static void wiring() throws Exception {
        final StringBuffer got = new StringBuffer();
        final boolean[] fail = { false };
        Field f = EvDataFeed.class.getDeclaredField("recorder");
        f.setAccessible(true);
        check("recorder created", f.get(null) != null);
        f.set(null, new EvChargeRecorder(null) {
            void temperature(boolean valid, double c) { got.append("T " + valid + " " + c + "\n"); }
            void charge(long now, int valid, int mode, int state, int amps) {
                if (fail[0]) throw new NoClassDefFoundError("test");
                got.append("C " + valid + " " + mode + " " + state + " " + amps + "\n");
            }
            void energy(long now, int valid, float v, int s, float m, int ms, int unit) {
                got.append("E " + valid + " " + v + " " + s + " " + m + " " + ms + " " + unit + "\n");
            }
            void tick(long now) { got.append("tick\n"); }
        });
        temp(new Temp(0, 50.0f, 1), 1);
        temp(null, 2);
        charge(new Charge(2, 2, 254), 1);
        charge(null, 2);
        energy(393.5f, 1);
        fire("org.dsi.ifc.careco.DSICarEcoListener", "updateRDEnergyRange",
                new Object[] { new Integer(8), new Range(null, new Value(3276.75f, 4)), new Integer(0), new Integer(1) });
        fire("org.dsi.ifc.careco.DSICarEcoListener", "updateRDEnergyRange",
                new Object[] { new Integer(8), null, new Integer(0), new Integer(2) });
        heartbeat();
        ((ServiceTrackerCustomizer) customizers.get("org.dsi.ifc.carkombi.DSICarKombi")).removedService(null, null);
        String want = "T true 10.0\nT false NaN\nC 1 2 2 254\nC 0 -1 -1 -1\nE 1 393.5 1 732.5 1 0\n"
                + "E 1 NaN -1 3276.75 4 0\nE 2 NaN -1 NaN -1 0\ntick\nT false NaN\n";
        check("recorder gets the raw values", want.equals(got.toString()));
        if (!want.equals(got.toString())) System.out.println(got);
        fail[0] = true;
        for (int i = 0; i < 150; i++) {
            charge(new Charge(5, 2, 100 + i), 1);
            if (i % 20 == 0) log();      /* not more at once than the queue holds */
        }
        check("recorder fails: the feed goes on", text("evdata").indexOf("charge.chargeMode=5\n") >= 0);
        check("recorder fails: logged 5 times, then every 100th", count(log(), "charge recorder: failure") == 6);
    }

    /* ---- the car's side ---- */

    private static void temp(Object t, int valid) throws Exception {
        fire("org.dsi.ifc.carkombi.DSICarKombiListener", "updateBCOutsideTemperature", new Object[] { t, new Integer(valid) });
    }
    private static void charge(Object c, int valid) throws Exception {
        fire("org.dsi.ifc.carhybrid.DSICarHybridListener", "updateBatteryControlChargeState", new Object[] { c, new Integer(valid) });
    }
    private static void energy(float v, int valid) throws Exception {
        fire("org.dsi.ifc.careco.DSICarEcoListener", "updateRDEnergyRange",
                new Object[] { new Integer(8), new Range(new Value(v, 1), new Value(732.5f, 1)), new Integer(0), new Integer(valid) });
    }

    private static void fire(String ifc, String name, Object[] args) throws Exception {
        Method[] ms = Class.forName(ifc).getMethods();
        for (int i = 0; i < ms.length; i++) {
            if (ms[i].getName().equals(name)) { ms[i].invoke(listeners.get(ifc), args); return; }
        }
        throw new NoSuchMethodException(name);
    }

    private static void heartbeat() throws Exception {
        Method m = EvDataFeed.class.getDeclaredMethod("heartbeat", null);
        m.setAccessible(true);
        m.invoke(null, null);
    }

    private static final class Ref implements ServiceReference {
        final Class c;
        Ref(Class c) { this.c = c; }
    }

    private static IContext context() {
        final IServiceManager sm = (IServiceManager) proxy(IServiceManager.class, new InvocationHandler() {
            public Object invoke(Object p, Method m, final Object[] a) {
                if ("registerDSIListener".equals(m.getName())) listeners.put(a[1], a[2]);
                if ("createServiceTracker".equals(m.getName())) {
                    customizers.put(((Class) a[0]).getName(), a[1]);
                    return proxy(IServiceTracker.class, new InvocationHandler() {
                        public Object invoke(Object p2, Method m2, Object[] a2) {
                            ((ServiceTrackerCustomizer) a[1]).addingService(new Ref((Class) a[0]));
                            return null;
                        }
                    });
                }
                if ("getService".equals(m.getName())) {
                    final Class c = ((Ref) a[0]).c;
                    return proxy(c, new InvocationHandler() {
                        public Object invoke(Object p3, Method m3, Object[] a3) {
                            if ("setNotification".equals(m3.getName())) attrs.put(c.getName(), a3[0]);
                            return "toString".equals(m3.getName()) ? c.getName() : null;
                        }
                    });
                }
                return null;
            }
        });
        return (IContext) proxy(IContext.class, new InvocationHandler() {
            public Object invoke(Object p, Method m, Object[] a) { return sm; }
        });
    }

    private static Object proxy(Class c, InvocationHandler h) {
        return Proxy.newProxyInstance(EvDataFeedTest.class.getClassLoader(), new Class[] { c }, h);
    }

    /* ---- helpers ---- */

    private static String join(String ifc) {
        int[] a = (int[]) attrs.get(ifc);
        if (a == null) return "none";
        StringBuffer sb = new StringBuffer();
        for (int i = 0; i < a.length; i++) sb.append(i > 0 ? "," : "").append(a[i]);
        return sb.toString();
    }

    private static String text(String name) throws Exception {
        StringBuffer sb = new StringBuffer();
        BufferedReader r = new BufferedReader(new FileReader(new File(dir, name)));
        String l;
        while ((l = r.readLine()) != null) sb.append(l).append('\n');
        r.close();
        return sb.toString();
    }

    /* evdata.log, once the worker has written all there is so far */
    private static String log() throws Exception {
        String mark = " mark" + (marks++) + "\n";
        Method m = EvDataFeed.class.getDeclaredMethod("log", new Class[] { String.class });
        m.setAccessible(true);
        m.invoke(null, new Object[] { mark.trim() });
        for (int i = 0; i < 1000; i++) {
            if (new File(dir, "logs/evdata.log").exists() && text("logs/evdata.log").indexOf(mark) >= 0) return text("logs/evdata.log");
            Thread.sleep(5L);
        }
        throw new IllegalStateException("the worker is stuck");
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
