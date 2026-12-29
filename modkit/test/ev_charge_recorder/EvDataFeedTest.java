/*
 * Host test for EvDataFeed: outside temperature, its missing interface, and the wiring to the
 * charge recorder. Run by ../ev_charge_recorder_test.sh, once per scenario and JVM, against a copy
 * of the source whose three paths point into the work folder.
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

    private static int passed, failed;
    private static File dir;
    private static final Map attrs = new HashMap();       /* interface name -> int[] */
    private static final Map listeners = new HashMap();
    private static final Map customizers = new HashMap();

    public static void main(String[] a) throws Exception {
        dir = new File(a[0]);
        String scenario = a[1];
        EvDataFeed.start(context());
        String log = text("logs/evdata.log");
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
            wiring();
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
        int before = count(text("logs/evdata.log"), "\n");
        for (int i = 0; i < 100; i++) temp(new OddTemp(), 1);
        check("temperature: odd type is not valid", text("evdata").indexOf("outside_temp.state=0\n") > 0);
        check("temperature: odd type does not fill the log", count(text("logs/evdata.log"), "\n") - before < 10);
        temp(new Temp(1, 5.0f, 0), 1);
        for (int i = 0; i < 120; i++) temp(new Temp(1, 5.0f, 0), 1);
        String log = text("logs/evdata.log");
        check("temperature: first 20 callbacks logged, then every 50th", count(log, "updateBCOutsideTemperature (") == 24);
        check("temperature: struct state is in the log", log.indexOf("state=0 temperatureValue=21.2 temperatureUnit=0") > 0);
        ((ServiceTrackerCustomizer) customizers.get("org.dsi.ifc.carkombi.DSICarKombi")).removedService(null, null);
        check("temperature: service gone", text("evdata").indexOf("outside_temp.state=0\n") > 0);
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
        f.set(null, new EvChargeRecorder("unused") {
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
        String want = "T true 10.0\nT false NaN\nC 1 2 2 254\nC 0 -1 -1 -1\nE 1 393.5 1 732.5 1 0\n"
                + "E 1 NaN -1 3276.75 4 0\nE 2 NaN -1 NaN -1 0\ntick\n";
        check("recorder gets the raw values", want.equals(got.toString()));
        if (!want.equals(got.toString())) System.out.println(got);
        fail[0] = true;
        for (int i = 0; i < 150; i++) charge(new Charge(5, 2, 100 + i), 1);
        check("recorder fails: the feed goes on", text("evdata").indexOf("charge.chargeMode=5\n") >= 0);
        check("recorder fails: logged 5 times, then every 100th", count(text("logs/evdata.log"), "charge recorder: failure") == 6);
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
