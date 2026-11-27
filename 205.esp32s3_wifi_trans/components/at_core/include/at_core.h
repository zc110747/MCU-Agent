/* AT command engine -- transport independent.
 *
 * Layering
 * --------
 *   host_port  ->  at_core  ->  at_wifi / at_net / at_sys
 *                  (this)
 *
 * at_core knows nothing about UART, WiFi or sockets.  It is handed bytes and
 * hands back bytes through a bound TX function, which is what lets the same
 * engine sit behind a UART today and behind an SPI slave later: only the byte
 * pump and the bridge callbacks change.
 *
 * States
 * ------
 *   LINE         assembling an AT line, echo on
 *   RAW          inside AT+CIPSEND=<len>: exactly <len> bytes are payload
 *   TRANSPARENT  everything is payload except the "+++" escape
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 512 bytes: a WPA2 passphrase is 64, an SSID 32, a full CIPSTART with a long
 * host name is under 200.  256 was tight enough to reject legitimate lines. */
#define AT_LINE_MAX   512
#define AT_ARG_MAX    16
#define AT_CMD_MAX    64

typedef enum {
    AT_FMT_EXEC = 0,   /* AT+CMD            */
    AT_FMT_SET,        /* AT+CMD=a,b,c      */
    AT_FMT_QUERY,      /* AT+CMD?           */
    AT_FMT_TEST,       /* AT+CMD=?          */
} at_fmt_t;

typedef struct {
    at_fmt_t fmt;
    int argc;
    char *argv[AT_ARG_MAX];
} at_args_t;

/* Handler return contract: the engine prints the terminator, so a handler that
 * already emitted its own reply returns AT_RC_SILENT and never writes OK. */
typedef enum {
    AT_RC_OK = 0,      /* engine prints "OK"      */
    AT_RC_ERROR,       /* engine prints "ERROR"   */
    AT_RC_SILENT,      /* handler replied itself  */
    AT_RC_BUSY,        /* engine prints "busy p..." */
} at_rc_t;

typedef at_rc_t (*at_cmd_fn_t)(const at_args_t *args);

typedef struct {
    const char *name;  /* "AT" prefix excluded, e.g. "+CWJAP"; "E0" for ATE0 */
    at_cmd_fn_t fn;
    const char *help;
} at_cmd_t;

typedef void (*at_tx_fn_t)(const void *data, size_t len);

/* Transparent-mode bridge.  Registered by at_net; at_core calls it.
 * host_to_net returns false when the link is gone -- the engine then leaves
 * transparent mode instead of black-holing the host's data. */
typedef struct {
    bool (*host_to_net)(const uint8_t *data, size_t len);
    void (*enter)(void);
    void (*leave)(void);
} at_bridge_t;

/* ---- setup ---------------------------------------------------------- */
void at_core_bind_tx(at_tx_fn_t fn);
void at_core_bind_bridge(const at_bridge_t *bridge);
void at_core_register(const at_cmd_t *cmds, size_t count);
void at_core_start(void);

/* ---- input ---------------------------------------------------------- */
/* len == 0 means "the byte pump timed out": it drives the "+++" trailing
 * silence check and the AT+CIPSEND idle abort.  Call it even when idle. */
void at_core_feed(const uint8_t *data, size_t len);

/* ---- output --------------------------------------------------------- */
void at_out_write(const void *data, size_t len);
/* Two-part atomic write: header + payload appear as one frame, so a +IPD
 * header can never be split by another task's output. */
void at_out_write2(const void *a, size_t alen, const void *b, size_t blen);
void at_out_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

void at_resp_ok(void);
void at_resp_error(void);
void at_resp_busy(void);
void at_resp_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- unsolicited result codes --------------------------------------- */
void at_urc(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void at_urc_write2(const void *a, size_t alen, const void *b, size_t blen);

/* While a command executes its reply must not be cut in half by a URC.
 * URCs raised in the window are queued, then flushed in order. */
void at_urc_hold(bool hold);
bool at_urc_is_held(void);

/* ---- transparent mode ----------------------------------------------- */
bool at_core_in_transparent(void);
void at_core_enter_transparent(void);
/* Leaves transparent mode and prints "\r\nOK\r\n" (host-visible ack). */
void at_core_exit_transparent(void);
/* Leaves transparent mode printing nothing -- used when the link died and
 * at_net has its own URC to report. */
void at_core_abort_transparent(void);

/* ---- CIPSEND payload capture ---------------------------------------- */
typedef bool (*at_raw_sink_t)(const uint8_t *data, size_t len, void *ctx);
/* Rejects (returns false) when the engine is not in LINE state or len is out
 * of range.  The buffer is allocated here; the sink runs in the RX task. */
bool at_core_read_raw(size_t len, at_raw_sink_t sink, void *ctx);

/* ---- misc ----------------------------------------------------------- */
bool at_core_echo_enabled(void);
void at_core_set_echo(bool on);

/* Argument helpers: return false on missing / malformed input. */
bool at_arg_u32(const at_args_t *args, int idx, uint32_t *out);
bool at_arg_str(const at_args_t *args, int idx, char *out, size_t len);

#ifdef __cplusplus
}
#endif
