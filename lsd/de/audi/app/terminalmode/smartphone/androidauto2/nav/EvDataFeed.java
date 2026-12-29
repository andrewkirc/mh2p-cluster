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
 *  - /mnt/ota/modkit/Logs/evcharge.log  measured DC charging power, see EvChargeRecorder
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
import java.io.FileWriter;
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

    private static EvDataFeed instance;
    private static int heartbeatS = 10;   /* interval_s from evroute.conf, same clamp as evroute.c */

    private final IContext context;
    private final String trackedIfc;
    private final String listenerIfc;
    private final int[] attrs;
    private Object listener;            /* the proxy */

    private static final Map values = new TreeMap();   /* key -> String, written to /tmp/evdata */
    private static final Map counts = new HashMap();   /* callback name -> Integer */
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

    private static void startRecorder() {
        try {
            recorder = new EvChargeRecorder(CHARGE_LOG);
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
                line = line.trim();
                if (line.startsWith("interval_s=")) s = Integer.parseInt(line.substring(11).trim());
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
        if (KOMBI_IFC.equals(trackedIfc)) temperatureGone();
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
        boolean changed = extract(name, args);
        if (changed) {
            values.put("ts", Long.toString(System.currentTimeMillis() / 1000L));
            write();
        }
        record(name, args);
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

    private static synchronized void temperatureGone() {
        if (values.get("outside_temp.state") == null) return;
        values.put("outside_temp.state", "0");
        write();
        record(TEMP_CALLBACK, new Object[] { null, new Integer(0) });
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

    /* Pull the values evroute will use. Raw numbers with their unit/state codes; evroute converts. */
    private static boolean extract(String name, Object[] a) {
        if (a == null || a.length == 0) return false;
        int before = values.hashCode();
        if ("updateHybridCharge".equals(name)) {
            put("hybrid_charge", a[0]);
        } else if ("updateRDResidualEnergy1".equals(name)) {
            putFields("residual_energy", a[0], new String[] { "value", "unit", "state" });
        } else if ("updateRDMaxRange1".equals(name)) {
            putFields("max_range", a[0], new String[] { "currentRangeValue", "currentRangeUnit", "state" });
        } else if ("updateRDCurrentRange".equals(name)) {
            Object total = field(a[0], "totalRange");
            Object primary = field(a[0], "primaryRange");
            putFields("range_total", total, new String[] { "currentRangeValue", "currentRangeUnit", "state" });
            putFields("range_primary", primary, new String[] { "currentRangeValue", "currentRangeUnit", "state" });
        } else if ("updateRDEnergyRange".equals(name) && a.length >= 2) {
            put("energy_range_kind", a[0]);
            putFields("energy_range", field(a[1], "energyRange"), new String[] { "value", "state" });
            putFields("energy_range_max", field(a[1], "maxEnergyRange"), new String[] { "value", "state" });
            if (a.length >= 3) put("energy_range_unit", a[2]);
        } else if ("updateRDConsumptionSpeedRelatedCurrentMode".equals(name) && a.length >= 3) {
            put("speed_cons_unit", a[0]);
            for (int i = 1; i <= 10; i++) {
                putFields("speed_cons_" + i, field(a[1], "realValue" + i), new String[] { "value", "state" });
            }
            putFields("speed_threshold", a[2], new String[] { "value", "state" });
        } else if ("updateRDConsumptionConsumersCurrentMode".equals(name) && a.length >= 2) {
            put("aux_unit", a[0]);
            putFields("aux_tme_interior", field(a[1], "tmeInterior"), new String[] { "value", "state" });
            putFields("aux_tme_components", field(a[1], "tmeComponents"), new String[] { "value", "state" });
            putFields("aux_comfort", field(a[1], "comfortNetwork"), new String[] { "value", "state" });
            putFields("aux_residual", field(a[1], "residualNetwork"), new String[] { "value", "state" });
        } else if ("updateRDGradeConsumption".equals(name)) {
            putFields("grade_rise", field(a[0], "riseConsumption"), new String[] { "value", "state" });
            putFields("grade_fall", field(a[0], "fallConsumption"), new String[] { "value", "state" });
        } else if ("updateBatteryControlChargeState".equals(name)) {
            putFields("charge", a[0], new String[] { "chargeMode", "chargeState", "currentChargeLevel",
                    "remainingChargeTime", "currentChargeRange", "unitRange", "targetSOC" });
        } else if ("updateRDTargetSOCCharging".equals(name)) {
            putFields("target_soc", a[0], new String[] { "socValue", "socValueState" });
        } else if (TEMP_CALLBACK.equals(name)) {
            double c = outsideTempC(a);
            values.put("outside_temp.state", c == c ? "1" : "0");
            if (c == c) values.put("outside_temp.value", "" + Math.round(c * 2.0) / 2.0);
        } else {
            return false;
        }
        return values.hashCode() != before;
    }

    private static void put(String key, Object v) {
        values.put(key, String.valueOf(v));
    }

    private static void putFields(String prefix, Object o, String[] names) {
        if (o == null) return;
        for (int i = 0; i < names.length; i++) {
            Object v = field(o, names[i]);
            if (v != null) values.put(prefix + "." + names[i], String.valueOf(v));
        }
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

    private static synchronized void log(String s) {
        try {
            File f = new File(LOG);
            if (f.length() > LOG_MAX) {
                /* rotate: keep the newest data, at most 2 x LOG_MAX on disk */
                File old = new File(LOG + ".1");
                old.delete();
                f.renameTo(old);
                f = new File(LOG);
            }
            FileWriter w = new FileWriter(f, true);
            w.write((System.currentTimeMillis() / 1000L) + " " + s + "\n");
            w.close();
        } catch (Throwable ignore) { }
    }
}
