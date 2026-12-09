/** Host stand-in: the clock. */
#pragma once

#include <stdint.h>

typedef struct {
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t day;
    uint8_t month;
    uint16_t year;
    uint8_t weekday;
} DateTime;

/** Always 2026-12-08 14:03:27, so that output can be compared */
void furi_hal_rtc_get_datetime(DateTime* datetime);
