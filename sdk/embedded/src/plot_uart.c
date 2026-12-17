/**
 * @file plot_uart.c
 * @brief Plot UART：自动成帧、CRC16、环形队列（满丢最旧）。
 */

#include "omniscope/mcu/plot_uart.h"

#include <string.h>

#include "omniscope/mcu/plot.h"

/** 魔数 4 + type + n + 最多 16 路 (id+f32) + crc16。 */
#define OMSU_MAX_FRAME (4U + 1U + 1U + OMNISCOPE_PLOT_MAX_CHANNELS * 5U + 2U)
#define OMSU_TYPE_SAMPLES 0x02U
#define OMSU_RING_SLOTS 8U
#define OMSU_CRC_POLY 0x1021U
#define OMSU_CRC_INIT 0xFFFFU

static const omniscope_uart_ops_t *s_ops;
static float s_values[OMNISCOPE_PLOT_MAX_CHANNELS];
static uint16_t s_mask;
static uint8_t s_ring[OMSU_RING_SLOTS][OMSU_MAX_FRAME];
static uint16_t s_ring_len[OMSU_RING_SLOTS];
static uint8_t s_head;
static uint8_t s_count;
static uint8_t s_scratch[OMSU_MAX_FRAME];
static uint8_t s_sending;

_Static_assert(OMNISCOPE_PLOT_UART_CHANNELS == OMNISCOPE_PLOT_MAX_CHANNELS,
               "uart en width matches plot channels");

volatile uint8_t omniscope_plot_uart_en[OMNISCOPE_PLOT_UART_CHANNELS]
    __attribute__((aligned(4)));

/**
 * @brief CCITT CRC16，覆盖 type 到最后一个 f32。
 * @param data 待校验字节。
 * @param len 长度。
 * @return crc，小端写入帧尾。
 */
static uint16_t crc16_ccitt(const uint8_t *data, uint16_t len)
{
    uint16_t crc = OMSU_CRC_INIT;
    uint16_t i;
    uint8_t b;

    for (i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (b = 0; b < 8U; ++b) {
            if (crc & 0x8000U) {
                crc = (uint16_t)((crc << 1) ^ OMSU_CRC_POLY);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/**
 * @brief 把 mask 里的通道打进 `out`。
 * @param out 帧缓冲。
 * @return 帧字节数；mask 空则为 0。
 */
static uint16_t pack_frame(uint8_t *out)
{
    uint8_t n = 0;
    uint32_t i;
    uint16_t off;
    uint16_t crc;

    for (i = 0; i < OMNISCOPE_PLOT_MAX_CHANNELS; ++i) {
        if (s_mask & (uint16_t)(1U << i)) {
            n++;
        }
    }
    if (n == 0) {
        return 0;
    }
    out[0] = 'O';
    out[1] = 'M';
    out[2] = 'S';
    out[3] = 'U';
    out[4] = OMSU_TYPE_SAMPLES;
    out[5] = n;
    off = 6;
    for (i = 0; i < OMNISCOPE_PLOT_MAX_CHANNELS; ++i) {
        if ((s_mask & (uint16_t)(1U << i)) == 0) {
            continue;
        }
        out[off] = (uint8_t)i;
        memcpy(out + off + 1, &s_values[i], sizeof(float));
        off = (uint16_t)(off + 5U);
    }
    crc = crc16_ccitt(out + 4, (uint16_t)(off - 4U));
    memcpy(out + off, &crc, sizeof(crc));
    return (uint16_t)(off + 2U);
}

/**
 * @brief 若 DMA 空闲且环非空，拷到 scratch 再 write。
 *
 * scratch 与环分离，踢出后立刻释放槽位，满员时丢最旧不会踩正在发的帧。
 */
static void kick(void)
{
    uint8_t idx;
    uint16_t len;

    if (s_sending || s_count == 0 || !s_ops->ready()) {
        return;
    }
    idx = s_head;
    len = s_ring_len[idx];
    memcpy(s_scratch, s_ring[idx], len);
    s_head = (uint8_t)((s_head + 1U) % OMSU_RING_SLOTS);
    s_count--;
    s_sending = 1;
    s_ops->write(s_scratch, len);
}

/**
 * @brief 当前 mask 打成一帧入环；满则丢掉最旧等待帧。
 */
static void enqueue_mask(void)
{
    uint8_t idx;
    uint16_t len;
    uint8_t tmp[OMSU_MAX_FRAME];

    len = pack_frame(tmp);
    s_mask = 0;
    if (len == 0) {
        return;
    }
    if (s_count == OMSU_RING_SLOTS) {
        s_head = (uint8_t)((s_head + 1U) % OMSU_RING_SLOTS);
        s_count--;
    }
    idx = (uint8_t)((s_head + s_count) % OMSU_RING_SLOTS);
    memcpy(s_ring[idx], tmp, len);
    s_ring_len[idx] = len;
    s_count++;
    kick();
}

void omniscope_plot_uart_bind(const omniscope_uart_ops_t *ops)
{
    s_ops = ops;
}

void omniscope_plot_uart_stage(uint8_t id, uint32_t ts_us, float value)
{
    (void)ts_us;
    if (s_ops == NULL || id >= OMNISCOPE_PLOT_MAX_CHANNELS) {
        return;
    }
    s_ops->enter();
    if (omniscope_plot_uart_en[id] == 0) {
        s_mask = (uint16_t)(s_mask & (uint16_t)~(1U << id));
        s_ops->leave();
        return;
    }
    if (s_mask & (uint16_t)(1U << id)) {
        enqueue_mask();
    }
    s_values[id] = value;
    s_mask = (uint16_t)(s_mask | (uint16_t)(1U << id));
    s_ops->leave();
}

void omniscope_plot_uart_tx_done(void)
{
    if (s_ops == NULL) {
        return;
    }
    s_ops->enter();
    s_sending = 0;
    kick();
    s_ops->leave();
}
