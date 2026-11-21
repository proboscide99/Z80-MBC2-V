#pragma once

#include <Arduino.h>
#include <stdio.h>
#include <stdarg.h>

inline void serialPrintf_P(const char* fmt, ...) {
    FILE serial_stdout;
    fdev_setup_stream(&serial_stdout, [](char c, FILE*) -> int {
        Serial.write(c);
        return 0;
    }, NULL, _FDEV_SETUP_WRITE);
    
    va_list args;
    va_start(args, fmt);
    vfprintf_P(&serial_stdout, fmt, args);
    va_end(args);
}

#define SERIAL_PRINTF(fmt, ...) serialPrintf_P(PSTR(fmt), ##__VA_ARGS__)
