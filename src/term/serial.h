/*
 * termica - serial ports: settings, port listing and the device calls.
 *
 * This module knows how to name, open and set up a serial device. It does
 * not move data: pty_open_serial (pty.h) runs the reader and writer threads
 * on the handle opened here, so a serial line feeds the grid like any shell.
 *
 * Every function is called from the main thread. None touches the terminal.
 *
 * Strict C23.
 */
#ifndef TERMICA_SERIAL_H
#define TERMICA_SERIAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SERIAL_PORT_MAX 128
#define SERIAL_LIST_MAX 64
#define SERIAL_BREAK_MS_DEFAULT 250u
#define SERIAL_BREAK_MS_MAX 5000u

typedef enum SerialParity {
    SERIAL_PARITY_NONE, SERIAL_PARITY_ODD, SERIAL_PARITY_EVEN,
    SERIAL_PARITY_MARK, SERIAL_PARITY_SPACE
} SerialParity;

typedef enum SerialStop {
    SERIAL_STOP_1, SERIAL_STOP_1_5, SERIAL_STOP_2
} SerialStop;

typedef enum SerialFlow {
    SERIAL_FLOW_NONE, SERIAL_FLOW_XONXOFF, SERIAL_FLOW_RTSCTS,
    SERIAL_FLOW_DSRDTR
} SerialFlow;

/* What Enter (a carriage return from the keyboard or a paste) sends. */
typedef enum SerialNewline {
    SERIAL_NEWLINE_CR, SERIAL_NEWLINE_LF, SERIAL_NEWLINE_CRLF
} SerialNewline;

typedef enum SerialLine { SERIAL_LINE_DTR, SERIAL_LINE_RTS } SerialLine;

/* The names scripts use, in enum order, NULL-terminated. */
extern const char *const SERIAL_PARITY_NAMES[];
extern const char *const SERIAL_FLOW_NAMES[];
extern const char *const SERIAL_NEWLINE_NAMES[];

typedef struct SerialConfig {
    char          port[SERIAL_PORT_MAX]; /* "COM3" or "/dev/ttyUSB0"        */
    uint32_t      baud;
    uint8_t       data_bits;             /* 5..8                            */
    SerialParity  parity;
    SerialStop    stop_bits;
    SerialFlow    flow;
    SerialNewline newline;
    bool          implicit_cr;  /* a received LF also returns the carriage  */
    bool          local_echo;   /* show what is typed; the device does not  */
    bool          dtr;          /* line state, unless flow control owns it  */
    bool          rts;
} SerialConfig;

typedef struct SerialPortInfo {
    char name[SERIAL_PORT_MAX];
    char description[160];      /* "" when the system has none              */
} SerialPortInfo;

/* Input lines driven by the device. */
typedef struct SerialSignals {
    bool cts, dsr, ri, cd;
} SerialSignals;

/* 115200 8N1, no flow control, DTR and RTS on, Enter sends CR. No port. */
void serial_config_default(SerialConfig *config);

/* False, with the reason in error, when no device could accept this. */
bool serial_config_validate(const SerialConfig *config, char *error,
                            size_t error_size);

/* "COM3 115200 8N1". Always terminated. */
void serial_config_describe(const SerialConfig *config, char *out, size_t size);

/* Replace each lone CR in text going to the device by the configured line
 * ending; CR LF and LF pass as they are. out needs 2 * length bytes. */
size_t serial_encode_input(SerialNewline newline, const uint8_t *in,
                           size_t length, uint8_t *out);

/* What local echo shows for bytes the user typed: Enter starts a new line,
 * Backspace erases, and key sequences and other controls show nothing. out
 * needs room for 3 * length bytes. */
size_t serial_encode_echo(const uint8_t *in, size_t length, uint8_t *out);

/* The ports present now, in natural order (COM3 before COM10). */
int serial_list_ports(SerialPortInfo *out, int capacity);

/* An open device: a HANDLE on Windows (opened for overlapped I/O), a
 * nonblocking descriptor on POSIX. */
constexpr intptr_t SERIAL_INVALID = -1;

intptr_t serial_port_open(const SerialConfig *config, char *error,
                          size_t error_size);
void serial_port_close(intptr_t port);

/* Change the settings of an open port; config->port is not looked at. */
bool serial_port_apply(intptr_t port, const SerialConfig *config, char *error,
                       size_t error_size);
bool serial_port_set_line(intptr_t port, SerialLine line, bool on);
bool serial_port_set_break(intptr_t port, bool on);
bool serial_port_signals(intptr_t port, SerialSignals *out);

#ifdef _WIN32
/* Fill the fields of a DCB that config decides. Exposed for the self test. */
struct _DCB;
void serial_fill_dcb(const SerialConfig *config, struct _DCB *dcb);
#endif

/* Self tests; returns the failure count. */
int serial_selftest(void);

#endif /* TERMICA_SERIAL_H */
