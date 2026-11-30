/* ---------------------------------------------------------------------------
* STM32H743ZIT6 + TinyUSB - USB CDC (virtual COM port) send/receive test
*
* Behaviour once the board enumerates as a serial port:
*   - every byte you type is echoed straight back, so a terminal behaves
*     the way you would expect;
*   - a complete line (terminated by CR or LF) is treated as a command -
*     type "help" for the list;
*   - an optional 1 Hz heartbeat line proves the device -> host direction
*     keeps working even when you are not typing.
*
* LED (PG7) doubles as a link indicator:
*   fast blink  (4 Hz)   - not enumerated
*   slow blink  (1 Hz)   - enumerated and running
*   very slow   (0.4 Hz) - bus suspended
* -------------------------------------------------------------------------*/

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "bsp.h"
#include "bsp_led.h"  /* user LED                       */
#include "bsp_log.h"  /* USART1 debug logging           */
#include "tusb.h"
#include "bsp_sdcard.h"   /* SDMMC1 / SD card block interface */
#include "bsp_sdcache.h"  /* 128 KB write-back block cache    */
#include "sd_app.h"   /* SD-card FatFs app: init + CDC file commands */

/* ------------------------------------------------------------------------ */
/* State                                                                     */
/* ------------------------------------------------------------------------ */
typedef enum {
    LINK_UNMOUNTED = 0,
    LINK_MOUNTED,
    LINK_SUSPENDED,
} LINK_STATE_T;

#define LINE_MAX 128

typedef struct
{
    volatile LINK_STATE_T link;
    uint32_t rx_bytes;
    uint32_t tx_bytes;
    uint32_t lines;
    bool     heartbeat;
    char     line[LINE_MAX];   /* command line buffer (C string: strcmp/strncmp) */
    uint16_t line_len;
} CDC_STATE_T;

static CDC_STATE_T g_cdc = {0};   /* explicit = {0}, no implicit zero-init */

/* ------------------------------------------------------------------------ */
/* Output helpers                                                            */
/* ------------------------------------------------------------------------ */

/* Write everything, pumping the stack while the TX FIFO drains. Bounded so a
* host that stops reading can never wedge the main loop. */
static void cdc_write_all(const void* buf, uint32_t len)
{
    const uint8_t* p = (const uint8_t*) buf;
    uint32_t sent = 0;
    const uint32_t deadline = board_millis() + 100;

    while (sent < len)
    {
        if (!tud_cdc_connected()) return;

        uint32_t n = tud_cdc_write(p + sent, len - sent);
        sent += n;
        tud_cdc_write_flush();

        if (sent < len)
        {
            tud_task();
            if ((int32_t)(board_millis() - deadline) >= 0) break;  /* give up */
        }
    }
    g_cdc.tx_bytes += sent;
}

static void cdc_puts(const char* s)
{
    cdc_write_all(s, (uint32_t) strlen(s));
}

static void cdc_printf(const char* fmt, ...)
{
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    int32_t n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
    {
        cdc_write_all(buf, (uint32_t) ((n < (int32_t) sizeof(buf)) ? n : (int32_t) sizeof(buf) - 1));
    }
}

/* Route printf()/puts() to the USB serial port as well (see syscalls.c). */
int _write(int fd, char* ptr, int len)
{
    (void) fd;
    if (len > 0) cdc_write_all(ptr, (uint32_t) len);
    return len;
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                  */
/* ------------------------------------------------------------------------ */
static void print_banner(void)
{
    cdc_puts("\r\n");
    cdc_puts("=============================================\r\n");
    cdc_puts(" STM32H743ZIT6 + TinyUSB  USB CDC test\r\n");
    cdc_printf(" SYSCLK %lu MHz   HCLK %lu MHz   USB %s\r\n",
    (unsigned long) (g_sysclk_hz / 1000000U),
    (unsigned long) (g_hclk_hz / 1000000U),
    (BOARD_TUD_RHPORT == 0) ? "OTG_FS PA11/PA12" : "OTG_HS PB14/PB15");
    cdc_puts(" Type 'help' for commands. Everything you\r\n"
    " type is echoed back as it arrives.\r\n");
    cdc_puts("=============================================\r\n> ");
}

static void cmd_help(void)
{
    cdc_puts("\r\n"
    "commands:\r\n"
    "  help          this text\r\n"
    "  stats         byte counters and uptime\r\n"
    "  clk           clock tree summary\r\n"
    "  hb            toggle the 1 Hz heartbeat line\r\n"
    "  led on|off    drive the user LED (PG7)\r\n"
    "  flood <n>     send n lines back to back (throughput test)\r\n"
    "  sd            SD card / filesystem status\r\n"
    "  scache        block-cache counters + detected volume layout\r\n"
    "  sdbench [MB]  raw SDIO read speed (cache and USB bypassed)\r\n"
    "  fatclean      clear the FAT32 dirty flag left by an unsafe unplug\r\n"
    "  sync          flush the write-back cache to the card now\r\n"
    "  ls            list files on the SD card\r\n"
    "  cat <file>    print a file from the SD card\r\n"
    "  remount       re-read the SD card filesystem (after host edits)\r\n"
    "  mtrace        dump the SD/USB event trace (ms since reset)\r\n"
    "  replug        soft USB detach + re-attach (D+ pull-up cycle)\r\n");
}

static void cmd_stats(void)
{
    uint32_t up = board_millis() / 1000U;
    cdc_printf("\r\nuptime %lus  rx %lu bytes  tx %lu bytes  lines %lu  heartbeat %s\r\n",
    (unsigned long) up,
    (unsigned long) g_cdc.rx_bytes,
    (unsigned long) g_cdc.tx_bytes,
    (unsigned long) g_cdc.lines,
    g_cdc.heartbeat ? "on" : "off");
}

static void cmd_clk(void)
{
    cdc_printf("\r\nSYSCLK   %lu Hz\r\n"
    "HCLK     %lu Hz\r\n"
    "PLL src  HSE 25 MHz crystal (passive)\r\n"
    "USB clk  HSI48 + CRS auto-trim from host SOF\r\n",
    (unsigned long) g_sysclk_hz,
    (unsigned long) g_hclk_hz);
}

static void cmd_flood(const char* arg)
{
    uint32_t n = (uint32_t) strtoul(arg, NULL, 10);
    if (n == 0)     n = 10;
    if (n > 10000)  n = 10000;

    uint32_t t0 = board_millis();
    for (uint32_t i = 1; i <= n; i++)
    {
        cdc_printf("line %lu/%lu  the quick brown fox jumps over the lazy dog\r\n",
        (unsigned long) i, (unsigned long) n);
        tud_task();
    }
    uint32_t dt = board_millis() - t0;
    cdc_printf("sent %lu lines in %lu ms\r\n", (unsigned long) n, (unsigned long) dt);
}

/* Electrically detach and re-attach the USB device: DWC2 soft disconnect
* drops the D+ pull-up, which is exactly what the host sees when the cable is
* pulled. Useful to reproduce plug-in timing (and to re-enumerate after the
* host got confused) without reaching for the cable. */
static void cmd_replug(void)
{
    cdc_puts("\r\nUSB soft replug: D+ off for 500 ms ...\r\n");
    tud_disconnect();
    board_delay_ms(500);
    tud_connect();
}

/* Dump the SD/USB event ring: what the host asked for, in what order, and
* how the card answered. Timestamps are milliseconds since reset. */
static void cmd_mtrace(void)
{
    char line[96];
    uint16_t cur = 0;

    cdc_puts("\r\nSD/USB trace (ms since reset):\r\n");
    while (sd_trace_next(line, (int) sizeof(line), &cur))
    {
        cdc_puts(line);
    }
    cdc_printf("last HAL SD error: 0x%08lX\r\n",
               (unsigned long) sdcard_last_error());
}

static void handle_line(char* line)
{
    g_cdc.lines++;

    /* trim leading spaces */
    while (*line == ' ') line++;

    if (*line == '\0')
    {
        /* bare Enter - just reprint the prompt */
    }
    else if (strcmp(line, "help") == 0)
    {
        cmd_help();
    }
    else if (strcmp(line, "stats") == 0)
    {
        cmd_stats();
    }
    else if (strcmp(line, "clk") == 0)
    {
        cmd_clk();
    }
    else if (strcmp(line, "hb") == 0)
    {
        g_cdc.heartbeat = !g_cdc.heartbeat;
        cdc_printf("\r\nheartbeat %s\r\n", g_cdc.heartbeat ? "on" : "off");
    }
    else if (strcmp(line, "led on") == 0)
    {
        bsp_led_write(true);
        cdc_puts("\r\nled on\r\n");
    }
    else if (strcmp(line, "led off") == 0)
    {
        bsp_led_write(false);
        cdc_puts("\r\nled off\r\n");
    }
    else if (strncmp(line, "flood", 5) == 0)
    {
        cmd_flood(line + 5);
    }
    else if (strcmp(line, "sd") == 0)
    {
        cmd_sd();
    }
    else if (strcmp(line, "scache") == 0)
    {
        cmd_scache();
    }
    else if (strncmp(line, "sdbench", 7) == 0)
    {
        cmd_sdbench(line + 7);
    }
    else if (strcmp(line, "fatclean") == 0)
    {
        cmd_fatclean();
    }
    else if (strcmp(line, "sync") == 0)
    {
        cmd_sync();
    }
    else if (strcmp(line, "ls") == 0)
    {
        cmd_ls();
    }
    else if (strncmp(line, "cat ", 4) == 0)
    {
        cmd_cat(line + 4);
    }
    else if (strcmp(line, "remount") == 0)
    {
        cmd_remount();
    }
    else if (strcmp(line, "mtrace") == 0)
    {
        cmd_mtrace();
    }
    else if (strcmp(line, "replug") == 0)
    {
        cmd_replug();
    }
    else
    {
        cdc_printf("\r\nunknown command: '%s'  (try 'help')\r\n", line);
    }

    cdc_puts("> ");
}

/* ------------------------------------------------------------------------ */
/* Tasks                                                                     */
/* ------------------------------------------------------------------------ */
static void cdc_task(void)
{
    uint8_t  in[128];
    uint8_t  echo[sizeof(in) * 3];   /* worst case: backspace -> "\b \b" */
    uint32_t echo_len = 0;

    if (!tud_cdc_available()) return;

    uint32_t const count = tud_cdc_read(in, sizeof(in));
    g_cdc.rx_bytes += count;

    /* Echo is batched per read chunk instead of per byte: with a 32 KB TX
     * FIFO one write covers the whole chunk, and each 64-byte endpoint packet
     * carries real payload instead of a single character. */
    for (uint32_t i = 0; i < count; i++)
    {
        uint8_t const c = in[i];

        if (c == '\r' || c == '\n')
        {
            echo[echo_len++] = '\r';
            echo[echo_len++] = '\n';
            if (echo_len != 0u) cdc_write_all(echo, echo_len);   /* keep order */
            echo_len = 0;

            g_cdc.line[g_cdc.line_len] = '\0';
            g_cdc.line_len = 0;
            handle_line(g_cdc.line);
        }
        else if (c == '\b' || c == 0x7F)
        {
            if (g_cdc.line_len > 0)
            {
                g_cdc.line_len--;
                echo[echo_len++] = '\b';
                echo[echo_len++] = ' ';
                echo[echo_len++] = '\b';
            }
        }
        else
        {
            if (g_cdc.line_len < LINE_MAX - 1)
            {
                g_cdc.line[g_cdc.line_len++] = c;
            }
            echo[echo_len++] = c;                     /* echo as it arrives */
        }
    }
    if (echo_len != 0u) cdc_write_all(echo, echo_len);
}

static void heartbeat_task(void)
{
    static uint32_t next = 0;
    if (!g_cdc.heartbeat || g_cdc.link != LINK_MOUNTED || !tud_cdc_connected()) return;
    if ((int32_t)(board_millis() - next) < 0) return;
    next = board_millis() + 1000;

    cdc_printf("\r\n[hb] up=%lus rx=%lu tx=%lu\r\n> ",
    (unsigned long) (board_millis() / 1000U),
    (unsigned long) g_cdc.rx_bytes,
    (unsigned long) g_cdc.tx_bytes);
}

static void led_task(void)
{
    static uint32_t next = 0;
    uint32_t period;

    switch (g_cdc.link)
    {
        case LINK_MOUNTED:   period = 500;  break;   /* 1 Hz    */
        case LINK_SUSPENDED: period = 1250; break;   /* 0.4 Hz  */
        default:             period = 125;  break;   /* 4 Hz    */
    }

    if ((int32_t)(board_millis() - next) < 0) return;
    next = board_millis() + period;
    bsp_led_toggle();
}

/* ------------------------------------------------------------------------ */
int main(void)
{
    bsp_init();
    sd_trace_add(SD_TR_BOOT, 0, 0, 0);
    bsp_log_init();         /* USART1 @ 115200 8N1 debug logging */

    PRINT_LOG(LOG_INFO, "System Init OK\r\n");
    PRINT_LOG(LOG_INFO, "STM32H743ZIT6  SYSCLK %lu MHz  HCLK %lu MHz\r\n",
    (unsigned long) (g_sysclk_hz / 1000000U),
    (unsigned long) (g_hclk_hz   / 1000000U));

    sdcard_init();          /* bring up SDMMC1 and the SD card */

    /* Boot sequence matters: identify the card, spin up the 128 KB write-back
     * window, then prewarm it with the system area + FATs *before* the USB
     * stack exists. By the time the host asks for the MBR/BPB/FAT during its
     * mount, those sectors are already in RAM. */
    sdcache_init();
    int32_t const pw = sdcache_prewarm();
    SDCACHE_STATS_T cs;
    sdcache_stats(&cs);
    PRINT_LOG(LOG_INFO, "SD cache: %lu/%lu sectors prewarmed (status %ld)\r\n",
              (unsigned long) cs.prewarm_secs, (unsigned long) cs.sectors, (long) pw);

    fatfs_init();           /* mount (or format+seed) the FAT volume */

    /* VBUS sensing off: the device assumes bus power is always present, which
    * is what you want when VBUS is not routed to the MCU. Must be set before
    * tud_init(). */
    tud_configure_dwc2_t dwc2_cfg = CFG_TUD_CONFIGURE_DWC2_DEFAULT;
    dwc2_cfg.vbus_sensing = false;
    tud_configure(BOARD_TUD_RHPORT, TUD_CFGID_DWC2, &dwc2_cfg);

    const tusb_rhport_init_t rh_init = {
        .role  = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL,
    };
    tusb_init(BOARD_TUD_RHPORT, &rh_init);
    sd_trace_add(SD_TR_TUSB, 0, 0, 0);

    while (1)
    {
        tud_task();        /* TinyUSB device stack - must be called often */
        cdc_task();
        heartbeat_task();
        led_task();
    }
}

/* ------------------------------------------------------------------------ */
/* TinyUSB device callbacks                                                  */
/* ------------------------------------------------------------------------ */
void tud_mount_cb(void)
{
    g_cdc.link = LINK_MOUNTED;
    msc_trace_arm();             /* so a trace read now shows this mount */
    sd_trace_add(SD_TR_MOUNT, 0, 0, 0);
    /* Also on the debug UART: gives the PC-side watcher a wall-clock anchor
     * for the ms-since-reset timeline of the trace ring. */
    PRINT_LOG(LOG_INFO, "[%lu ms] USB configured\r\n", (unsigned long) board_millis());
}
void tud_umount_cb(void)
{
    g_cdc.link = LINK_UNMOUNTED;
    sd_trace_add(SD_TR_UMOUNT, 0, 0, 0);
    PRINT_LOG(LOG_INFO, "[%lu ms] USB released\r\n", (unsigned long) board_millis());
    /* The host is gone: nothing may stay in the write-back window. */
    (void) sdcache_flush();
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void) remote_wakeup_en;
    g_cdc.link = LINK_SUSPENDED;
    (void) sdcache_flush();
}

void tud_resume_cb(void)
{
    g_cdc.link = LINK_MOUNTED;
}

/* Fired when the host opens or closes the port (DTR assert/deassert). */
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    (void) itf;
    (void) rts;
    if (dtr)
    {
        /* Small settle delay: some terminals drop the first bytes right after
        * they assert DTR. */
        board_delay_ms(10);
        g_cdc.line_len = 0;
        print_banner();
    }
}
