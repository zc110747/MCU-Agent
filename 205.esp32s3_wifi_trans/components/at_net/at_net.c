/* TCP/UDP links and the CIP* command set.
 *
 * Locking
 * -------
 * One mutex guards the link table and every socket call.  The constraint that
 * shaped it: the RX task must never hold the lock while writing to the UART
 * (that call can block for most of a second behind a slow host), and the
 * command task must never hold it across a DNS lookup.  So the RX task takes
 * the lock only around recv/close, and releases it before emitting anything.
 *
 * Server model
 * ------------
 * AT+CIPSERVER requires AT+CIPMUX=1 and reserves link id 0, exactly as ESP AT
 * does: accepted clients are separate sockets that all report as id 0, and
 * AT+CIPSEND=0,... fans out to all of them.  A client link created with
 * AT+CIPSTART=0,... while the server is running is therefore refused, because
 * the host would have no way to tell the two apart.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include "at_core.h"
#include "at_net.h"
#include "at_wifi.h"
#include "cfg_store.h"
#include "host_port.h"

static const char *TAG = "at_net";

#define SLOT_COUNT        (AT_CIP_MAX_LINK + AT_CIP_MAX_CLIENT)
#define RX_TASK_STACK     4096
#define RX_TASK_PRIO      9
#define RX_CHUNK          1460
#define SOCK_SEND_TMO_MS  3000     /* one send() call */
#define CIP_SEND_TMO_MS   10000    /* a whole CIPSEND payload */
#define CONNECT_TMO_MS    10000
#define SELECT_TICK_MS    50

typedef struct {
    bool     used;
    uint8_t  id;
    int      fd;
    bool     udp;
    bool     server_client;
    char     ip[40];
    uint16_t port;
    int64_t  last_rx_us;
} link_t;

static link_t s_links[SLOT_COUNT];
static SemaphoreHandle_t s_lock;

static int      s_listen_fd = -1;
static uint8_t  s_mux;
static uint8_t  s_cipmode;
static uint8_t  s_dinfo;
static bool     s_server_on;
static uint16_t s_server_port;
static uint8_t  s_server_maxconn = AT_CIP_MAX_CLIENT;
static uint32_t s_cipsto_s;

/* ------------------------------------------------------------- table (locked) */

static link_t *slot_lookup_locked(uint8_t id)
{
    for (int i = 0; i < AT_CIP_MAX_LINK; i++) {
        if (s_links[i].used && !s_links[i].server_client && s_links[i].id == id) {
            return &s_links[i];
        }
    }
    return NULL;
}

static link_t *slot_find_fd_locked(int fd)
{
    for (int i = 0; i < SLOT_COUNT; i++) {
        if (s_links[i].used && s_links[i].fd == fd) {
            return &s_links[i];
        }
    }
    return NULL;
}

static link_t *slot_alloc_locked(uint8_t id, bool server_client)
{
    for (int i = 0; i < SLOT_COUNT; i++) {
        if (!s_links[i].used) {
            memset(&s_links[i], 0, sizeof(link_t));
            s_links[i].used = true;
            s_links[i].id = id;
            s_links[i].server_client = server_client;
            s_links[i].fd = -1;
            return &s_links[i];
        }
    }
    return NULL;
}

static int count_locked(bool server_clients)
{
    int n = 0;
    for (int i = 0; i < SLOT_COUNT; i++) {
        if (s_links[i].used && s_links[i].server_client == server_clients) {
            n++;
        }
    }
    return n;
}

/* ---------------------------------------------------------------- sockets */

static int sock_send_all(int fd, const uint8_t *d, size_t n, uint32_t timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    size_t off = 0;

    while (off < n) {
        int s = send(fd, d + off, n - off, 0);
        if (s > 0) {
            off += (size_t)s;
            continue;
        }
        if (s < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            /* SO_SNDTIMEO already blocked once; the deadline is what stops the
             * loop turning into an unbounded wait when the peer never reads. */
            if (esp_timer_get_time() > deadline) {
                return -1;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        return -1;
    }
    return (int)off;
}

static int connect_timeout(int fd, const struct sockaddr_in *sa, uint32_t timeout_ms)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        flags = 0;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return connect(fd, (const struct sockaddr *)sa, sizeof(*sa));
    }

    int r = connect(fd, (const struct sockaddr *)sa, sizeof(*sa));
    if (r < 0 && errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv = {
            .tv_sec = timeout_ms / 1000,
            .tv_usec = (timeout_ms % 1000) * 1000,
        };
        r = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (r > 0) {
            int err = 0;
            socklen_t elen = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0 || err != 0) {
                r = -1;
            } else {
                r = 0;
            }
        } else {
            r = -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    return r;
}

static bool resolve_host(const char *host, struct sockaddr_in *out)
{
    memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;

    if (inet_aton(host, &out->sin_addr) != 0) {
        return true;
    }

    struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
    };
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        return false;
    }
    out->sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    freeaddrinfo(res);
    return true;
}

/* Returns the number of bytes accepted on every target (i.e. len) or -1.
 * The caller compares against len, so "0" would be read as "nothing sent" --
 * which is exactly the bug the fan-out branch had: it reported success as 0
 * and every CIPSEND to the server answered SEND FAIL despite the data arriving. */
static int net_send(uint8_t id, const uint8_t *d, size_t n, uint32_t timeout_ms)
{
    int rc = -1;

    xSemaphoreTake(s_lock, portMAX_DELAY);

    if (s_server_on && id == 0) {
        bool any = false;
        bool all_ok = true;
        for (int i = 0; i < SLOT_COUNT; i++) {
            link_t *l = &s_links[i];
            if (!l->used || !l->server_client) {
                continue;
            }
            any = true;
            if (sock_send_all(l->fd, d, n, timeout_ms) != (int)n) {
                all_ok = false;
            }
        }
        if (any && all_ok) {
            rc = (int)n;
        }
    } else {
        link_t *l = slot_lookup_locked(id);
        if (l && sock_send_all(l->fd, d, n, timeout_ms) == (int)n) {
            rc = (int)n;
        }
    }

    xSemaphoreGive(s_lock);
    return rc;
}

/* Closes by fd, then reports outside the lock.  Safe to call for an fd that has
 * already gone: it just does nothing. */
static void close_slot(int fd, bool notify)
{
    uint8_t id = 0;
    bool existed = false;

    if (fd < 0) {
        return;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    link_t *l = slot_find_fd_locked(fd);
    if (l) {
        id = l->id;
        existed = true;
        close(l->fd);
        l->used = false;
        l->fd = -1;
    }
    xSemaphoreGive(s_lock);

    if (!existed) {
        return;
    }

    /* A dead link changes the parser's world: transparent mode has nowhere to
     * send, so leave it before telling the host the link is gone. */
    if (at_core_in_transparent()) {
        at_core_abort_transparent();
    }
    if (notify) {
        if (s_mux) {
            at_urc("%u,CLOSED", (unsigned)id);
        } else {
            at_urc("CLOSED");
        }
    }
    ESP_LOGI(TAG, "link %u closed", (unsigned)id);
}

/* ------------------------------------------------------------- receive path */

static void handle_readable(int fd)
{
    static uint8_t buf[RX_CHUNK];
    char hdr[96];
    int hdrlen;
    int n;

    xSemaphoreTake(s_lock, portMAX_DELAY);

    link_t *l = slot_find_fd_locked(fd);
    if (!l) {
        xSemaphoreGive(s_lock);
        return;
    }

    struct sockaddr_in from;
    socklen_t fromlen = sizeof(from);
    memset(&from, 0, sizeof(from));

    if (l->udp) {
        n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
    } else {
        n = recv(fd, buf, sizeof(buf), 0);
    }

    if (n <= 0) {
        int e = errno;
        xSemaphoreGive(s_lock);
        if (n == 0) {
            close_slot(fd, true);          /* orderly shutdown by the peer */
        } else if (e != EAGAIN && e != EWOULDBLOCK && e != EINTR) {
            close_slot(fd, true);
        }
        return;
    }

    l->last_rx_us = esp_timer_get_time();

    /* A UDP peer can change identity between datagrams; keep the reported one
     * current so +IPD with CIPDINFO=1 does not lie. */
    if (l->udp && from.sin_family == AF_INET) {
        inet_ntoa_r(from.sin_addr, l->ip, sizeof(l->ip));
        l->port = ntohs(from.sin_port);
    }

    uint8_t id = l->id;
    uint16_t port = l->port;
    char peer[40];
    snprintf(peer, sizeof(peer), "%s", l->ip);
    bool dinfo = s_dinfo;
    bool transparent = at_core_in_transparent();

    xSemaphoreGive(s_lock);

    if (transparent) {
        /* Transparent mode forwards bytes, not frames: a +IPD header here would
         * corrupt the stream the host is decoding. */
        host_uart_write(buf, (size_t)n);
        return;
    }

    if (s_mux) {
        hdrlen = dinfo ? snprintf(hdr, sizeof(hdr), "+IPD,%u,%d,%s,%u:", (unsigned)id, n, peer,
                                  (unsigned)port)
                       : snprintf(hdr, sizeof(hdr), "+IPD,%u,%d:", (unsigned)id, n);
    } else {
        hdrlen = dinfo ? snprintf(hdr, sizeof(hdr), "+IPD,%d,%s,%u:", n, peer, (unsigned)port)
                       : snprintf(hdr, sizeof(hdr), "+IPD,%d:", n);
    }
    if (hdrlen > 0) {
        at_urc_write2(hdr, (size_t)hdrlen, buf, (size_t)n);
    }
}

static void accept_client(void)
{
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);

    int fd = accept(s_listen_fd, (struct sockaddr *)&peer, &plen);
    if (fd < 0) {
        return;
    }

    int tmo = SOCK_SEND_TMO_MS;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tmo, sizeof(tmo));

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (count_locked(true) >= s_server_maxconn) {
        xSemaphoreGive(s_lock);
        close(fd);
        ESP_LOGW(TAG, "server: connection refused, %u clients already", (unsigned)s_server_maxconn);
        return;
    }
    link_t *l = slot_alloc_locked(0, true);
    if (!l) {
        xSemaphoreGive(s_lock);
        close(fd);
        return;
    }
    l->fd = fd;
    l->udp = false;
    l->port = ntohs(peer.sin_port);
    inet_ntoa_r(peer.sin_addr, l->ip, sizeof(l->ip));
    l->last_rx_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);

    ESP_LOGI(TAG, "server: client %s:%u accepted", l->ip, (unsigned)l->port);
    /* No URC here on purpose: ESP AT stays quiet on accept too, and the host
     * learns the peer from the first +IPD (or from CWLIF for the soft-AP). */
}

static void rx_task(void *arg)
{
    (void)arg;

    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = -1;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        int listen_fd = s_listen_fd;
        if (listen_fd >= 0) {
            FD_SET(listen_fd, &rfds);
            maxfd = listen_fd;
        }
        int watch[SLOT_COUNT];
        int nwatch = 0;
        for (int i = 0; i < SLOT_COUNT; i++) {
            if (s_links[i].used && s_links[i].fd >= 0) {
                watch[nwatch++] = s_links[i].fd;
                FD_SET(s_links[i].fd, &rfds);
                if (s_links[i].fd > maxfd) {
                    maxfd = s_links[i].fd;
                }
            }
        }
        xSemaphoreGive(s_lock);

        struct timeval tv = {
            .tv_sec = 0,
            .tv_usec = SELECT_TICK_MS * 1000,
        };
        int ready = select(maxfd + 1, &rfds, NULL, NULL, &tv);

        if (ready > 0) {
            if (listen_fd >= 0 && FD_ISSET(listen_fd, &rfds)) {
                accept_client();
            }
            for (int i = 0; i < nwatch; i++) {
                if (FD_ISSET(watch[i], &rfds)) {
                    handle_readable(watch[i]);
                }
            }
            continue;
        }

        /* Idle tick: enforce AT+CIPSTO.  A link that has received nothing for
         * the configured time is dropped, which is what stops a half-open TCP
         * connection from holding an id until the host notices. */
        if (s_cipsto_s) {
            int64_t now = esp_timer_get_time();
            int stale[SLOT_COUNT];
            int nstale = 0;

            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (int i = 0; i < SLOT_COUNT; i++) {
                if (s_links[i].used && s_links[i].fd >= 0 &&
                    (now - s_links[i].last_rx_us) > (int64_t)s_cipsto_s * 1000000) {
                    stale[nstale++] = s_links[i].fd;
                }
            }
            xSemaphoreGive(s_lock);

            for (int i = 0; i < nstale; i++) {
                ESP_LOGW(TAG, "link idle for %us, closing", (unsigned)s_cipsto_s);
                close_slot(stale[i], true);
            }
        }
    }
}

/* ---------------------------------------------------------- transparent bridge */

static bool bridge_host_to_net(const uint8_t *d, size_t n)
{
    if (n == 0) {
        return true;
    }
    return net_send(0, d, n, SOCK_SEND_TMO_MS) == (int)n;
}

static const at_bridge_t s_bridge = {
    .host_to_net = bridge_host_to_net,
    .enter = NULL,
    .leave = NULL,
};

/* -------------------------------------------------------------- CIPSEND sink */

static bool cipsend_sink(const uint8_t *data, size_t len, void *ctx)
{
    uint8_t id = (uint8_t)(uintptr_t)ctx;
    int sent = net_send(id, data, len, CIP_SEND_TMO_MS);

    if (sent == (int)len) {
        at_out_write("\r\nSEND OK\r\n", sizeof("\r\nSEND OK\r\n") - 1);
    } else {
        at_out_write("\r\nSEND FAIL\r\n", sizeof("\r\nSEND FAIL\r\n") - 1);
        ESP_LOGW(TAG, "send failed on link %u (%d of %u bytes)", (unsigned)id, sent,
                 (unsigned)len);
    }
    return true;
}

/* ---------------------------------------------------------------- commands */

static bool proto_from_str(const char *s, bool *udp)
{
    if (strcasecmp(s, "TCP") == 0) {
        *udp = false;
        return true;
    }
    if (strcasecmp(s, "UDP") == 0) {
        *udp = true;
        return true;
    }
    return false;
}

static at_rc_t cmd_cipmux(const at_args_t *a)
{
    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CIPMUX:%u", (unsigned)s_mux);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPMUX=<0|1>");
        return AT_RC_OK;
    }
    uint32_t v;
    if (a->fmt != AT_FMT_SET || !at_arg_u32(a, 0, &v) || v > 1 || a->argc != 1) {
        return AT_RC_ERROR;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool busy = (count_locked(false) > 0) || (count_locked(true) > 0);
    xSemaphoreGive(s_lock);
    if (busy) {
        /* Changing the multiplexing model with sockets open would relocate every
         * live link's id underneath the host. */
        return AT_RC_ERROR;
    }

    s_mux = (uint8_t)v;
    cfg_get()->mux = (uint8_t)v;
    cfg_save();
    return AT_RC_OK;
}

static at_rc_t cmd_cipmode(const at_args_t *a)
{
    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CIPMODE:%u", (unsigned)s_cipmode);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPMODE=<0|1>");
        return AT_RC_OK;
    }
    uint32_t v;
    if (a->fmt != AT_FMT_SET || !at_arg_u32(a, 0, &v) || v > 1 || a->argc != 1) {
        return AT_RC_ERROR;
    }
    if (v == 1 && s_mux) {
        /* Transparent mode needs a single unambiguous link. */
        return AT_RC_ERROR;
    }
    s_cipmode = (uint8_t)v;
    return AT_RC_OK;
}

static at_rc_t cmd_cipsto(const at_args_t *a)
{
    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CIPSTO:%u", (unsigned)s_cipsto_s);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPSTO=<0-7200>");
        return AT_RC_OK;
    }
    uint32_t v;
    if (a->fmt != AT_FMT_SET || !at_arg_u32(a, 0, &v) || v > 7200 || a->argc != 1) {
        return AT_RC_ERROR;
    }
    s_cipsto_s = v;
    return AT_RC_OK;
}

static at_rc_t cmd_cipdinfo(const at_args_t *a)
{
    if (a->fmt == AT_FMT_QUERY) {
        at_resp_line("+CIPDINFO:%u", (unsigned)s_dinfo);
        return AT_RC_OK;
    }
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPDINFO=<0|1>");
        return AT_RC_OK;
    }
    uint32_t v;
    if (a->fmt != AT_FMT_SET || !at_arg_u32(a, 0, &v) || v > 1 || a->argc != 1) {
        return AT_RC_ERROR;
    }
    s_dinfo = (uint8_t)v;
    return AT_RC_OK;
}

static at_rc_t cmd_cipstart(const at_args_t *a)
{
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPSTART=<type>,<host>,<port> | +CIPSTART=<id>,<type>,<host>,<port>");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET) {
        return AT_RC_ERROR;
    }

    int base = s_mux ? 1 : 0;
    if (a->argc < base + 3) {
        return AT_RC_ERROR;
    }

    uint32_t id = 0;
    if (s_mux && (!at_arg_u32(a, 0, &id) || id >= AT_CIP_MAX_LINK)) {
        return AT_RC_ERROR;
    }

    char type[8] = { 0 };
    char host[128] = { 0 };
    uint32_t port;
    if (!at_arg_str(a, base + 0, type, sizeof(type)) ||
        !at_arg_str(a, base + 1, host, sizeof(host)) ||
        !at_arg_u32(a, base + 2, &port) || port == 0 || port > 65535) {
        return AT_RC_ERROR;
    }

    bool udp;
    if (!proto_from_str(type, &udp)) {
        /* TLS/SSL would need mbedTLS plus per-link certificate state; refusing
         * beats accepting the command and then sending plaintext. */
        ESP_LOGW(TAG, "unsupported protocol '%s'", type);
        return AT_RC_ERROR;
    }

    if (s_server_on && id == 0) {
        return AT_RC_ERROR;   /* id 0 belongs to the server's clients */
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool busy = slot_lookup_locked((uint8_t)id) != NULL;
    xSemaphoreGive(s_lock);
    if (busy) {
        at_resp_line("ALREADY CONNECTED");
        return AT_RC_ERROR;
    }

    struct sockaddr_in sa;
    if (!resolve_host(host, &sa)) {
        at_resp_line("DNS Fail");
        return AT_RC_ERROR;
    }
    sa.sin_port = htons((uint16_t)port);

    int fd = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket: %s", strerror(errno));
        return AT_RC_ERROR;
    }
    int tmo = SOCK_SEND_TMO_MS;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tmo, sizeof(tmo));

    int r = udp ? connect(fd, (struct sockaddr *)&sa, sizeof(sa))
                : connect_timeout(fd, &sa, CONNECT_TMO_MS);
    if (r != 0) {
        ESP_LOGW(TAG, "connect %s:%u failed (%s)", host, (unsigned)port, strerror(errno));
        close(fd);
        at_resp_line("CONNECT FAIL");
        return AT_RC_ERROR;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    link_t *l = slot_alloc_locked((uint8_t)id, false);
    if (!l) {
        xSemaphoreGive(s_lock);
        close(fd);
        return AT_RC_ERROR;
    }
    l->fd = fd;
    l->udp = udp;
    l->port = (uint16_t)port;
    inet_ntoa_r(sa.sin_addr, l->ip, sizeof(l->ip));
    l->last_rx_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);

    if (s_mux) {
        at_resp_line("%u,CONNECT", (unsigned)id);
    } else {
        at_resp_line("CONNECT");
    }
    ESP_LOGI(TAG, "link %u up: %s %s:%u", (unsigned)id, udp ? "UDP" : "TCP", host, (unsigned)port);
    return AT_RC_OK;
}

static at_rc_t cmd_cipsend(const at_args_t *a)
{
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPSEND=<len> | +CIPSEND=<id>,<len> | +CIPSEND (transparent)");
        return AT_RC_OK;
    }

    if (a->fmt == AT_FMT_EXEC) {
        /* Transparent transmission entry. */
        if (s_mux || s_cipmode != 1) {
            return AT_RC_ERROR;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool have = slot_lookup_locked(0) != NULL;
        xSemaphoreGive(s_lock);
        if (!have) {
            return AT_RC_ERROR;
        }
        at_resp_ok();
        at_out_write("> ", 2);
        at_core_enter_transparent();
        return AT_RC_SILENT;
    }

    if (a->fmt != AT_FMT_SET) {
        return AT_RC_ERROR;
    }

    uint32_t id = 0;
    uint32_t len;
    if (s_mux) {
        if (a->argc != 2 || !at_arg_u32(a, 0, &id) || id >= AT_CIP_MAX_LINK ||
            !at_arg_u32(a, 1, &len)) {
            return AT_RC_ERROR;
        }
    } else if (a->argc != 1 || !at_arg_u32(a, 0, &len)) {
        return AT_RC_ERROR;
    }

    if (len == 0 || len > AT_CIP_SEND_MAX) {
        return AT_RC_ERROR;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool have = s_server_on && id == 0 ? (count_locked(true) > 0)
                                       : (slot_lookup_locked((uint8_t)id) != NULL);
    xSemaphoreGive(s_lock);
    if (!have) {
        return AT_RC_ERROR;
    }

    /* Arm the RAW capture BEFORE the prompt goes out: the host is allowed to
     * start typing (or the payload may already be in the UART FIFO) as soon as
     * it sees '>'. */
    if (!at_core_read_raw(len, cipsend_sink, (void *)(uintptr_t)id)) {
        return AT_RC_ERROR;
    }
    at_out_write("\r\n> ", 4);
    return AT_RC_SILENT;
}

static at_rc_t cmd_cipclose(const at_args_t *a)
{
    uint32_t id = 0;
    if (a->fmt == AT_FMT_SET) {
        if (!at_arg_u32(a, 0, &id) || id >= AT_CIP_MAX_LINK || a->argc != 1) {
            return AT_RC_ERROR;
        }
    } else if (a->fmt != AT_FMT_EXEC) {
        return AT_RC_ERROR;
    }

    int fds[SLOT_COUNT];
    int n = 0;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_server_on && id == 0) {
        for (int i = 0; i < SLOT_COUNT; i++) {
            if (s_links[i].used && s_links[i].server_client) {
                fds[n++] = s_links[i].fd;
            }
        }
    } else {
        link_t *l = slot_lookup_locked((uint8_t)id);
        if (l) {
            fds[n++] = l->fd;
        }
    }
    xSemaphoreGive(s_lock);

    if (n == 0) {
        return AT_RC_ERROR;
    }
    /* Explicit close: the host already knows, so no CLOSED URC. */
    for (int i = 0; i < n; i++) {
        close_slot(fds[i], false);
    }
    return AT_RC_OK;
}

static at_rc_t cmd_cipserver(const at_args_t *a)
{
    if (a->fmt == AT_FMT_TEST) {
        at_resp_line("+CIPSERVER=<0|1>[,<port>[,<max conn>]]");
        return AT_RC_OK;
    }
    if (a->fmt != AT_FMT_SET || a->argc < 1) {
        return AT_RC_ERROR;
    }

    uint32_t on;
    if (!at_arg_u32(a, 0, &on) || on > 1) {
        return AT_RC_ERROR;
    }

    if (on == 0) {
        int fds[SLOT_COUNT];
        int n = 0;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        int listen_fd = s_listen_fd;
        s_listen_fd = -1;
        s_server_on = false;
        for (int i = 0; i < SLOT_COUNT; i++) {
            if (s_links[i].used && s_links[i].server_client) {
                fds[n++] = s_links[i].fd;
            }
        }
        xSemaphoreGive(s_lock);

        if (listen_fd >= 0) {
            close(listen_fd);
        }
        for (int i = 0; i < n; i++) {
            close_slot(fds[i], false);
        }
        return AT_RC_OK;
    }

    if (!s_mux) {
        /* ESP AT requires CIPMUX=1 for the server; so do we, because that is
         * what makes link id 0 unambiguous. */
        return AT_RC_ERROR;
    }

    uint32_t port = 0;
    uint32_t maxconn = AT_CIP_MAX_CLIENT;
    if (!at_arg_u32(a, 1, &port) || port == 0 || port > 65535) {
        return AT_RC_ERROR;
    }
    if (a->argc >= 3 && (!at_arg_u32(a, 2, &maxconn) || maxconn == 0 ||
                         maxconn > AT_CIP_MAX_CLIENT)) {
        return AT_RC_ERROR;
    }

    /* Idempotent: a host that re-issues the same CIPSERVER (a retry after a
     * timeout, or a script that re-runs) must not get an ERROR just because the
     * port it asked for is the one already bound.  Re-binding would fail with
     * EADDRINUSE on lwIP and leave the module with no listener at all. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool already = s_server_on && s_listen_fd >= 0 && s_server_port == (uint16_t)port;
    if (already) {
        s_server_maxconn = (uint8_t)maxconn;
    }
    xSemaphoreGive(s_lock);
    if (already) {
        return AT_RC_OK;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return AT_RC_ERROR;
    }
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(fd, 4) != 0) {
        ESP_LOGW(TAG, "server bind/listen on %u failed: %s", (unsigned)port, strerror(errno));
        close(fd);
        return AT_RC_ERROR;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    int old = s_listen_fd;
    s_listen_fd = fd;
    s_server_on = true;
    s_server_port = (uint16_t)port;
    s_server_maxconn = (uint8_t)maxconn;
    xSemaphoreGive(s_lock);

    if (old >= 0) {
        close(old);
    }
    ESP_LOGI(TAG, "server listening on %u (max %u)", (unsigned)port, (unsigned)maxconn);
    return AT_RC_OK;
}

static at_rc_t cmd_cipstatus(const at_args_t *a)
{
    if (a->fmt != AT_FMT_EXEC) {
        return AT_RC_ERROR;
    }

    bool has_ip = at_wifi_sta_has_ip();

    xSemaphoreTake(s_lock, portMAX_DELAY);
    int links = count_locked(false) + count_locked(true);

    int status;
    if (s_server_on || links > 0) {
        status = 3;                    /* at least one link (or a listening server) */
    } else if (has_ip) {
        status = 2;                    /* has IP, no link */
    } else {
        status = 4;                    /* no IP */
    }
    at_resp_line("STATUS:%d", status);

    for (int i = 0; i < SLOT_COUNT; i++) {
        link_t *l = &s_links[i];
        if (!l->used || l->fd < 0) {
            continue;
        }
        at_resp_line("+CIPSTATUS:%u,\"%s\",\"%s\",%u,%u", (unsigned)l->id,
                     l->udp ? "UDP" : "TCP", l->ip, (unsigned)l->port,
                     l->server_client ? 1u : 0u);
    }
    xSemaphoreGive(s_lock);
    return AT_RC_OK;
}

/* -------------------------------------------------------------- public API */

int at_net_active_links(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = count_locked(false) + count_locked(true) + (s_server_on ? 1 : 0);
    xSemaphoreGive(s_lock);
    return n;
}

bool at_net_link_peer(uint8_t id, char *ip, size_t ip_len, uint16_t *port, bool *udp)
{
    bool found = false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    link_t *l = slot_lookup_locked(id);
    if (l) {
        found = true;
        if (ip && ip_len) {
            snprintf(ip, ip_len, "%s", l->ip);
        }
        if (port) {
            *port = l->port;
        }
        if (udp) {
            *udp = l->udp;
        }
    }
    xSemaphoreGive(s_lock);
    return found;
}

static const at_cmd_t s_cmds[] = {
    { "+CIPMUX",    cmd_cipmux,    "multi-link mode" },
    { "+CIPMODE",   cmd_cipmode,   "0 normal, 1 transparent" },
    { "+CIPSTART",  cmd_cipstart,  "open a TCP/UDP link" },
    { "+CIPSEND",   cmd_cipsend,   "send payload / enter transparent" },
    { "+CIPCLOSE",  cmd_cipclose,  "close a link" },
    { "+CIPSERVER", cmd_cipserver, "TCP server" },
    { "+CIPSTO",    cmd_cipsto,    "link idle timeout (s)" },
    { "+CIPDINFO",  cmd_cipdinfo,  "include peer address in +IPD" },
    { "+CIPSTATUS", cmd_cipstatus, "link status" },
};

void at_net_register(void)
{
    at_core_register(s_cmds, sizeof(s_cmds) / sizeof(s_cmds[0]));
}

esp_err_t at_net_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    s_mux = cfg_get()->mux ? 1 : 0;
    at_core_bind_bridge(&s_bridge);

    BaseType_t ok = xTaskCreate(rx_task, "net_rx", RX_TASK_STACK, NULL, RX_TASK_PRIO, NULL);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
