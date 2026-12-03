#pragma once

#include "args.hpp"

namespace spike {

/// Masters run to completion on the console task and print one JSON result
/// line. Slaves start in the background (`*_slave`) and print their result
/// on `stop`. Every function prints `{"error":...}` on a refusal.

void runSpiMaster(const Args &args);
bool startSpiSlave(const Args &args);
void stopSpiSlave();
bool spiSlaveRunning();

void runI2cMaster(const Args &args);
bool startI2cSlave(const Args &args);
void stopI2cSlave();
void holdI2cLine(const Args &args);
bool i2cSlaveRunning();

/// The register-level slave (`i2c_slave drv=ll`); startI2cSlave, stopI2cSlave,
/// holdI2cLine and i2cSlaveRunning hand over to it.
bool startI2cLlSlave(const Args &args);
void stopI2cLlSlave();
void holdI2cLlLine(const Args &args);
bool i2cLlSlaveRunning();

/// Print `{"error":"<what>","detail":"<detail>"}`.
void printError(const char *what, const char *detail);

} // namespace spike
