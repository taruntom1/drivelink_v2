// I2C side of the spike: filled in by plan step 4.

#include "tests.hpp"

namespace spike {

void runI2cMaster(const Args &args)
{
    (void)args;
    printError("i2c_master", "not built yet");
}

bool startI2cSlave(const Args &args)
{
    (void)args;
    printError("i2c_slave", "not built yet");
    return false;
}

void stopI2cSlave() {}

bool i2cSlaveRunning() { return false; }

} // namespace spike
