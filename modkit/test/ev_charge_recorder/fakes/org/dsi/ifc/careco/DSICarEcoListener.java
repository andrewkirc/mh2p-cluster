package org.dsi.ifc.careco;
/* arguments as in the car's log: the valid flag comes last */
public interface DSICarEcoListener extends org.dsi.ifc.base.DSIListener {
    void updateRDResidualEnergy1(Object energy, int valid);
    void updateRDMaxRange1(Object range, int valid);
    void updateRDCurrentRange(Object range, int valid);
    void updateRDEnergyRange(int kind, Object range, int unit, int valid);
    void updateRDConsumptionSpeedRelatedCurrentMode(int mode, Object consumption, Object threshold, int valid);
    void updateRDConsumptionConsumersCurrentMode(int mode, Object consumption, int valid);
    void updateRDGradeConsumption(Object consumption, int valid);
    void updateRDTargetSOCCharging(Object soc, int valid);
}
