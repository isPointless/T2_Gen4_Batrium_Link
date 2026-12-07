/*
 * spican.c -- the T-2Can's SPI CAN controller (connector CAN A). See spican.h.
 *
 * Two board revisions exist:
 *   T-2Can      MCP2515,   16 MHz crystal, RST on GPIO9
 *   T-2Can FD   MCP2518FD (MCP251xFD family), 40 MHz crystal, GPIO9/GPIO3 = its INT0/INT1
 * Both share CS 10, SCK 12, MOSI 11, MISO 13 and INT on GPIO8. The chip is detected at
 * start: an MCP251xFD answers a READ of C1CON with its reset value (configuration mode).
 *
 * MCP2515: register map and instructions from the Microchip MCP2515 datasheet; bit
 * timings (16 MHz) as in the arduino-mcp2515 library LilyGO ships.
 * MCP251xFD: register map from the MCP2517FD/MCP2518FD datasheets. Classic CAN 2.0 only,
 * one receive FIFO (FIFO1, 32 x 8-byte messages), one filter that accepts everything,
 * and the transmit queue (TXQ, 4 messages, 3 attempts each). MCP2515: transmit buffer 0,
 * one-shot mode.
 */
#include "spican.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "spican";

#define PIN_CS   10
#define PIN_SCK  12
#define PIN_MOSI 11
#define PIN_MISO 13
#define PIN_RST  9           /* MCP2515 board only (on the FD board: the chip's INT0) */
#define PIN_INT  SPICAN_INT_GPIO

static spi_device_handle_t s_dev;
static SemaphoreHandle_t   s_irq;
static SemaphoreHandle_t   s_spi_lock;      /* the battery task and the console both use the chip */
static volatile uint32_t   s_overflows, s_sent;
static bool                s_spi_ok;
static spican_chip_t       s_chip = SPICAN_NONE;

/* ------------------------------------------------------------------ common */

static void IRAM_ATTR int_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_irq, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void xfer(const uint8_t *tx, uint8_t *rx, size_t n)
{
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = n * 8;
    t.tx_buffer = tx;
    t.rx_buffer = rx;
    xSemaphoreTake(s_spi_lock, portMAX_DELAY);
    (void)spi_device_polling_transmit(s_dev, &t);
    xSemaphoreGive(s_spi_lock);
}

static esp_err_t spi_init(void)
{
    if (s_spi_ok) return ESP_OK;
    s_spi_lock = xSemaphoreCreateMutex();
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI, .miso_io_num = PIN_MISO, .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 32,
    };
    esp_err_t e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED);
    if (e != ESP_OK) return e;
    /* 8 MHz: below both chips' limits (MCP2515 10 MHz, MCP251xFD 0.85 x SYSCLK / 2) */
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 8 * 1000 * 1000, .mode = 0, .spics_io_num = PIN_CS, .queue_size = 2,
    };
    e = spi_bus_add_device(SPI2_HOST, &dev, &s_dev);
    if (e != ESP_OK) return e;
    s_irq = xSemaphoreCreateBinary();
    gpio_config_t in = { .pin_bit_mask = 1ULL << PIN_INT, .mode = GPIO_MODE_INPUT,
                         .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_NEGEDGE };
    gpio_config(&in);
    gpio_install_isr_service(0);                     /* may already be installed: fine */
    gpio_isr_handler_add(PIN_INT, int_isr, NULL);
    s_spi_ok = true;
    return ESP_OK;
}

/* Wait for the INT line (active low) or the timeout. true: maybe something to read. */
static bool wait_int(uint32_t timeout_ms)
{
    if (gpio_get_level(PIN_INT) == 0) return true;
    if (xSemaphoreTake(s_irq, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) return true;
    return gpio_get_level(PIN_INT) == 0;            /* a missed edge */
}

/* ============================================================== MCP2515 */

#define I_RESET   0xC0
#define I_READ    0x03
#define I_WRITE   0x02
#define I_BITMOD  0x05
#define I_READRX0 0x90
#define I_READRX1 0x94
#define R_CANSTAT  0x0E
#define R_CANCTRL  0x0F
#define R_REC      0x1D
#define R_CNF3     0x28
#define R_CNF2     0x29
#define R_CNF1     0x2A
#define R_CANINTE  0x2B
#define R_CANINTF  0x2C
#define R_EFLG     0x2D
#define R_RXB0CTRL 0x60
#define R_TXB0CTRL 0x30
#define I_LOADTX0  0x40      /* LOAD TX BUFFER, from TXB0SIDH */
#define I_RTS0     0x81      /* REQUEST TO SEND, buffer 0 */
#define R_RXB1CTRL 0x70
#define MODE_NORMAL 0x00
#define MODE_SLEEP  0x20
#define MODE_CONFIG 0x80

static void    m15_wr(uint8_t reg, uint8_t v)  { uint8_t b[3] = { I_WRITE, reg, v }; xfer(b, NULL, 3); }
static uint8_t m15_rd(uint8_t reg)             { uint8_t b[3] = { I_READ, reg, 0 }, r[3]; xfer(b, r, 3); return r[2]; }
static void    m15_bitmod(uint8_t reg, uint8_t mask, uint8_t v) { uint8_t b[4] = { I_BITMOD, reg, mask, v }; xfer(b, NULL, 4); }

static bool m15_mode(uint8_t mode)
{
    m15_bitmod(R_CANCTRL, 0xE0, mode);
    for (int i = 0; i < 20; i++) {
        if ((m15_rd(R_CANSTAT) & 0xE0) == mode) return true;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

static esp_err_t m15_start(uint32_t kbit)
{
    uint8_t cnf1, cnf2, cnf3;
    switch (kbit) {                                   /* 16 MHz crystal */
    case 1000: cnf1 = 0x00; cnf2 = 0xD0; cnf3 = 0x82; break;
    case 500:  cnf1 = 0x00; cnf2 = 0xF0; cnf3 = 0x86; break;
    case 250:  cnf1 = 0x41; cnf2 = 0xF1; cnf3 = 0x85; break;
    case 125:  cnf1 = 0x03; cnf2 = 0xF0; cnf3 = 0x86; break;
    default:   return ESP_ERR_INVALID_ARG;
    }
    gpio_config_t rst = { .pin_bit_mask = 1ULL << PIN_RST, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&rst);
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    uint8_t r = I_RESET;
    xfer(&r, NULL, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    if (!m15_mode(MODE_CONFIG)) {
        gpio_reset_pin(PIN_RST);
        return ESP_ERR_NOT_FOUND;
    }
    m15_wr(R_CNF1, cnf1);
    m15_wr(R_CNF2, cnf2);
    m15_wr(R_CNF3, cnf3);
    m15_wr(R_RXB0CTRL, 0x64);                       /* receive everything, roll over to RXB1 */
    m15_wr(R_RXB1CTRL, 0x60);
    m15_wr(R_CANINTE, 0x03);                        /* RX0IE | RX1IE */
    m15_wr(R_CANINTF, 0x00);
    if (!m15_mode(MODE_NORMAL)) { ESP_LOGE(TAG, "MCP2515: can't enter normal mode"); return ESP_FAIL; }
    m15_bitmod(R_CANCTRL, 0x08, 0x08);              /* one-shot: no endless retransmissions */
    return ESP_OK;
}

static int m15_send(const can_frame_t *f)
{
    if (m15_rd(R_TXB0CTRL) & 0x08) return CAN_IF_BUSY;      /* TXREQ: the last one is still going */
    uint8_t b[14] = { I_LOADTX0 };
    uint8_t dlc = f->dlc > 8 ? 8 : f->dlc;
    if (f->ext) {
        uint32_t sid = (f->id >> 18) & 0x7FF, eid = f->id & 0x3FFFF;
        b[1] = (uint8_t)(sid >> 3);
        b[2] = (uint8_t)(((sid & 7) << 5) | 0x08 | ((eid >> 16) & 3));     /* EXIDE */
        b[3] = (uint8_t)(eid >> 8);
        b[4] = (uint8_t)eid;
    } else {
        b[1] = (uint8_t)(f->id >> 3);
        b[2] = (uint8_t)((f->id & 7) << 5);
    }
    b[5] = (uint8_t)(dlc | (f->rtr ? 0x40 : 0));
    memcpy(&b[6], f->data, dlc);
    xfer(b, NULL, 6 + dlc);
    uint8_t rts = I_RTS0;
    xfer(&rts, NULL, 1);
    return CAN_IF_OK;
}

static void m15_parse(const uint8_t *b, can_frame_t *f)
{
    /* b: SIDH SIDL EID8 EID0 DLC D0..D7 */
    memset(f, 0, sizeof(*f));
    f->ext = (b[1] & 0x08) != 0;
    uint32_t sid = ((uint32_t)b[0] << 3) | (b[1] >> 5);
    if (f->ext) {
        f->id = (sid << 18) | ((uint32_t)(b[1] & 0x03) << 16) | ((uint32_t)b[2] << 8) | b[3];
        f->rtr = (b[4] & 0x40) != 0;
    } else {
        f->id = sid;
        f->rtr = (b[1] & 0x10) != 0;
    }
    f->dlc = (b[4] & 0x0F) > 8 ? 8 : (b[4] & 0x0F);
    if (!f->rtr) memcpy(f->data, &b[5], f->dlc);
}

static bool m15_poll(can_frame_t *f)
{
    uint8_t intf = m15_rd(R_CANINTF);
    uint8_t instr = (intf & 0x01) ? I_READRX0 : (intf & 0x02) ? I_READRX1 : 0;
    if (instr) {
        uint8_t tx[14] = { instr }, rx[14];
        xfer(tx, rx, sizeof(tx));                   /* READ RX clears its RXnIF */
        m15_parse(&rx[1], f);
        return true;
    }
    uint8_t eflg = m15_rd(R_EFLG);
    if (eflg & 0xC0) { s_overflows++; m15_bitmod(R_EFLG, 0xC0, 0x00); }
    return false;
}

/* =========================================================== MCP251xFD */

/* SPI instruction: 4-bit command, 12-bit address */
#define FD_RESET 0x0
#define FD_WRITE 0x2
#define FD_READ  0x3
/* registers */
#define FD_C1CON      0x000
#define FD_C1NBTCFG   0x004
#define FD_C1INT      0x01C
#define FD_C1TREC     0x034
#define FD_TXQ        0         /* the transmit queue sits where FIFO 0 would be */
#define FD_OSC        0xE00
#define FD_FIFOCON(m) (0x050 + 12 * (m))
#define FD_FIFOSTA(m) (0x054 + 12 * (m))
#define FD_FIFOUA(m)  (0x058 + 12 * (m))
#define FD_FLTCON0    0x1D0
#define FD_FLTOBJ(m)  (0x1F0 + 8 * (m))
#define FD_MASK(m)    (0x1F4 + 8 * (m))
#define FD_RAM        0x400
/* operation modes (C1CON REQOP / OPMOD) */
#define FD_MODE_SLEEP  1
#define FD_MODE_CONFIG 4
#define FD_MODE_CAN20  6
#define FD_RX_FIFO     1

static void fd_cmd(uint8_t cmd, uint16_t addr, uint8_t *b)
{
    b[0] = (uint8_t)((cmd << 4) | ((addr >> 8) & 0x0F));
    b[1] = (uint8_t)addr;
}

static void fd_read(uint16_t addr, uint8_t *out, size_t n)    /* n <= 30 */
{
    uint8_t tx[32] = { 0 }, rx[32];
    fd_cmd(FD_READ, addr, tx);
    xfer(tx, rx, n + 2);
    memcpy(out, rx + 2, n);
}

static void fd_write(uint16_t addr, const uint8_t *in, size_t n)
{
    uint8_t tx[32];
    fd_cmd(FD_WRITE, addr, tx);
    memcpy(tx + 2, in, n);
    xfer(tx, NULL, n + 2);
}

static uint32_t fd_rd32(uint16_t addr)
{
    uint8_t b[4];
    fd_read(addr, b, 4);
    return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void fd_wr32(uint16_t addr, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    fd_write(addr, b, 4);
}

static void fd_wr8(uint16_t addr, uint8_t v) { fd_write(addr, &v, 1); }

static uint8_t fd_opmode(void) { uint8_t b; fd_read(FD_C1CON + 2, &b, 1); return (b >> 5) & 7; }

static bool fd_mode(uint8_t mode)
{
    fd_wr8(FD_C1CON + 3, mode);                     /* REQOP (ABAT and TXBWS 0) */
    for (int i = 0; i < 20; i++) {
        if (fd_opmode() == mode) return true;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

/* After a RESET instruction an MCP251xFD is in configuration mode; C1CON's reset
 * value is 0x04980760. */
static bool fd_present(void)
{
    /* if it was left asleep (woken by something else than its bus): OSCDIS = 0 wakes it */
    fd_wr8(FD_OSC, 0x00);
    vTaskDelay(pdMS_TO_TICKS(3));                   /* oscillator start-up */
    uint8_t z[2] = { 0, 0 };                        /* RESET */
    xfer(z, NULL, 2);
    vTaskDelay(pdMS_TO_TICKS(3));
    uint32_t con = fd_rd32(FD_C1CON);
    return con != 0xFFFFFFFFu && ((con >> 21) & 7) == FD_MODE_CONFIG && ((con >> 24) & 7) == FD_MODE_CONFIG;
}

static esp_err_t fd_start(uint32_t kbit)
{
    /* 40 MHz SYSCLK. 80 time quanta per bit at 500 kbit/s, sample point 80 %. */
    uint32_t brp, tseg1 = 62, tseg2 = 15, sjw = 15;
    switch (kbit) {
    case 1000: brp = 0; tseg1 = 30; tseg2 = 7; sjw = 7; break;   /* 40 TQ */
    case 500:  brp = 0; break;
    case 250:  brp = 1; break;
    case 125:  brp = 3; break;
    default:   return ESP_ERR_INVALID_ARG;
    }
    if (!fd_present() && !fd_mode(FD_MODE_CONFIG)) return ESP_ERR_NOT_FOUND;

    fd_wr8(FD_C1CON + 2, 0x10);                     /* TXQEN: the transmit queue; no TX event FIFO */
    /* TXQ: 4 messages, 8-byte payload, 3 attempts (TXAT 01), no interrupts */
    fd_wr32(FD_FIFOCON(FD_TXQ), (3u << 24) | (1u << 21));
    fd_wr32(FD_C1NBTCFG, (brp << 24) | (tseg1 << 16) | (tseg2 << 8) | sjw);
    /* FIFO1: receive, 32 messages, 8-byte payload, no time stamp; interrupt when not
     * empty and on overflow */
    fd_wr32(FD_FIFOCON(FD_RX_FIFO), (31u << 24) | 0x08 | 0x01);
    /* filter 0 -> FIFO1, mask 0: every frame, standard and extended */
    fd_wr8(FD_FLTCON0, 0x00);
    fd_wr32(FD_FLTOBJ(0), 0);
    fd_wr32(FD_MASK(0), 0);
    fd_wr8(FD_FLTCON0, 0x80 | FD_RX_FIFO);
    fd_wr32(FD_C1INT, (1u << 17) | (1u << 27));     /* RXIE, RXOVIE */
    if (!fd_mode(FD_MODE_CAN20)) {
        ESP_LOGE(TAG, "MCP251xFD: can't enter normal CAN 2.0 mode (mode %u)", fd_opmode());
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool fd_poll(can_frame_t *f)
{
    uint8_t sta;
    fd_read(FD_FIFOSTA(FD_RX_FIFO), &sta, 1);
    if (sta & 0x08) {                               /* RXOVIF */
        s_overflows++;
        fd_wr8(FD_FIFOSTA(FD_RX_FIFO), 0x00);
    }
    if (!(sta & 0x01)) return false;                /* TFNRFNIF: not empty */

    uint32_t ua = fd_rd32(FD_FIFOUA(FD_RX_FIFO)) & 0xFFF;
    uint8_t m[16];                                  /* R0, R1, 8 data bytes */
    fd_read((uint16_t)(FD_RAM + ua), m, sizeof(m));
    fd_wr8(FD_FIFOCON(FD_RX_FIFO) + 1, 0x01);       /* UINC */

    uint32_t r0 = m[0] | (m[1] << 8) | (m[2] << 16) | ((uint32_t)m[3] << 24);
    uint8_t  r1 = m[4];
    memset(f, 0, sizeof(*f));
    f->ext = (r1 & 0x10) != 0;
    f->rtr = (r1 & 0x20) != 0;
    f->id  = f->ext ? (((r0 & 0x7FF) << 18) | ((r0 >> 11) & 0x3FFFF)) : (r0 & 0x7FF);
    f->dlc = (r1 & 0x0F) > 8 ? 8 : (r1 & 0x0F);
    if (!f->rtr) memcpy(f->data, &m[8], f->dlc);
    return true;
}

static int fd_send(const can_frame_t *f)
{
    uint8_t sta;
    fd_read(FD_FIFOSTA(FD_TXQ), &sta, 1);
    if (!(sta & 0x01)) return CAN_IF_BUSY;          /* TXQNIF: not full */
    uint32_t ua = fd_rd32(FD_FIFOUA(FD_TXQ)) & 0xFFF;
    uint8_t dlc = f->dlc > 8 ? 8 : f->dlc;
    uint32_t t0 = f->ext ? (((f->id >> 18) & 0x7FF) | ((f->id & 0x3FFFF) << 11)) : (f->id & 0x7FF);
    uint32_t t1 = dlc | (f->ext ? 0x10u : 0) | (f->rtr ? 0x20u : 0);
    uint8_t m[16] = { (uint8_t)t0, (uint8_t)(t0 >> 8), (uint8_t)(t0 >> 16), (uint8_t)(t0 >> 24),
                      (uint8_t)t1, (uint8_t)(t1 >> 8), (uint8_t)(t1 >> 16), (uint8_t)(t1 >> 24) };
    memcpy(&m[8], f->data, dlc);
    fd_write((uint16_t)(FD_RAM + ua), m, sizeof(m));
    fd_wr8(FD_FIFOCON(FD_TXQ) + 1, 0x03);           /* UINC | TXREQ */
    return CAN_IF_OK;
}

/* ================================================================== API */

esp_err_t spican_start(uint32_t kbit)
{
    if (kbit != 125 && kbit != 250 && kbit != 500 && kbit != 1000) return ESP_ERR_INVALID_ARG;
    esp_err_t e = spi_init();
    if (e != ESP_OK) return e;

    if (s_chip == SPICAN_MCP251XFD || (s_chip == SPICAN_NONE && fd_present())) {
        e = fd_start(kbit);
        if (e == ESP_OK) s_chip = SPICAN_MCP251XFD;
    } else {
        e = m15_start(kbit);
        if (e == ESP_OK) s_chip = SPICAN_MCP2515;
    }
    if (e == ESP_OK) ESP_LOGI(TAG, "%s started: %lu kbit/s", spican_chip_name(), (unsigned long)kbit);
    else ESP_LOGE(TAG, "no CAN controller answers on SPI (neither MCP2515 nor MCP251xFD)");
    return e;
}

int spican_receive(can_frame_t *f, uint32_t timeout_ms)
{
    if (s_chip == SPICAN_NONE) { vTaskDelay(pdMS_TO_TICKS(timeout_ms ? timeout_ms : 1)); return CAN_IF_TIMEOUT; }
    bool (*poll)(can_frame_t *) = s_chip == SPICAN_MCP251XFD ? fd_poll : m15_poll;
    if (poll(f)) return CAN_IF_OK;
    if (!wait_int(timeout_ms)) return CAN_IF_TIMEOUT;
    return poll(f) ? CAN_IF_OK : CAN_IF_TIMEOUT;
}

bool spican_sleep(bool wake)
{
    if (s_chip == SPICAN_MCP251XFD) {
        /* C1INT: only WAKIE (bit 30) enabled; clear the clearable flags (WAKIF among them) */
        fd_wr32(FD_C1INT, wake ? (1u << 30) : 0);
        return fd_mode(FD_MODE_SLEEP);
    }
    if (s_chip == SPICAN_MCP2515) {
        m15_wr(R_CANINTE, wake ? 0x40 : 0x00);      /* WAKIE only */
        m15_wr(R_CANINTF, 0x00);
        return m15_mode(MODE_SLEEP);
    }
    return false;
}

int spican_send(const can_frame_t *f)
{
    int r = s_chip == SPICAN_MCP251XFD ? fd_send(f) : s_chip == SPICAN_MCP2515 ? m15_send(f) : CAN_IF_ERROR;
    if (r == CAN_IF_OK) s_sent++;
    return r;
}

uint32_t spican_sent(void) { return s_sent; }

uint32_t spican_overflows(void) { return s_overflows; }

uint8_t spican_rx_errors(void)
{
    if (s_chip == SPICAN_MCP251XFD) return (uint8_t)fd_rd32(FD_C1TREC);
    if (s_chip == SPICAN_MCP2515) return m15_rd(R_REC);
    return 0;
}

spican_chip_t spican_chip(void) { return s_chip; }

const char *spican_chip_name(void)
{
    switch (s_chip) {
    case SPICAN_MCP2515:    return "MCP2515";
    case SPICAN_MCP251XFD:  return "MCP2518FD";
    default:                return "none";
    }
}
