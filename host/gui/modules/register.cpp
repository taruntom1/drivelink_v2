#include "register.hpp"
#include "imu.bno055/calibration_qml.hpp"
#include "receiver.flysky/receiver_panel.hpp"
#include <QQmlEngine>

namespace drivelink::gui {
void registerModulePanels() {
    static const bool registered=[] {
        // imu.bno055 (and imu.mock): one instance per engine, owned by it.
        qmlRegisterSingletonType<imu_calibration::ImuCalibration>("DriveLink.Modules.ImuBno055",1,0,"ImuCalibration",
            [](QQmlEngine *,QJSEngine *)->QObject * {return new imu_calibration::ImuCalibration;});
        qmlRegisterSingletonType<ReceiverPanel>("DriveLink.Modules.FlySky",1,0,"FlySky",
            [](QQmlEngine *,QJSEngine *)->QObject * {return new ReceiverPanel;});
        return true;
    }();
    (void)registered;
}
}
