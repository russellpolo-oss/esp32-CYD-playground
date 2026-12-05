#ifndef CYD_COMMON_H
#define CYD_COMMON_H

#include <Arduino.h>

static const uint32_t CYD_STARTUP_DEFAULT_TIMEOUT_MS = 5000UL;

void setup_display();
void setup_touch();

bool cydStartup(
    const char* programName,
    const char* programVersion,
    uint32_t timeoutMs = CYD_STARTUP_DEFAULT_TIMEOUT_MS
);

void cydReturnToMenu();

#endif
