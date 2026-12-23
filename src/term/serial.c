/*
 * termica - serial ports. See serial.h.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* CRTSCTS, CMSPAR, cfmakeraw, strerror */
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "serial.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <setupapi.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

const char *const SERIAL_PARITY_NAMES[] = { "none", "odd", "even", "mark", "space", nullptr };
const char *const SERIAL_FLOW_NAMES[] = { "none", "xonxoff", "rtscts", "dsrdtr", nullptr };
const char *const SERIAL_NEWLINE_NAMES[] = { "cr", "lf", "crlf", nullptr };

static const char *const STOP_TEXT[] = { "1", "1.5", "2" };

static void set_text(char *error, size_t size, const char *text)
{
    if (error && size)
        snprintf(error, size, "%s", text);
}

/* ------------------------------------------------------------------------- */
/* Settings                                                                   */
/* ------------------------------------------------------------------------- */

void serial_config_default(SerialConfig *config)
{
    *config = (SerialConfig){
        .baud = 115200, .data_bits = 8, .parity = SERIAL_PARITY_NONE,
        .stop_bits = SERIAL_STOP_1, .flow = SERIAL_FLOW_NONE,
        .newline = SERIAL_NEWLINE_CR, .dtr = true, .rts = true,
    };
}

/* Windows ports are device names ("COM3", "CNCA0"), never paths; POSIX
 * ports live in /dev. Either way nothing that could break out of a title or
 * a message is allowed. */
static bool port_name_ok(const char *port)
{
    const char *name = port;

    if (!memchr(port, '\0', SERIAL_PORT_MAX))
        return false;
#ifndef _WIN32
    if (strncmp(port, "/dev/", 5) != 0 || strstr(port, ".."))
        return false;
    name = port + 5;
#endif
    if (!name[0])
        return false;
    for (; *name; name++) {
        char c = *name;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
#ifndef _WIN32
        ok = ok || c == '/' || c == ':' || c == '+';
#endif
        if (!ok)
            return false;
    }
    return true;
}

bool serial_config_validate(const SerialConfig *config, char *error,
                            size_t error_size)
{
    const char *problem = nullptr;

    if (!port_name_ok(config->port))
#ifdef _WIN32
        problem = "port must be a port name such as \"COM3\"";
#else
        problem = "port must be a device such as \"/dev/ttyUSB0\"";
#endif
    else if (config->baud < 50 || config->baud > 20000000)
        problem = "baud must be from 50 to 20000000";
    else if (config->data_bits < 5 || config->data_bits > 8)
        problem = "data_bits must be from 5 to 8";
    else if ((unsigned)config->parity > SERIAL_PARITY_SPACE ||
             (unsigned)config->stop_bits > SERIAL_STOP_2 ||
             (unsigned)config->flow > SERIAL_FLOW_DSRDTR ||
             (unsigned)config->newline > SERIAL_NEWLINE_CRLF)
        problem = "unknown serial setting";
    else if (config->stop_bits == SERIAL_STOP_1_5 && config->data_bits != 5)
        problem = "1.5 stop bits need 5 data bits";
    else if (config->stop_bits == SERIAL_STOP_2 && config->data_bits == 5)
        problem = "2 stop bits need 6 to 8 data bits";
#ifndef _WIN32
    else if (config->stop_bits == SERIAL_STOP_1_5)
        problem = "1.5 stop bits are not supported on this system";
    else if (config->flow == SERIAL_FLOW_DSRDTR)
        problem = "dsrdtr flow control is not supported on this system";
#ifndef CMSPAR
    else if (config->parity >= SERIAL_PARITY_MARK)
        problem = "mark and space parity are not supported on this system";
#endif
#endif
    if (problem)
        set_text(error, error_size, problem);
    return !problem;
}

void serial_config_describe(const SerialConfig *config, char *out, size_t size)
{
    static const char letters[] = { 'N', 'O', 'E', 'M', 'S' };

    snprintf(out, size, "%s %u %u%c%s", config->port, (unsigned)config->baud,
             (unsigned)config->data_bits, letters[config->parity],
             STOP_TEXT[config->stop_bits]);
}

/* ------------------------------------------------------------------------- */
/* Text to the device                                                         */
/* ------------------------------------------------------------------------- */

size_t serial_encode_input(SerialNewline newline, const uint8_t *in,
                           size_t length, uint8_t *out)
{
    size_t used = 0;

    for (size_t i = 0; i < length; i++) {
        bool pair = in[i] == '\r' && i + 1 < length && in[i + 1] == '\n';

        if (pair) {
            /* A script that wrote CR LF asked for exactly that. */
            out[used++] = '\r';
            out[used++] = '\n';
            i++;
        } else if (in[i] == '\r') {
            if (newline != SERIAL_NEWLINE_LF)
                out[used++] = '\r';
            if (newline != SERIAL_NEWLINE_CR)
                out[used++] = '\n';
        } else {
            out[used++] = in[i];
        }
    }
    return used;
}

size_t serial_encode_echo(const uint8_t *in, size_t length, uint8_t *out)
{
    size_t used = 0;

    /* Arrow and function keys arrive as whole escape sequences. */
    if (length > 0 && in[0] == 0x1b)
        return 0;
    for (size_t i = 0; i < length; i++) {
        uint8_t c = in[i];

        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < length && in[i + 1] == '\n')
                i++;
            out[used++] = '\r';
            out[used++] = '\n';
        } else if (c == 0x7f || c == '\b') {
            memcpy(out + used, "\b \b", 3);
            used += 3;
        } else if (c >= 0x20 || c == '\t') {
            out[used++] = c;
        }
    }
    return used;
}

/* ------------------------------------------------------------------------- */
/* Port list                                                                  */
/* ------------------------------------------------------------------------- */

/* Digits compare as numbers, so COM3 comes before COM10. */
static int compare_ports(const void *left, const void *right)
{
    const char *a = ((const SerialPortInfo *)left)->name;
    const char *b = ((const SerialPortInfo *)right)->name;

    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            char *a_end, *b_end;
            unsigned long x = strtoul(a, &a_end, 10);
            unsigned long y = strtoul(b, &b_end, 10);

            if (x != y)
                return x < y ? -1 : 1;
            a = a_end;
            b = b_end;
        } else {
            if (*a != *b)
                return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            a++;
            b++;
        }
    }
    return (*a != '\0') - (*b != '\0');
}

#ifdef _WIN32

static void describe_error(char *error, size_t size, const char *what, DWORD code)
{
    wchar_t wide[256] = L"";
    char    message[512] = "";
    DWORD   length;

    if (!error || !size)
        return;
    if (code == ERROR_ACCESS_DENIED) {
        snprintf(error, size, "%s: in use by another program", what);
        return;
    }
    if (code == ERROR_FILE_NOT_FOUND) {
        snprintf(error, size, "%s: no such port", what);
        return;
    }
    length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                            nullptr, code, 0, wide, 256, nullptr);
    while (length > 0 && (wide[length - 1] == L'\n' || wide[length - 1] == L'\r' ||
                          wide[length - 1] == L' '))
        wide[--length] = L'\0';
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, message, (int)sizeof message, nullptr, nullptr);
    snprintf(error, size, "%s: %s (error %lu)", what,
             message[0] ? message : "failed", (unsigned long)code);
}

/* Friendly names ("USB Serial Port (COM3)") for the ports already listed. */
static void add_descriptions(SerialPortInfo *ports, int count)
{
    /* GUID_DEVCLASS_PORTS, spelled out to avoid initguid.h ordering. */
    static const GUID ports_class = {
        0x4d36e978, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
    };
    SP_DEVINFO_DATA device = { .cbSize = sizeof device };
    HDEVINFO devices = SetupDiGetClassDevsW(&ports_class, nullptr, nullptr, DIGCF_PRESENT);

    if (devices == INVALID_HANDLE_VALUE)
        return;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &device); i++) {
        wchar_t port[SERIAL_PORT_MAX] = L"", friendly[160] = L"";
        char    name[SERIAL_PORT_MAX * 3];
        DWORD   size = sizeof port - sizeof port[0];
        HKEY    key = SetupDiOpenDevRegKey(devices, &device, DICS_FLAG_GLOBAL, 0,
                                           DIREG_DEV, KEY_QUERY_VALUE);
        LSTATUS status;

        if (key == INVALID_HANDLE_VALUE)
            continue;
        status = RegQueryValueExW(key, L"PortName", nullptr, nullptr, (BYTE *)port, &size);
        RegCloseKey(key);
        if (status != ERROR_SUCCESS ||
            !WideCharToMultiByte(CP_UTF8, 0, port, -1, name, (int)sizeof name, nullptr, nullptr) ||
            !SetupDiGetDeviceRegistryPropertyW(devices, &device, SPDRP_FRIENDLYNAME, nullptr,
                                               (BYTE *)friendly,
                                               sizeof friendly - sizeof friendly[0], nullptr))
            continue;
        for (int p = 0; p < count; p++) {
            if (_stricmp(ports[p].name, name) != 0)
                continue;
            if (!WideCharToMultiByte(CP_UTF8, 0, friendly, -1, ports[p].description,
                                     (int)sizeof ports[p].description, nullptr, nullptr))
                ports[p].description[0] = '\0';
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
}

int serial_list_ports(SerialPortInfo *out, int capacity)
{
    HKEY key;
    int  count = 0;

    /* Every serial driver, virtual ones included, registers here. */
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return 0;
    for (DWORD i = 0; count < capacity; i++) {
        wchar_t value[256], port[SERIAL_PORT_MAX] = L"";
        DWORD   value_length = 256;
        DWORD   size = sizeof port - sizeof port[0];
        DWORD   type = 0;
        LSTATUS status = RegEnumValueW(key, i, value, &value_length, nullptr, &type,
                                       (BYTE *)port, &size);

        if (status == ERROR_MORE_DATA)
            continue;
        if (status != ERROR_SUCCESS)
            break;
        out[count] = (SerialPortInfo){ 0 };
        if (type == REG_SZ &&
            WideCharToMultiByte(CP_UTF8, 0, port, -1, out[count].name,
                                (int)sizeof out[count].name, nullptr, nullptr) > 0 &&
            port_name_ok(out[count].name))
            count++;
    }
    RegCloseKey(key);
    if (count > 0)
        add_descriptions(out, count);
    qsort(out, (size_t)count, sizeof *out, compare_ports);
    return count;
}

/* ------------------------------------------------------------------------- */
/* Device calls (Windows)                                                     */
/* ------------------------------------------------------------------------- */

void serial_fill_dcb(const SerialConfig *config, DCB *dcb)
{
    static const BYTE parity[] = { NOPARITY, ODDPARITY, EVENPARITY, MARKPARITY, SPACEPARITY };
    static const BYTE stop[] = { ONESTOPBIT, ONE5STOPBITS, TWOSTOPBITS };

    dcb->BaudRate = config->baud;
    dcb->ByteSize = config->data_bits;
    dcb->Parity = parity[config->parity];
    dcb->StopBits = stop[config->stop_bits];
    dcb->fBinary = TRUE;
    dcb->fParity = config->parity != SERIAL_PARITY_NONE;
    dcb->fOutxCtsFlow = config->flow == SERIAL_FLOW_RTSCTS;
    dcb->fOutxDsrFlow = config->flow == SERIAL_FLOW_DSRDTR;
    dcb->fDsrSensitivity = FALSE;
    dcb->fDtrControl = config->flow == SERIAL_FLOW_DSRDTR ? DTR_CONTROL_HANDSHAKE
                       : config->dtr ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    dcb->fRtsControl = config->flow == SERIAL_FLOW_RTSCTS ? RTS_CONTROL_HANDSHAKE
                       : config->rts ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
    dcb->fOutX = config->flow == SERIAL_FLOW_XONXOFF;
    dcb->fInX = config->flow == SERIAL_FLOW_XONXOFF;
    dcb->fTXContinueOnXoff = TRUE;
    dcb->XonChar = 0x11;
    dcb->XoffChar = 0x13;
    dcb->XonLim = 2048;
    dcb->XoffLim = 512;
    dcb->fErrorChar = FALSE;
    dcb->fNull = FALSE;
    /* A framing error must not stop all I/O until ClearCommError. */
    dcb->fAbortOnError = FALSE;
}

bool serial_port_apply(intptr_t port, const SerialConfig *config, char *error,
                       size_t error_size)
{
    HANDLE handle = (HANDLE)port;
    DCB    dcb = { .DCBlength = sizeof dcb };

    if (!GetCommState(handle, &dcb)) {
        describe_error(error, error_size, "not a serial port", GetLastError());
        return false;
    }
    serial_fill_dcb(config, &dcb);
    if (!SetCommState(handle, &dcb)) {
        describe_error(error, error_size, "the port refused these settings", GetLastError());
        return false;
    }
    return true;
}

intptr_t serial_port_open(const SerialConfig *config, char *error,
                          size_t error_size)
{
    /* A read returns as soon as anything arrives, or empty after half a
     * second, which is when a vanished device is noticed on drivers that do
     * not fail the read. Writes wait for as long as flow control says. */
    COMMTIMEOUTS timeouts = {
        .ReadIntervalTimeout = MAXDWORD, .ReadTotalTimeoutMultiplier = MAXDWORD,
        .ReadTotalTimeoutConstant = 500,
    };
    wchar_t path[SERIAL_PORT_MAX + 8];
    HANDLE  handle;

    if (!serial_config_validate(config, error, error_size))
        return SERIAL_INVALID;
    /* The device namespace prefix is required from COM10 up. */
    swprintf(path, sizeof path / sizeof path[0], L"\\\\.\\%hs", config->port);
    handle = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        describe_error(error, error_size, config->port, GetLastError());
        return SERIAL_INVALID;
    }
    if (!serial_port_apply((intptr_t)handle, config, error, error_size)) {
        CloseHandle(handle);
        return SERIAL_INVALID;
    }
    (void)SetupComm(handle, 65536, 16384);
    if (!SetCommTimeouts(handle, &timeouts)) {
        describe_error(error, error_size, config->port, GetLastError());
        CloseHandle(handle);
        return SERIAL_INVALID;
    }
    return (intptr_t)handle;
}

void serial_port_close(intptr_t port)
{
    if (port == SERIAL_INVALID)
        return;
    /* A driver may hold the close until its output has drained, which flow
     * control can prevent for ever. */
    (void)PurgeComm((HANDLE)port, PURGE_TXABORT | PURGE_TXCLEAR);
    CloseHandle((HANDLE)port);
}

bool serial_port_set_line(intptr_t port, SerialLine line, bool on)
{
    DWORD function = line == SERIAL_LINE_DTR ? (on ? SETDTR : CLRDTR)
                                             : (on ? SETRTS : CLRRTS);

    return EscapeCommFunction((HANDLE)port, function) != 0;
}

bool serial_port_set_break(intptr_t port, bool on)
{
    return (on ? SetCommBreak((HANDLE)port) : ClearCommBreak((HANDLE)port)) != 0;
}

bool serial_port_signals(intptr_t port, SerialSignals *out)
{
    DWORD status = 0;

    if (!GetCommModemStatus((HANDLE)port, &status))
        return false;
    *out = (SerialSignals){
        .cts = (status & MS_CTS_ON) != 0, .dsr = (status & MS_DSR_ON) != 0,
        .ri = (status & MS_RING_ON) != 0, .cd = (status & MS_RLSD_ON) != 0,
    };
    return true;
}

#else /* POSIX */

static void describe_error(char *error, size_t size, const char *what, int code)
{
    if (error && size)
        snprintf(error, size, "%s: %s", what,
                 code == EBUSY ? "in use by another program" : strerror(code));
}

static bool is_serial_device(const char *name)
{
#ifdef __APPLE__
    return strncmp(name, "cu.", 3) == 0;
#else
    static const char *const prefixes[] = {
        "ttyUSB", "ttyACM", "ttyAMA", "ttyTHS", "ttymxc", "ttySC", "ttyFIQ", "rfcomm",
    };

    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++)
        if (strncmp(name, prefixes[i], strlen(prefixes[i])) == 0)
            return true;
    if (strncmp(name, "ttyS", 4) == 0) {
        /* The 8250 driver makes nodes for UARTs that do not exist; those
         * have type 0. */
        char  path[64 + SERIAL_PORT_MAX];
        FILE *file;
        int   type = 0;

        snprintf(path, sizeof path, "/sys/class/tty/%.100s/type", name);
        file = fopen(path, "r");
        if (!file)
            return false;
        if (fscanf(file, "%d", &type) != 1)
            type = 0;
        fclose(file);
        return type != 0;
    }
    return false;
#endif
}

int serial_list_ports(SerialPortInfo *out, int capacity)
{
    DIR *dir = opendir("/dev");
    struct dirent *entry;
    int count = 0;

    if (!dir)
        return 0;
    while (count < capacity && (entry = readdir(dir)) != nullptr) {
        if (strlen(entry->d_name) > 100 || !is_serial_device(entry->d_name))
            continue;
        out[count] = (SerialPortInfo){ 0 };
        snprintf(out[count].name, sizeof out[count].name, "/dev/%.100s", entry->d_name);
        if (port_name_ok(out[count].name))
            count++;
    }
    closedir(dir);
    qsort(out, (size_t)count, sizeof *out, compare_ports);
    return count;
}

static bool set_speed(struct termios *tio, uint32_t baud)
{
#ifdef __APPLE__
    return cfsetspeed(tio, (speed_t)baud) == 0;
#else
    static const struct { uint32_t baud; speed_t code; } speeds[] = {
        { 50, B50 }, { 75, B75 }, { 110, B110 }, { 134, B134 }, { 150, B150 },
        { 200, B200 }, { 300, B300 }, { 600, B600 }, { 1200, B1200 },
        { 1800, B1800 }, { 2400, B2400 }, { 4800, B4800 }, { 9600, B9600 },
        { 19200, B19200 }, { 38400, B38400 }, { 57600, B57600 },
        { 115200, B115200 }, { 230400, B230400 }, { 460800, B460800 },
        { 500000, B500000 }, { 576000, B576000 }, { 921600, B921600 },
        { 1000000, B1000000 }, { 1152000, B1152000 }, { 1500000, B1500000 },
        { 2000000, B2000000 }, { 2500000, B2500000 }, { 3000000, B3000000 },
        { 3500000, B3500000 }, { 4000000, B4000000 },
    };

    for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; i++)
        if (speeds[i].baud == baud)
            return cfsetispeed(tio, speeds[i].code) == 0 &&
                   cfsetospeed(tio, speeds[i].code) == 0;
    return false;
#endif
}

bool serial_port_apply(intptr_t port, const SerialConfig *config, char *error,
                       size_t error_size)
{
    static const tcflag_t sizes[] = { CS5, CS6, CS7, CS8 };
    int fd = (int)port;
    struct termios tio;

    if (tcgetattr(fd, &tio) < 0) {
        describe_error(error, error_size, "not a serial port", errno);
        return false;
    }
    cfmakeraw(&tio);
    tio.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
    tio.c_cflag |= CLOCAL | CREAD | sizes[config->data_bits - 5];
    if (config->parity != SERIAL_PARITY_NONE)
        tio.c_cflag |= PARENB;
    if (config->parity == SERIAL_PARITY_ODD || config->parity == SERIAL_PARITY_MARK)
        tio.c_cflag |= PARODD;
#ifdef CMSPAR
    tio.c_cflag &= ~(tcflag_t)CMSPAR;
    if (config->parity >= SERIAL_PARITY_MARK)
        tio.c_cflag |= CMSPAR;
#endif
    if (config->stop_bits == SERIAL_STOP_2)
        tio.c_cflag |= CSTOPB;
    if (config->flow == SERIAL_FLOW_RTSCTS)
        tio.c_cflag |= CRTSCTS;
    tio.c_iflag &= ~(tcflag_t)(IXON | IXOFF | IXANY);
    if (config->flow == SERIAL_FLOW_XONXOFF)
        tio.c_iflag |= IXON | IXOFF;
    /* With VMIN 0 an idle line would read as end of file. */
    tio.c_cc[VMIN] = 1;
    tio.c_cc[VTIME] = 0;
    if (!set_speed(&tio, config->baud)) {
        set_text(error, error_size, "this system does not support that baud rate");
        return false;
    }
    if (tcsetattr(fd, TCSANOW, &tio) < 0) {
        describe_error(error, error_size, "the port refused these settings", errno);
        return false;
    }
    /* Ports without modem lines (pseudoterminals, some adapters) refuse
     * these; the data lines still work. */
    (void)serial_port_set_line(port, SERIAL_LINE_DTR, config->dtr);
    if (config->flow != SERIAL_FLOW_RTSCTS)
        (void)serial_port_set_line(port, SERIAL_LINE_RTS, config->rts);
    return true;
}

intptr_t serial_port_open(const SerialConfig *config, char *error,
                          size_t error_size)
{
    int fd;

    if (!serial_config_validate(config, error, error_size))
        return SERIAL_INVALID;
    fd = open(config->port, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        describe_error(error, error_size, config->port, errno);
        return SERIAL_INVALID;
    }
    if (!serial_port_apply(fd, config, error, error_size)) {
        close(fd);
        return SERIAL_INVALID;
    }
    (void)ioctl(fd, TIOCEXCL);
    return fd;
}

void serial_port_close(intptr_t port)
{
    if (port == SERIAL_INVALID)
        return;
    /* The kernel would wait up to 30 seconds for output that flow control
     * holds back. */
    (void)tcflush((int)port, TCOFLUSH);
    close((int)port);
}

bool serial_port_set_line(intptr_t port, SerialLine line, bool on)
{
    int bits = line == SERIAL_LINE_DTR ? TIOCM_DTR : TIOCM_RTS;

    return ioctl((int)port, on ? TIOCMBIS : TIOCMBIC, &bits) == 0;
}

bool serial_port_set_break(intptr_t port, bool on)
{
    return ioctl((int)port, on ? TIOCSBRK : TIOCCBRK) == 0;
}

bool serial_port_signals(intptr_t port, SerialSignals *out)
{
    int bits = 0;

    if (ioctl((int)port, TIOCMGET, &bits) < 0)
        return false;
    *out = (SerialSignals){
        .cts = (bits & TIOCM_CTS) != 0, .dsr = (bits & TIOCM_DSR) != 0,
        .ri = (bits & TIOCM_RI) != 0, .cd = (bits & TIOCM_CD) != 0,
    };
    return true;
}

#endif
