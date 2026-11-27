/* AT command engine: line assembly, dispatch, raw payload capture,
 * transparent-mode escape detection.
 *
 * Threading
 * ---------
 *   RX task  : host_uart polls UART0 and calls at_core_feed().  Feeding must
 *              never block on a command -- AT+CWJAP takes up to 15 s and the
 *              UART would overrun.  So feed() only assembles lines and hands
 *              them to the command queue.
 *   CMD task : pops one line, executes it, prints the terminator.  Only one
 *              command runs at a time, which is what makes "+CWLAP" safe while
 *              another command is mid-flight.
 *
 * The three states (LINE / RAW / TRANSPARENT) are mutually exclusive and are
 * the only place where "who owns the next byte" is decided.
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "at_core.h"
#include "at_internal.h"

static const char *TAG = "at_core";

#define CMD_TASK_STACK   8192
#define CMD_TASK_PRIO    8
#define REQ_QUEUE_DEPTH  4

/* "+++" is an escape only when it is preceded AND followed by silence. 20 ms
 * is the window every ESP AT module uses; anything shorter and a payload that
 * happens to contain "+++" (base64 padding, for instance) drops the link. */
#define ESC_GUARD_US     20000

/* Upper bound for AT+CIPSEND=<len>.  Bigger than any TCP segment the host can
 * hand us; a larger request is a malformed command, not a buffer to grow. */
#define RAW_MAX          8192
#define RAW_IDLE_ABORT_US (20LL * 1000 * 1000)

typedef enum {
    ST_LINE = 0,
    ST_RAW,
    ST_TRANSPARENT,
} at_state_t;

static at_cmd_t s_table[AT_CMD_MAX];
static size_t s_cmd_count;
static QueueHandle_t s_req_q;
/* Handoff between the RX task and the command task.  See submit(). */
static SemaphoreHandle_t s_cmd_done;
#define CMD_HANDOFF_TIMEOUT_MS 30000

static char s_line[AT_LINE_MAX];
static size_t s_line_len;
static bool s_line_overflow;
static bool s_echo = true;

static volatile at_state_t s_state = ST_LINE;
static int64_t s_last_rx_us;

static uint8_t s_esc_cnt;

static uint8_t *s_raw_buf;
static size_t s_raw_want;
static size_t s_raw_got;
static at_raw_sink_t s_raw_sink;
static void *s_raw_ctx;
static int64_t s_raw_last_us;

static const at_bridge_t *s_bridge;

/* ------------------------------------------------------------------ setup */

void at_core_register(const at_cmd_t *cmds, size_t count)
{
    for (size_t i = 0; i < count && s_cmd_count < AT_CMD_MAX; i++) {
        s_table[s_cmd_count++] = cmds[i];
    }
}

void at_core_bind_bridge(const at_bridge_t *bridge)
{
    s_bridge = bridge;
}

bool at_core_echo_enabled(void)
{
    return s_echo;
}

void at_core_set_echo(bool on)
{
    s_echo = on;
}

/* ------------------------------------------------------------- arg helpers */

bool at_arg_u32(const at_args_t *args, int idx, uint32_t *out)
{
    if (!args || idx < 0 || idx >= args->argc || !args->argv[idx]) {
        return false;
    }
    const char *s = args->argv[idx];
    if (*s == '\0') {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s) {
        return false;
    }
    while (*end == ' ') {
        end++;
    }
    if (*end != '\0') {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

bool at_arg_str(const at_args_t *args, int idx, char *out, size_t len)
{
    if (!args || idx < 0 || idx >= args->argc || !args->argv[idx] || !out || !len) {
        return false;
    }
    snprintf(out, len, "%s", args->argv[idx]);
    return true;
}

/* -------------------------------------------------------------- cmd lookup */

static const at_cmd_t *find_cmd(const char *name)
{
    for (size_t i = 0; i < s_cmd_count; i++) {
        if (strcasecmp(s_table[i].name, name) == 0) {
            return &s_table[i];
        }
    }
    return NULL;
}

/* Split on commas, honouring double quotes.  Quotes are stripped in place;
 * an empty token (AT+CWSAP=,,) yields a zero-length argument rather than being
 * dropped, because the position carries the meaning. */
static int split_args(char *s, at_args_t *a)
{
    a->argc = 0;

    while (*s) {
        while (*s == ' ') {
            s++;
        }
        if (*s == '\0') {
            break;
        }
        if (a->argc >= AT_ARG_MAX) {
            return -1;
        }
        if (*s == '"') {
            s++;
            a->argv[a->argc++] = s;
            while (*s && *s != '"') {
                s++;
            }
            if (*s == '"') {
                *s++ = '\0';
            }
        } else {
            a->argv[a->argc++] = s;
            while (*s && *s != ',') {
                s++;
            }
            if (*s == ',') {
                *s++ = '\0';
            }
        }
        while (*s == ' ') {
            s++;
        }
        if (*s == ',') {
            s++;
        }
    }
    return a->argc;
}

/* -------------------------------------------------------------- execution */

static at_rc_t do_execute(char *line)
{
    char *p = line;

    while (*p == ' ') {
        p++;
    }
    if (tolower((unsigned char)p[0]) != 'a' || tolower((unsigned char)p[1]) != 't') {
        return AT_RC_ERROR;
    }
    p += 2;
    while (*p == ' ') {
        p++;
    }
    if (*p == '\0') {
        return AT_RC_OK;            /* bare "AT": link check */
    }

    char *name = p;
    char *args = NULL;
    at_fmt_t fmt = AT_FMT_EXEC;

    char *sep = strpbrk(p, "=?");
    if (sep) {
        char kind = *sep;
        *sep = '\0';
        if (kind == '?') {
            if (sep[1] != '\0') {
                return AT_RC_ERROR;
            }
            fmt = AT_FMT_QUERY;
        } else if (sep[1] == '?' && sep[2] == '\0') {
            fmt = AT_FMT_TEST;
        } else {
            fmt = AT_FMT_SET;
            args = sep + 1;
        }
    }

    /* trim trailing blanks from the command name */
    char *end = name + strlen(name);
    while (end > name && end[-1] == ' ') {
        *--end = '\0';
    }
    if (*name == '\0') {
        return AT_RC_ERROR;
    }

    at_args_t a;
    memset(&a, 0, sizeof(a));
    a.fmt = fmt;
    if (args && split_args(args, &a) < 0) {
        return AT_RC_ERROR;
    }

    const at_cmd_t *cmd = find_cmd(name);
    if (!cmd || !cmd->fn) {
        ESP_LOGD(TAG, "unknown command '%s'", name);
        return AT_RC_ERROR;
    }
    return cmd->fn(&a);
}

static void submit(char *line)
{
    char *dup = strdup(line);
    if (!dup) {
        at_resp_error();
        return;
    }

    /* Drop a stale completion token before queueing, so the wait below can only
     * be satisfied by THIS command. */
    xSemaphoreTake(s_cmd_done, 0);

    if (xQueueSend(s_req_q, &dup, 0) != pdTRUE) {
        free(dup);
        at_resp_busy();
        return;
    }

    /* Block until the command finishes.
     *
     * This is what makes a pipelined host work.  A host is allowed to send
     * "AT+CIPSEND=4\r\n" and the payload in one write; without the handoff the
     * RX task would parse the payload as AT lines, because the command task has
     * not yet switched the parser into RAW state.  Waiting here guarantees the
     * state transition happens before the next byte is looked at.
     *
     * The cost is that the UART is not drained while a slow command runs
     * (AT+CWJAP, up to 15 s).  In practice the host is waiting for that reply
     * anyway; a host that streams during a connect would overrun the 4 KB RX
     * ring, and that is a deliberate, documented trade. */
    if (xSemaphoreTake(s_cmd_done, pdMS_TO_TICKS(CMD_HANDOFF_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "command did not complete in %d ms", CMD_HANDOFF_TIMEOUT_MS);
    }
}

static void cmd_task(void *arg)
{
    (void)arg;

    for (;;) {
        char *line = NULL;

        if (xQueueReceive(s_req_q, &line, portMAX_DELAY) != pdTRUE || !line) {
            continue;
        }
        at_urc_hold(true);
        at_rc_t rc = do_execute(line);
        /* The terminator is written INSIDE the hold window: releasing first
         * would let the URC task win the TX mutex and print a URC ahead of the
         * reply it interrupted. */
        switch (rc) {
        case AT_RC_OK:
            at_resp_ok();
            break;
        case AT_RC_ERROR:
            at_resp_error();
            break;
        case AT_RC_BUSY:
            at_resp_busy();
            break;
        case AT_RC_SILENT:
        default:
            break;
        }
        at_urc_hold(false);
        free(line);
        xSemaphoreGive(s_cmd_done);
    }
}

/* ------------------------------------------------------------ built-ins */

static at_rc_t cmd_echo(const at_args_t *a, bool on)
{
    (void)a;
    s_echo = on;
    return AT_RC_OK;
}

static at_rc_t cmd_ate0(const at_args_t *a)
{
    return cmd_echo(a, false);
}

static at_rc_t cmd_ate1(const at_args_t *a)
{
    return cmd_echo(a, true);
}

static at_rc_t cmd_help(const at_args_t *a)
{
    (void)a;
    for (size_t i = 0; i < s_cmd_count; i++) {
        at_resp_line("AT%s%s%s", s_table[i].name,
                     s_table[i].help ? " - " : "",
                     s_table[i].help ? s_table[i].help : "");
    }
    return AT_RC_OK;
}

static const at_cmd_t s_builtin[] = {
    { "E0",   cmd_ate0, "echo off" },
    { "E1",   cmd_ate1, "echo on" },
    { "+HELP", cmd_help, "list commands" },
};

/* --------------------------------------------------------- line assembly */

static size_t line_feed(const uint8_t *d, size_t n)
{
    if (s_echo) {
        at_out_write(d, n);
    }

    for (size_t i = 0; i < n; i++) {
        uint8_t c = d[i];

        if (c == '\r' || c == '\n') {
            if (s_line_overflow) {
                /* One ERROR for the oversized line, then resynchronise: a host
                 * that streams a 4 KB line must not silence the channel. */
                s_line_overflow = false;
                s_line_len = 0;
                at_resp_error();
                continue;
            }
            if (s_line_len == 0) {
                continue;
            }
            s_line[s_line_len] = '\0';
            s_line_len = 0;
            submit(s_line);
        } else if (c == 0x08 || c == 0x7F) {
            if (s_line_len) {
                s_line_len--;
            }
        } else if (s_line_len >= AT_LINE_MAX - 1) {
            s_line_overflow = true;
        } else {
            s_line[s_line_len++] = (char)c;
        }
    }
    return n;
}

/* ------------------------------------------------------- raw payload (CIPSEND) */

static void raw_release(void)
{
    free(s_raw_buf);
    s_raw_buf = NULL;
    s_raw_sink = NULL;
    s_raw_ctx = NULL;
    s_raw_want = 0;
    s_raw_got = 0;
}

static size_t raw_feed(const uint8_t *d, size_t n)
{
    s_raw_last_us = esp_timer_get_time();

    size_t need = s_raw_want - s_raw_got;
    size_t take = n < need ? n : need;
    memcpy(s_raw_buf + s_raw_got, d, take);
    s_raw_got += take;

    if (s_raw_got < s_raw_want) {
        return take;
    }

    /* Complete: hand the buffer to the sink and return to LINE first, so a
     * sink that triggers more output cannot race the state machine. */
    at_raw_sink_t sink = s_raw_sink;
    void *ctx = s_raw_ctx;
    uint8_t *buf = s_raw_buf;
    size_t want = s_raw_want;

    s_raw_buf = NULL;
    s_raw_sink = NULL;
    s_raw_ctx = NULL;
    s_raw_want = 0;
    s_raw_got = 0;
    s_state = ST_LINE;

    if (sink) {
        sink(buf, want, ctx);
    }
    free(buf);
    return take;
}

bool at_core_read_raw(size_t len, at_raw_sink_t sink, void *ctx)
{
    if (s_state != ST_LINE || len == 0 || len > RAW_MAX || !sink) {
        return false;
    }
    s_raw_buf = malloc(len);
    if (!s_raw_buf) {
        return false;
    }
    s_raw_want = len;
    s_raw_got = 0;
    s_raw_sink = sink;
    s_raw_ctx = ctx;
    s_raw_last_us = esp_timer_get_time();
    s_state = ST_RAW;
    return true;
}

/* ------------------------------------------------------------- transparent */

static void leave_transparent(bool ack)
{
    if (s_state != ST_TRANSPARENT) {
        return;
    }
    s_state = ST_LINE;
    s_esc_cnt = 0;
    if (s_bridge && s_bridge->leave) {
        s_bridge->leave();
    }
    ESP_LOGI(TAG, "transparent mode off");
    if (ack) {
        at_resp_ok();
    }
}

void at_core_enter_transparent(void)
{
    s_line_len = 0;
    s_esc_cnt = 0;
    s_state = ST_TRANSPARENT;
    if (s_bridge && s_bridge->enter) {
        s_bridge->enter();
    }
    ESP_LOGI(TAG, "transparent mode on");
}

void at_core_exit_transparent(void)
{
    leave_transparent(true);
}

void at_core_abort_transparent(void)
{
    leave_transparent(false);
}

bool at_core_in_transparent(void)
{
    return s_state == ST_TRANSPARENT;
}

static void trans_forward(const uint8_t *d, size_t n)
{
    if (!n || s_state != ST_TRANSPARENT) {
        return;
    }
    if (s_bridge && s_bridge->host_to_net) {
        if (!s_bridge->host_to_net(d, n)) {
            /* The link cannot take the bytes.  Leaving silently was the original
             * behaviour and it is wrong: the host keeps typing into a channel
             * that is no longer forwarding, and the first sign of trouble is an
             * AT command answered as data.  Say so, like normal mode does. */
            leave_transparent(false);
            at_out_write("\r\nSEND FAIL\r\n", sizeof("\r\nSEND FAIL\r\n") - 1);
        }
    }
}

static void flush_plus(uint8_t n)
{
    uint8_t buf[4];
    if (n > sizeof(buf)) {
        n = sizeof(buf);
    }
    memset(buf, '+', n);
    trans_forward(buf, n);
}

static void transparent_feed(const uint8_t *d, size_t n, int64_t gap_us)
{
    size_t i = 0;

    while (i < n && s_state == ST_TRANSPARENT) {
        if (s_esc_cnt == 0) {
            size_t j = i;
            while (j < n && d[j] != '+') {
                j++;
            }
            if (j > i) {
                trans_forward(d + i, j - i);
                i = j;
                continue;
            }
            /* d[i] == '+'.  The prefix guard requires that this byte arrived
             * after a pause, which only the first byte of a batch can -- a '+'
             * glued to the previous byte is ordinary payload. */
            bool armed = (i == 0) && (gap_us >= ESC_GUARD_US);
            if (!armed) {
                trans_forward(d + i, 1);
                i++;
                continue;
            }
            s_esc_cnt = 1;
            i++;
        } else if (d[i] == '+') {
            if (s_esc_cnt >= 3) {
                flush_plus((uint8_t)s_esc_cnt + 1);   /* 4th '+': not an escape */
                s_esc_cnt = 0;
                i++;
                continue;
            }
            s_esc_cnt++;
            i++;
        } else {
            flush_plus(s_esc_cnt);
            s_esc_cnt = 0;
            /* fall through: reprocess this byte now that the run is flushed */
        }
    }
}

/* -------------------------------------------------------------------- feed */

void at_core_feed(const uint8_t *data, size_t len)
{
    int64_t now = esp_timer_get_time();

    if (len == 0) {
        /* Idle tick.  Drives the two things that are defined by silence:
         * the trailing guard of the "+++" escape, and the CIPSEND abort. */
        if (s_state == ST_TRANSPARENT && s_esc_cnt == 3 &&
            (now - s_last_rx_us) >= ESC_GUARD_US) {
            at_core_exit_transparent();
        } else if (s_state == ST_RAW && (now - s_raw_last_us) > RAW_IDLE_ABORT_US) {
            ESP_LOGW(TAG, "CIPSEND aborted: %u of %u bytes",
                     (unsigned)s_raw_got, (unsigned)s_raw_want);
            raw_release();
            s_state = ST_LINE;
            at_resp_error();
        }
        return;
    }

    int64_t gap = (s_last_rx_us == 0) ? INT64_MAX : now - s_last_rx_us;
    s_last_rx_us = now;

    if (s_state == ST_TRANSPARENT) {
        transparent_feed(data, len, gap);
        return;
    }

    if (s_state == ST_RAW) {
        size_t used = raw_feed(data, len);
        if (used < len) {
            /* host sent more than promised; the surplus is AT traffic again */
            line_feed(data + used, len - used);
        }
        return;
    }

    line_feed(data, len);
}

/* ------------------------------------------------------------------- start */

void at_core_start(void)
{
    at_out_init();
    at_core_register(s_builtin, sizeof(s_builtin) / sizeof(s_builtin[0]));

    s_req_q = xQueueCreate(REQ_QUEUE_DEPTH, sizeof(char *));
    configASSERT(s_req_q);
    s_cmd_done = xSemaphoreCreateBinary();
    configASSERT(s_cmd_done);
    xTaskCreate(cmd_task, "at_cmd", CMD_TASK_STACK, NULL, CMD_TASK_PRIO, NULL);

    ESP_LOGI(TAG, "AT engine up, %u commands registered", (unsigned)s_cmd_count);
}
