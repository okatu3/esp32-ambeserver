#include "serial_win.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct serial_port {
    HANDLE h;
    unsigned timeout_ms;          /* read timeout currently programmed */
};

static void print_error(const char *what, const char *name)
{
    DWORD e = GetLastError();
    char msg[256] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0, msg, sizeof(msg), NULL);
    fprintf(stderr, "[E] %s %s: error %lu %s", what, name, (unsigned long)e, msg);
}

static bool set_timeout(serial_port_t *p, unsigned ms)
{
    if (ms == p->timeout_ms) {
        return true;
    }
    /* Return as soon as any byte is there, or after ms when nothing comes. */
    COMMTIMEOUTS to = { MAXDWORD, MAXDWORD, ms ? ms : 1, 0, 1000 };
    if (!SetCommTimeouts(p->h, &to)) {
        return false;
    }
    p->timeout_ms = ms;
    return true;
}

serial_port_t *serial_open(const char *name)
{
    return serial_open_baud(name, 38400);
}

serial_port_t *serial_open_baud(const char *name, unsigned baud)
{
    char path[64];
    snprintf(path, sizeof(path), "\\\\.\\%s", name);          /* needed for COM10 and above */
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        print_error("cannot open", name);
        return NULL;
    }
    DCB dcb;
    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    GetCommState(h, &dcb);
    dcb.BaudRate = baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    if (!SetCommState(h, &dcb)) {
        print_error("cannot configure", name);
        CloseHandle(h);
        return NULL;
    }
    SetupComm(h, 4096, 4096);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    serial_port_t *p = calloc(1, sizeof(*p));
    p->h = h;
    p->timeout_ms = ~0u;
    if (!set_timeout(p, 5)) {
        print_error("cannot set timeouts", name);
        serial_close(p);
        return NULL;
    }
    return p;
}

void serial_close(serial_port_t *p)
{
    if (p) {
        CloseHandle(p->h);
        free(p);
    }
}

int serial_read(serial_port_t *p, uint8_t *buf, size_t max, unsigned timeout_ms)
{
    if (!set_timeout(p, timeout_ms)) {
        return -1;
    }
    DWORD n = 0;
    if (!ReadFile(p->h, buf, (DWORD)max, &n, NULL)) {
        DWORD errs;
        ClearCommError(p->h, &errs, NULL);
        return -1;
    }
    return (int)n;
}

bool serial_write(serial_port_t *p, const uint8_t *data, size_t len)
{
    while (len > 0) {
        DWORD n = 0;
        if (!WriteFile(p->h, data, (DWORD)len, &n, NULL) || n == 0) {
            DWORD errs;
            ClearCommError(p->h, &errs, NULL);
            return false;
        }
        data += n;
        len -= n;
    }
    return true;
}
