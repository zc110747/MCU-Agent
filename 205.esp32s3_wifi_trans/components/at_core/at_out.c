/* AT output path: atomic frames, and the URC task that owns them.
 *
 * The problem this solves
 * ---------------------
 * Four different contexts produce output on the AT channel:
 *   - the command task (OK / ERROR / query results)
 *   - the WiFi event handler (WIFI CONNECTED, +STA_CONNECTED, ...)
 *   - the socket RX task (+IPD,<id>,<len>:<payload>)
 *   - the transparent-mode escape handler
 *
 * The host parses this stream line by line and, for +IPD, byte-counts the
 * payload.  A URC landing in the middle of a +IPD payload does not merely look
 * ugly -- it desynchronises the host's parser for good, because the byte count
 * no longer matches.  So: every reply is written as one frame under one lock,
 * and a URC never starts while a command is executing.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "at_core.h"
#include "at_internal.h"

static const char *TAG = "at_out";

#define URC_QUEUE_DEPTH 24
#define URC_TASK_STACK  4096
#define URC_TASK_PRIO   10
#define URC_HDR_MAX     256

typedef struct {
    uint8_t *a;
    size_t   alen;
    uint8_t *b;
    size_t   blen;
} urc_item_t;

static at_tx_fn_t s_tx;
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_urc_q;
static SemaphoreHandle_t s_hold_sem;
static volatile bool s_held;
static uint32_t s_dropped;

void at_core_bind_tx(at_tx_fn_t fn)
{
    s_tx = fn;
}

void at_urc_hold(bool hold)
{
    if (hold) {
        s_held = true;
        return;
    }
    s_held = false;
    if (s_hold_sem) {
        xSemaphoreGive(s_hold_sem);
    }
}

bool at_urc_is_held(void)
{
    return s_held;
}

void at_out_write(const void *data, size_t len)
{
    if (!s_tx || !len) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_tx(data, len);
    xSemaphoreGive(s_lock);
}

void at_out_write2(const void *a, size_t alen, const void *b, size_t blen)
{
    if (!s_tx) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (alen) {
        s_tx(a, alen);
    }
    if (blen) {
        s_tx(b, blen);
    }
    xSemaphoreGive(s_lock);
}

void at_out_printf(const char *fmt, ...)
{
    char buf[AT_LINE_MAX];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if ((size_t)n >= sizeof(buf)) {
        n = (int)sizeof(buf) - 1;   /* truncation is a bug at the call site */
    }
    at_out_write(buf, (size_t)n);
}

static void push_urc(const void *a, size_t alen, const void *b, size_t blen)
{
    urc_item_t item = { 0 };

    if (!s_urc_q) {
        return;
    }
    item.a = malloc(alen ? alen : 1);
    if (!item.a) {
        goto drop;
    }
    memcpy(item.a, a, alen);
    item.alen = alen;
    if (blen) {
        item.b = malloc(blen);
        if (!item.b) {
            free(item.a);
            goto drop;
        }
        memcpy(item.b, b, blen);
        item.blen = blen;
    }

    if (xQueueSend(s_urc_q, &item, 0) != pdTRUE) {
        free(item.a);
        free(item.b);
        goto drop;
    }
    return;

drop:
    /* Losing a URC is a real defect (the host's view of the link drifts), so
     * it is counted and reported rather than swallowed.  Dropping is still the
     * right failure: blocking the WiFi event task to wait for queue space would
     * deadlock the stack. */
    s_dropped++;
    if (s_dropped == 1 || (s_dropped % 100) == 0) {
        ESP_LOGW(TAG, "URC queue full, %u URC(s) dropped so far", (unsigned)s_dropped);
    }
}

void at_urc(const char *fmt, ...)
{
    char buf[URC_HDR_MAX];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    size_t len = (size_t)n;
    if (len > sizeof(buf) - 3) {
        len = sizeof(buf) - 3;
    }
    buf[len++] = '\r';
    buf[len++] = '\n';
    push_urc(buf, len, NULL, 0);
}

void at_urc_write2(const void *a, size_t alen, const void *b, size_t blen)
{
    push_urc(a, alen, b, blen);
}

/* Literal lengths are computed, never typed: getting one wrong truncates the
 * reply and the host then waits for a terminator that is already on the wire. */
#define WRITE_LITERAL(s) at_out_write((s), sizeof(s) - 1)

void at_resp_ok(void)
{
    WRITE_LITERAL("\r\nOK\r\n");
}

void at_resp_error(void)
{
    WRITE_LITERAL("\r\nERROR\r\n");
}

void at_resp_busy(void)
{
    WRITE_LITERAL("\r\nbusy p...\r\n");
}

void at_resp_line(const char *fmt, ...)
{
    char buf[URC_HDR_MAX];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    size_t len = (size_t)n;
    if (len > sizeof(buf) - 3) {
        len = sizeof(buf) - 3;
    }
    buf[len++] = '\r';
    buf[len++] = '\n';
    at_out_write(buf, len);
}

static void urc_task(void *arg)
{
    (void)arg;

    for (;;) {
        urc_item_t item;

        if (xQueueReceive(s_urc_q, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* Wait for the executing command to finish its reply.  The loop
         * re-checks the flag instead of trusting the semaphore count: a give
         * that arrives while nobody waits must not release a later URC early. */
        while (s_held) {
            xSemaphoreTake(s_hold_sem, pdMS_TO_TICKS(500));
        }
        at_out_write2(item.a, item.alen, item.b, item.blen);
        free(item.a);
        free(item.b);
    }
}

void at_out_init(void)
{
    if (s_lock) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    s_hold_sem = xSemaphoreCreateBinary();
    s_urc_q = xQueueCreate(URC_QUEUE_DEPTH, sizeof(urc_item_t));
    configASSERT(s_lock && s_hold_sem && s_urc_q);

    xTaskCreate(urc_task, "at_urc", URC_TASK_STACK, NULL, URC_TASK_PRIO, NULL);
}
