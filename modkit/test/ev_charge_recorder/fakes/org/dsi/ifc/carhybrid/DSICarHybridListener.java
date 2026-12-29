package org.dsi.ifc.carhybrid;
public interface DSICarHybridListener extends org.dsi.ifc.base.DSIListener { void updateBatteryControlChargeState(Object state, int valid); void updateHybridCharge(int charge, int valid); }
