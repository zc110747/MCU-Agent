/**
 ******************************************************************************
 * @file    bsp_fault.c
 * @brief   Hardware fault capture, and the four fault vectors themselves.
 *
 * Why not bsp_log: after a fault the interrupt state is unknown (the fault may
 * have happened inside an ISR, or the stack may already be corrupt), so a ring
 * buffer drained by the TXE interrupt can never be trusted. This path polls
 * the UART status register byte by byte and touches only USART1.
 *
 * Why not HAL_UART_Transmit: it checks handle state and can branch into its
 * error handler, which is not something to call from an exception.
 ******************************************************************************
 */

#include "bsp_fault.h"

#include "stm32h7xx.h"

/* USART1 sits on APB2 = 100 MHz, 16x oversampling: 100e6 / 115200 = 868 */
#define FAULT_UART           USART1
#define FAULT_UART_BRR       0x364U

static void fault_uart_ensure(void)
{
    if ((FAULT_UART->CR1 & USART_CR1_UE) != 0U)
    {
        return;                     /* bsp_usart_init() already configured it */
    }

    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOAEN;
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    (void)RCC->APB2ENR;

    /* PA9 = AF7 (USART1_TX) */
    GPIOA->MODER = (GPIOA->MODER & ~(3U << 18)) | (2U << 18);
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~(0xFU << 4)) | (0x7U << 4);

    FAULT_UART->BRR = FAULT_UART_BRR;
    FAULT_UART->CR1 = USART_CR1_UE | USART_CR1_TE;
}

static void fault_putc(char c)
{
    while ((FAULT_UART->ISR & USART_ISR_TXE_TXFNF) == 0U)
    {
    }
    FAULT_UART->TDR = (uint8_t)c;
}

static void fault_puts(const char *s)
{
    while (*s != '\0')
    {
        fault_putc(*s);
        s++;
    }
}

static void fault_put_hex(uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    int shift;

    for (shift = 28; shift >= 0; shift -= 4)
    {
        fault_putc(digits[(v >> (uint32_t)shift) & 0x0FU]);
    }
}

static void fault_put_label(const char *label, uint32_t v)
{
    fault_puts(label);
    fault_put_hex(v);
    fault_puts("\r\n");
}

void bsp_fault_report(const char *tag)
{
    uint32_t *sp    = (uint32_t *)__get_MSP();
    uint32_t *frame = 0;
    uint32_t  i;

    /* Locate the hardware stacked frame: an eight-word window whose PC falls
     * in flash and whose xPSR has the Thumb bit set. Not relying on SP being
     * exactly at the frame start keeps this working when the compiler pushed
     * a few extra registers first. */
    for (i = 0U; i < 128U; i++)
    {
        uint32_t pc  = sp[i + 6U];
        uint32_t psr = sp[i + 7U];

        if (((psr & (1UL << 24)) != 0U) && (pc >= 0x08000000UL) && (pc < 0x08200000UL))
        {
            frame = &sp[i];
            break;
        }
    }

    fault_uart_ensure();

    fault_puts("\r\n==== FAULT: ");
    fault_puts(tag);
    fault_puts(" ====\r\n");

    fault_put_label(" CFSR  = 0x", SCB->CFSR);
    fault_put_label(" HFSR  = 0x", SCB->HFSR);
    fault_put_label(" MMFAR = 0x", SCB->MMFAR);
    fault_put_label(" BFAR  = 0x", SCB->BFAR);
    fault_put_label(" IPSR  = 0x", __get_IPSR() & 0x1FFU);
    fault_put_label(" MSP   = 0x", (uint32_t)sp);

    if (frame != 0)
    {
        fault_put_label(" R0    = 0x", frame[0]);
        fault_put_label(" R1    = 0x", frame[1]);
        fault_put_label(" R2    = 0x", frame[2]);
        fault_put_label(" R3    = 0x", frame[3]);
        fault_put_label(" R12   = 0x", frame[4]);
        fault_put_label(" LR    = 0x", frame[5]);
        fault_put_label(" PC    = 0x", frame[6]);
        fault_put_label(" xPSR  = 0x", frame[7]);
    }
    else
    {
        fault_puts(" (no exception frame found)\r\n");
    }

    fault_puts("==== END FAULT ====\r\n");

    /* Wait until the last byte has left the shifter, otherwise a reset right
     * after the dump truncates the report. */
    while ((FAULT_UART->ISR & USART_ISR_TC) == 0U)
    {
    }
}

/* ------------------------------------------------------------------------ */
/* Exception vectors                                                         */
/* ------------------------------------------------------------------------ */
void NMI_Handler(void)
{
    bsp_fault_report("NMI");
    while (1)
    {
    }
}

void HardFault_Handler(void)
{
    bsp_fault_report("HARDFAULT");
    __disable_irq();
    while (1)
    {
    }
}

void MemManage_Handler(void)
{
    bsp_fault_report("MEMMANAGE");
    __disable_irq();
    while (1)
    {
    }
}

void BusFault_Handler(void)
{
    bsp_fault_report("BUSFAULT");
    __disable_irq();
    while (1)
    {
    }
}

void UsageFault_Handler(void)
{
    bsp_fault_report("USAGEFAULT");
    __disable_irq();
    while (1)
    {
    }
}
