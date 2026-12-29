package de.audi.app.terminalmode.osgi; import org.osgi.framework.*; import org.osgi.util.tracker.*;
public interface IServiceManager { IServiceTracker createServiceTracker(Class c, ServiceTrackerCustomizer z); Object getService(ServiceReference r); ServiceRegistration registerDSIListener(int i, String s, org.dsi.ifc.base.DSIListener l); }
