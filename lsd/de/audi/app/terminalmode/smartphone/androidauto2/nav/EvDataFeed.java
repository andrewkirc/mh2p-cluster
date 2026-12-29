/*
 * EV routing trial (andy83-projects). GPL-3.0-or-later.
 *
 * Reads the car's own range model from the DSI services DSICarEco (RangeData) and DSICarHybrid
 * (charge) and publishes it for evroute.so (the iAP2 hook in dio_manager), which sends it to the
 * iPhone as VehicleStatusUpdate (0xA101) for Apple Maps EV routing. Also publishes the outside
 * temperature (DSICarKombi) and lets EvChargeRecorder measure DC charges.
 *
 *  - /tmp/evdata                      key=value snapshot ending in end=1, rewritten on every change
 *                                     and at least every interval_s (evroute.conf) as a heartbeat:
 *                                     evroute stops sending when the file goes stale
 *  - /mnt/ota/modkit/Logs/evdata.log  every callback with all fields (first 20 per callback, then
 *                                     every 50th), for working out the unit codes on the car;
 *                                     rotates to evdata.log.1 at 400 KB
 *  - /mnt/ota/modkit/Logs/evcharge.log  measured DC charging power, see EvChargeRecorder and
 *                                     EvChargeLog
 *  - /tmp/evcharge                    copy of evcharge.log for evroute, ending in Z1
 *
 * The flash can be slow: only the thread of EvFileWorker writes to /mnt/ota, the callbacks and the
 * heartbeat just hand over what is to be written. /tmp is RAM.
 *
 * A callback without a valid value sets the state of its values to 0 in /tmp/evdata, and a service
 * that goes away does so for all of its values: an old number must not pass for a current one.
 *
 * Listener: a java.lang.reflect.Proxy over DSICarEcoListener / DSICarHybridListener, so only the
 * callbacks used here need code and every other one is a no-op. Attribute ids are the constants
 * of the stock interfaces (P2873 lsd.jar); the one for the outside temperature is known from MIB2
 * only and is looked up by name at run time. Only runs when evroute.conf is installed (ev_routing=1). Everything in
 * catch-alls: a failure here can never affect CarPlay or the HMI. Java 1.4 source level: no
 * generics, autoboxing, StringBuilder or class literals.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileOutputStream;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.HashMap;
import java.util.Iterator;
import java.util.Map;
import java.util.TreeMap;

import org.osgi.framework.ServiceReference;
import org.osgi.util.tracker.ServiceTrackerCustomizer;

import de.audi.app.terminalmode.IContext;

public final class EvDataFeed implements InvocationHandler, ServiceTrackerCustomizer {

    private static final String CONF = "/mnt/app/eso/bin/apps/cluster/evroute.conf";
    private static final String OUT = "/tmp/evdata";
    private static final String LOG = "/mnt/ota/modkit/Logs/evdata.log";
    private static final long LOG_MAX = 400000L;
    private static final String CHARGE_LOG = "/mnt/ota/modkit/Logs/evcharge.log";
    private static final String CHARGE_COPY = "/tmp/evcharge";

    private static final String ECO_IFC = "org.dsi.ifc.careco.DSICarEco";
    private static final String ECO_LSN = "org.dsi.ifc.careco.DSICarEcoListener";
    private static final String HYB_IFC = "org.dsi.ifc.carhybrid.DSICarHybrid";
    private static final String HYB_LSN = "org.dsi.ifc.carhybrid.DSICarHybridListener";
    private static final String KOMBI_IFC = "org.dsi.ifc.carkombi.DSICarKombi";
    private static final String KOMBI_LSN = "org.dsi.ifc.carkombi.DSICarKombiListener";
    private static final String TEMP_ATTR = "ATTR_BCOUTSIDETEMPERATURE";
    private static final String TEMP_CALLBACK = "updateBCOutsideTemperature";

    /* DSICarEco: RDMAXRANGE1 30, RDRESIDUALENERGY1 32, SPEEDRELATEDCURRENTMODE 52,
     * CONSUMERSCURRENTMODE 56, GRADECONSUMPTION 60, ENERGYRANGE 61, CURRENTRANGE 62, TARGETSOC 65 */
    private static final int[] ECO_ATTRS = { 30, 32, 52, 56, 60, 61, 62, 65 };
    /* DSICarHybrid: HYBRIDCHARGE 2, BATTERYCONTROLCHARGESTATE 8 */
    private static final int[] HYB_ATTRS = { 2, 8 };

    /* the callbacks of DSICarEco whose values have a state; those of DSICarHybrid have none */
    private static final String[] ECO_CALLBACKS = { "updateRDResidualEnergy1", "updateRDMaxRange1",
            "updateRDCurrentRange", "updateRDEnergyRange", "updateRDConsumptionSpeedRelatedCurrentMode",
            "updateRDConsumptionConsumersCurrentMode", "updateRDGradeConsumption", "updateRDTargetSOCCharging" };
    /* fields of a value; the state comes last */
    private static final String[] VALUE = { "value", "state" };
    private static final String[] RANGE = { "currentRangeValue", "currentRangeUnit", "state" };

    private static EvDataFeed instance;
    private static int heartbeatS = 10;   /* interval_s from evroute.conf, same clamp as evroute.c */

    private final IContext context;
    private final String trackedIfc;
    private final String listenerIfc;
    private final int[] attrs;
    private Object listener;            /* the proxy */

    private static final Map values = new TreeMap();   /* key -> String, written to /tmp/evdata */
    private static boolean changed;                    /* a value is another one since the last write */
    private static final Map counts = new HashMap();   /* callback name -> Integer */
    private static EvFileWorker worker;                /* null: nothing is logged or recorded */
    private static EvChargeRecorder recorder;          /* null when it could not be created */
    private static int recorderFailures;

    private EvDataFeed(IContext context, String trackedIfc, String listenerIfc, int[] attrs) {
        this.context = context;
        this.trackedIfc = trackedIfc;
        this.listenerIfc = listenerIfc;
        this.attrs = attrs;
    }

    /** Starts the feeds when the EV routing mod is installed. Never throws. */
    public static synchronized void start(IContext context) {
        try {
            if (instance != null || !new File(CONF).exists()) {
                return;
            }
            startWorker();
            log("start: tracking " + ECO_IFC + " and " + HYB_IFC);
            startRecorder();
            instance = new EvDataFeed(context, ECO_IFC, ECO_LSN, ECO_ATTRS);
            instance.open();
            new EvDataFeed(context, HYB_IFC, HYB_LSN, HYB_ATTRS).open();
            startHeartbeat();
            startOutsideTemp(context);
        } catch (Throwable t) {
            log("start failed: " + t);
        }
    }

    /* Without the worker the feed runs all the same, but logs and records nothing. */
    private static void startWorker() {
        if (worker != null) return;
        try {
            EvFiles files = new EvFiles();
            EvFileWorker w = new EvFileWorker(files, LOG, LOG_MAX, new EvChargeLog(files, CHARGE_LOG, CHARGE_COPY));
            w.start();
            worker = w;
        } catch (Throwable ignore) { }
    }

    private static void startRecorder() {
        if (worker == null) return;
        try {
            recorder = new EvChargeRecorder(worker);
        } catch (Throwable t) {
            log("charge recorder not available (continuing): " + t);
        }
    }

    /* Outside temperature. Interface, attribute and callback are those of MIB2 and not confirmed on
     * this unit. When one is missing the log names what there is instead. Started last and on its
     * own: the other two feeds never depend on it. */
    private static void startOutsideTemp(IContext context) {
        try {
            ClassLoader cl = instance.getClass().getClassLoader();
            Class ifc = Class.forName(KOMBI_IFC, true, cl);
            Class lsn = Class.forName(KOMBI_LSN, true, cl);
            Integer attr = null;
            try {
                attr = new Integer(ifc.getField(TEMP_ATTR).getInt(null));
            } catch (Throwable t) {
                log("outside temperature: " + TEMP_ATTR + " not found: " + t);
            }
            boolean callback = false;
            StringBuffer names = new StringBuffer(256);
            Method[] ms = lsn.getMethods();
            for (int i = 0; i < ms.length; i++) {
                String n = ms[i].getName();
                if (TEMP_CALLBACK.equals(n)) callback = true;
                if (n.toUpperCase().indexOf("TEMP") >= 0) names.append(' ').append(n);
            }
            if (attr == null || !callback) {
                if (!callback) log("outside temperature: " + TEMP_CALLBACK + " not found");
                log("outside temperature: callbacks with TEMP:" + names);
                log("outside temperature: attributes with TEMP:" + tempConstants(ifc));
            }
            if (attr != null) {
                new EvDataFeed(context, KOMBI_IFC, KOMBI_LSN, new int[] { attr.intValue() }).open();
            }
        } catch (Throwable t) {
            log("outside temperature not available (continuing): " + t);
        }
    }

    private static String tempConstants(Class ifc) {
        StringBuffer sb = new StringBuffer(256);
        Field[] fs = ifc.getFields();
        for (int i = 0; i < fs.length; i++) {
            if (fs[i].getName().toUpperCase().indexOf("TEMP") < 0) continue;
            sb.append(' ').append(fs[i].getName()).append('=');
            try { sb.append(fs[i].get(null)); } catch (Throwable t) { sb.append('?'); }
        }
        return sb.toString();
    }

    /* Rewrites the snapshot every interval_s even when nothing changed (a parked car can stay quiet
     * for minutes), so its age tells evroute whether this feed is still alive. ts keeps the time of
     * the last real change. */
    private static void startHeartbeat() {
        heartbeatS = readIntervalS();
        try {
            Thread t = new Thread(new Runnable() {
                public void run() {
                    while (true) {
                        try {
                            Thread.sleep(heartbeatS * 1000L);
                        } catch (InterruptedException e) {
                            return;
                        }
                        heartbeat();
                    }
                }
            }, "EvDataFeedHeartbeat");
            t.setDaemon(true);
            t.setPriority(Thread.MIN_PRIORITY);
            t.start();
            log("heartbeat: every " + heartbeatS + " s");
        } catch (Throwable t) {
            log("heartbeat thread failed (evroute stops sending when the file goes stale): " + t);
        }
    }

    /* same lock as handle(), so a heartbeat never interleaves with a change */
    private static synchronized void heartbeat() {
        if (!values.isEmpty()) write();
        record(null, null);
    }

    private static int readIntervalS() {
        int s = 10;
        BufferedReader r = null;
        try {
            r = new BufferedReader(new FileReader(CONF));
            String line;
            while ((line = r.readLine()) != null) {
                int eq = line.indexOf('=');
                if (eq < 0 || !"interval_s".equals(line.substring(0, eq).trim())) continue;
                /* the number at the start, 0 without one: like atoi in evroute.c */
                String v = line.substring(eq + 1).trim();
                int n = 0;
                while (n < v.length() && v.charAt(n) >= '0' && v.charAt(n) <= '9') n++;
                s = n == 0 ? 0 : Integer.parseInt(v.substring(0, n));
            }
        } catch (Throwable t) {
            log("interval_s not read, using " + s + ": " + t);
        } finally {
            try { if (r != null) r.close(); } catch (Throwable ignore) { }
        }
        return s < 5 ? 5 : s;
    }

    private void open() {
        try {
            ClassLoader cl = getClass().getClassLoader();
            Class lsn = Class.forName(listenerIfc, true, cl);
            listener = Proxy.newProxyInstance(cl, new Class[] { lsn }, this);
            try {
                context.getServiceManager().registerDSIListener(0, listenerIfc, (org.dsi.ifc.base.DSIListener) listener);
            } catch (Throwable t) {
                log(listenerIfc + ": registerDSIListener failed (continuing): " + t);
            }
            context.getServiceManager().createServiceTracker(Class.forName(trackedIfc, true, cl), this).open();
            log(trackedIfc + ": tracker open");
        } catch (Throwable t) {
            log(trackedIfc + ": open failed: " + t);
        }
    }

    /* ServiceTrackerCustomizer */
    public Object addingService(ServiceReference reference) {
        Object svc = null;
        try {
            svc = context.getServiceManager().getService(reference);
            if (!(svc instanceof org.dsi.ifc.base.DSIBase)) {
                log(trackedIfc + ": unexpected service " + svc);
                return svc;
            }
            ((org.dsi.ifc.base.DSIBase) svc).setNotification(attrs, (org.dsi.ifc.base.DSIListener) listener);
            log(trackedIfc + ": subscribed " + join(attrs) + " (" + svc.getClass().getName() + ")");
        } catch (Throwable t) {
            log(trackedIfc + ": subscribe failed: " + t);
        }
        return svc;
    }

    public void modifiedService(ServiceReference reference, Object service) { }

    public void removedService(ServiceReference reference, Object service) {
        log(trackedIfc + ": service removed");
        try {
            if (ECO_IFC.equals(trackedIfc)) gone(ECO_CALLBACKS);
            if (KOMBI_IFC.equals(trackedIfc)) gone(new String[] { TEMP_CALLBACK });
        } catch (Throwable t) {
            log(trackedIfc + ": removal failed: " + t);
        }
    }

    /* the service of these callbacks went away: as if each came once more, not valid */
    private static synchronized void gone(String[] callbacks) {
        Object[] none = { null, new Integer(0) };
        for (int i = 0; i < callbacks.length; i++) {
            extract(callbacks[i], none);
            record(callbacks[i], none);
        }
        publish();
    }

    /* InvocationHandler: every listener callback lands here. */
    public Object invoke(Object proxy, Method method, Object[] args) {
        String name = method.getName();
        try {
            if ("hashCode".equals(name)) return new Integer(System.identityHashCode(proxy));
            if ("equals".equals(name)) return Boolean.valueOf(args != null && args.length == 1 && proxy == args[0]);
            if ("toString".equals(name)) return "EvDataFeed$listener(" + listenerIfc + ")";
            if (name.startsWith("update") || name.startsWith("response")) {
                handle(name, args);
            }
        } catch (Throwable t) {
            log(name + ": handler failed: " + t);
        }
        return null;   /* all listener methods are void */
    }

    private static synchronized void handle(String name, Object[] args) {
        Integer c = (Integer) counts.get(name);
        int n = c == null ? 1 : c.intValue() + 1;
        counts.put(name, new Integer(n));
        /* charge state and the consumers (thermal management) are always logged: they show battery
         * conditioning (batteryClimateState, tmeComponents) and the DC charging curve (#8, #21) */
        boolean always = "updateBatteryControlChargeState".equals(name)
                || "updateRDConsumptionConsumersCurrentMode".equals(name);
        if (n <= 20 || n % 50 == 0 || always) {
            log("#" + n + " " + name + " " + describe(args));
        }
        extract(name, args);
        publish();
        record(name, args);
    }

    private static void publish() {
        if (!changed) return;
        changed = false;
        values.put("ts", Long.toString(System.currentTimeMillis() / 1000L));
        write();
    }

    /* Passes what the charge recorder needs on to it; without a name only the time moves on. Called
     * last and with the lock held. Whatever goes wrong in there ends here. */
    private static void record(String name, Object[] a) {
        if (recorder == null) return;
        try {
            long now = System.currentTimeMillis();
            if (name == null) {
                recorder.tick(now);
            } else if (a == null || a.length < 2) {
                return;
            } else if ("updateRDEnergyRange".equals(name) && a.length >= 4) {
                Object energy = field(a[1], "energyRange");
                Object max = field(a[1], "maxEnergyRange");
                recorder.energy(now, code(a[3]), number(field(energy, "value")), code(field(energy, "state")),
                        number(field(max, "value")), code(field(max, "state")), code(a[2]));
            } else if ("updateBatteryControlChargeState".equals(name)) {
                recorder.charge(now, a[0] == null ? 0 : code(a[1]), code(field(a[0], "chargeMode")),
                        code(field(a[0], "chargeState")), code(field(a[0], "current")));
            } else if (TEMP_CALLBACK.equals(name)) {
                double c = outsideTempC(a);
                recorder.temperature(c == c, c);
            }
        } catch (Throwable t) {
            recorderFailures++;
            if (recorderFailures <= 5 || recorderFailures % 100 == 0) {
                log("charge recorder: failure " + recorderFailures + " (continuing): " + t);
            }
        }
    }

    /* Celsius, NaN when not valid. Only the callback's valid flag (1) counts: on one MIB2 car the
     * struct's own state stayed unset. That one is in the callback log. Unit 0 = C, 1 = F. */
    private static double outsideTempC(Object[] a) {
        if (a == null || a.length < 2 || a[0] == null || code(a[1]) != 1) return Double.NaN;
        int unit = code(field(a[0], "temperatureUnit"));
        if (unit != 0 && unit != 1) return Double.NaN;
        double c = number(field(a[0], "temperatureValue"));
        if (unit == 1) c = (c - 32.0) / 1.8;
        return c >= -50.0 && c <= 60.0 ? c : Double.NaN;
    }

    /* a missing value or one of another type is NaN, a missing code -1 */
    private static float number(Object o) {
        return o instanceof Number ? Float.parseFloat(o.toString()) : Float.NaN;
    }

    private static int code(Object o) {
        return o instanceof Number ? ((Number) o).intValue() : -1;
    }

    /* Pull the values evroute will use. Raw numbers with their unit/state codes; evroute converts.
     * The last argument of every callback here is its valid flag, 1 = valid. */
    private static void extract(String name, Object[] a) {
        if (a == null || a.length == 0) return;
        boolean valid = code(a[a.length - 1]) == 1;
        Object first = valid ? a[0] : null;                    /* null: nothing valid in it */
        Object second = valid && a.length > 2 ? a[1] : null;
        if ("updateHybridCharge".equals(name)) {
            if (valid) put("hybrid_charge", a[0]);
        } else if ("updateRDResidualEnergy1".equals(name)) {
            putFields("residual_energy", first, new String[] { "value", "unit", "state" });
        } else if ("updateRDMaxRange1".equals(name)) {
            putFields("max_range", first, RANGE);
        } else if ("updateRDCurrentRange".equals(name)) {
            putFields("range_total", field(first, "totalRange"), RANGE);
            putFields("range_primary", field(first, "primaryRange"), RANGE);
        } else if ("updateRDEnergyRange".equals(name)) {
            Object max = field(second, "maxEnergyRange");
            if (valid) put("energy_range_kind", a[0]);
            putFields("energy_range", field(second, "energyRange"), VALUE);
            putFields("energy_range_max", max, VALUE);
            if (valid && a.length > 3) put("energy_range_unit", a[2]);
            /* stays when the energy is not valid any more */
            if (code(field(max, "state")) == 1 && number(field(max, "value")) > 0f) {
                put("energy_range_max.last", field(max, "value"));
            }
        } else if ("updateRDConsumptionSpeedRelatedCurrentMode".equals(name)) {
            if (valid) put("speed_cons_unit", a[0]);
            for (int i = 1; i <= 10; i++) {
                putFields("speed_cons_" + i, field(second, "realValue" + i), VALUE);
            }
            putFields("speed_threshold", valid && a.length > 3 ? a[2] : null, VALUE);
        } else if ("updateRDConsumptionConsumersCurrentMode".equals(name)) {
            if (valid) put("aux_unit", a[0]);
            putFields("aux_tme_interior", field(second, "tmeInterior"), VALUE);
            putFields("aux_tme_components", field(second, "tmeComponents"), VALUE);
            putFields("aux_comfort", field(second, "comfortNetwork"), VALUE);
            putFields("aux_residual", field(second, "residualNetwork"), VALUE);
        } else if ("updateRDGradeConsumption".equals(name)) {
            putFields("grade_rise", field(first, "riseConsumption"), VALUE);
            putFields("grade_fall", field(first, "fallConsumption"), VALUE);
        } else if ("updateBatteryControlChargeState".equals(name)) {
            putFields("charge", first, new String[] { "chargeMode", "chargeState", "currentChargeLevel",
                    "remainingChargeTime", "currentChargeRange", "unitRange", "targetSOC" });
        } else if ("updateRDTargetSOCCharging".equals(name)) {
            putFields("target_soc", first, new String[] { "socValue", "socValueState" });
        } else if (TEMP_CALLBACK.equals(name)) {
            double c = outsideTempC(a);
            put("outside_temp.state", c == c ? "1" : "0");
            if (c == c) put("outside_temp.value", "" + Math.round(c * 2.0) / 2.0);
        }
    }

    private static void put(String key, Object v) {
        String s = String.valueOf(v);
        if (!s.equals(values.put(key, s))) changed = true;
    }

    /* Not valid (null) or a field missing: state 0. "charge" has no state of this kind and stays. */
    private static void putFields(String prefix, Object o, String[] names) {
        boolean all = true;
        for (int i = 0; i < names.length; i++) {
            Object v = field(o, names[i]);
            if (v != null) put(prefix + "." + names[i], v); else all = false;
        }
        String last = names[names.length - 1];
        if (!all && ("state".equals(last) || "socValueState".equals(last))) put(prefix + "." + last, "0");
    }

    private static Object field(Object o, String name) {
        if (o == null) return null;
        try {
            Field f = o.getClass().getField(name);
            return f.get(o);
        } catch (Throwable t) {
            return null;
        }
    }

    /* key=value lines plus a final end=1, in one write. /tmp is /dev/shmem on this unit and rename
     * there failed silently (2026-12-06), so the file is overwritten in place; evroute only uses a
     * snapshot that ends with end=1. */
    private static void write() {
        try {
            StringBuffer sb = new StringBuffer(1024);
            for (Iterator it = values.entrySet().iterator(); it.hasNext();) {
                Map.Entry e = (Map.Entry) it.next();
                sb.append(e.getKey()).append('=').append(e.getValue()).append('\n');
            }
            sb.append("end=1\n");
            FileOutputStream os = new FileOutputStream(OUT, false);
            os.write(sb.toString().getBytes());
            os.close();
        } catch (Throwable t) {
            log("write " + OUT + " failed: " + t);
        }
    }

    /* one level of public fields, nested objects one more level */
    private static String describe(Object[] args) {
        StringBuffer sb = new StringBuffer(256);
        if (args == null) return "()";
        sb.append('(');
        for (int i = 0; i < args.length; i++) {
            if (i > 0) sb.append(", ");
            dump(sb, args[i], 2);
        }
        return sb.append(')').toString();
    }

    private static void dump(StringBuffer sb, Object o, int depth) {
        if (o == null || o instanceof Number || o instanceof Boolean || o instanceof String || depth == 0) {
            sb.append(o);
            return;
        }
        if (o.getClass().isArray()) {
            sb.append("[array]");
            return;
        }
        Field[] fs = o.getClass().getFields();
        sb.append('{');
        int shown = 0;
        for (int i = 0; i < fs.length; i++) {
            if (java.lang.reflect.Modifier.isStatic(fs[i].getModifiers())) continue;
            if (shown++ > 0) sb.append(' ');
            sb.append(fs[i].getName()).append('=');
            try { dump(sb, fs[i].get(o), depth - 1); } catch (Throwable t) { sb.append('?'); }
        }
        sb.append('}');
    }

    private static String join(int[] a) {
        StringBuffer sb = new StringBuffer();
        for (int i = 0; i < a.length; i++) {
            if (i > 0) sb.append(',');
            sb.append(a[i]);
        }
        return sb.toString();
    }

    /* Time and order are those of the call; the worker writes it. */
    private static void log(String s) {
        EvFileWorker w = worker;
        if (w == null) return;
        try {
            w.log(s);
        } catch (Throwable ignore) { }
    }
}
