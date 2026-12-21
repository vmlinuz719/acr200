/*
 * devices.h - Constructors for the standard devices.
 *
 * Default register addresses, interrupt levels and vectors are set here; all
 * of them can be changed with "set <device> address=... level=... vector=...".
 */
#ifndef DEVICES_H
#define DEVICES_H

#include "../device.h"

#define TTY_DEFAULT_ADDRESS  0xFF000u
#define TTY_DEFAULT_LEVEL    4
#define TTY_DEFAULT_VECTOR   0x0040u

#define RTC_DEFAULT_ADDRESS  0xFF010u
#define RTC_DEFAULT_LEVEL    6
#define RTC_DEFAULT_VECTOR   0x0044u

#define DISK_DEFAULT_ADDRESS 0xFF020u
#define DISK_DEFAULT_LEVEL   5
#define DISK_DEFAULT_VECTOR  0x0048u

device_t *tty_create(const char *name);
device_t *rtc_create(const char *name);
device_t *disk_create(const char *name);

#endif /* DEVICES_H */
