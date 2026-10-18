#pragma once
/* COM port for the ITAP link (Win32): 38400 8N1, no flow control, DTR/RTS off - what RS-MS3W sets on a real
 * radio's cable (DESIGN.md 1.6). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct serial_port serial_port_t;

/* name: "COM21" etc. Returns NULL (and prints why) on failure. */
serial_port_t *serial_open(const char *name);
/* The same at another rate (DV3000 over USB: 460800; the ESP32-S3's built-in USB ignores the rate). */
serial_port_t *serial_open_baud(const char *name, unsigned baud);
void serial_close(serial_port_t *p);

/* Waits up to about timeout_ms for data; returns the number of bytes read (0 = nothing), -1 on error. */
int serial_read(serial_port_t *p, uint8_t *buf, size_t max, unsigned timeout_ms);

/* Writes all bytes; false on error. */
bool serial_write(serial_port_t *p, const uint8_t *data, size_t len);
