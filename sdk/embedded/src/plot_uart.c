/**
 * @file plot_uart.c
 * @brief Plot UART 双缓冲组 OMSU 帧。
 */

#include "omniscope/mcu/plot_uart.h"

#include <string.h>

#include "omniscope/mcu/plot.h"

/** OMSU 头 10 字节 + 最多 16 路 (id + f32)。 */
#define OMSU_MAX_FRAME (4U + 1U + 1U + 4U + OMNISCOPE_PLOT_MAX_CHANNELS * 5U)
#define OMSU_TYPE_SAMPLES 0x02U

static const omniscope_uart_ops_t *s_ops;
static float s_values[OMNISCOPE_PLOT_MAX_CHANNELS];
static uint16_t s_mask;
static uint32_t s_ts_us;
static uint8_t s_buf[2][OMSU_MAX_FRAME];
static uint8_t s_filling;

void omniscope_plot_uart_bind(const omniscope_uart_ops_t *ops)
{
    s_ops = ops;
}

void omniscope_plot_uart_stage(uint8_t id, uint32_t ts_us, float value)
{
    if (s_ops == NULL || id >= OMNISCOPE_PLOT_MAX_CHANNELS) {
        return;
    }
    s_values[id] = value;
    s_mask = (uint16_t)(s_mask | (uint16_t)(1U << id));
    s_ts_us = ts_us;
}

/**
 * @brief 把 mask 里的通道打进 `s_buf[s_filling]`。
 * @return 帧字节数。
 */
static uint16_t pack_frame(void)
{
    uint8_t *out = s_buf[s_filling];
    uint8_t n = 0;
    uint32_t i;
    uint16_t off;

    for (i = 0; i < OMNISCOPE_PLOT_MAX_CHANNELS; ++i) {
        if (s_mask & (uint16_t)(1U << i)) {
            n++;
        }
    }
    out[0] = 'O';
    out[1] = 'M';
    out[2] = 'S';
    out[3] = 'U';
    out[4] = OMSU_TYPE_SAMPLES;
    out[5] = n;
    memcpy(out + 6, &s_ts_us, sizeof(s_ts_us));
    off = 10;
    for (i = 0; i < OMNISCOPE_PLOT_MAX_CHANNELS; ++i) {
        if ((s_mask & (uint16_t)(1U << i)) == 0) {
            continue;
        }
        out[off] = (uint8_t)i;
        memcpy(out + off + 1, &s_values[i], sizeof(float));
        off = (uint16_t)(off + 5U);
    }
    return off;
}

void omniscope_plot_uart_flush(void)
{
    uint16_t len;

    if (s_ops == NULL || s_mask == 0) {
        s_mask = 0;
        return;
    }
    if (!s_ops->ready()) {
        s_mask = 0;
        return;
    }
    len = pack_frame();
    s_ops->write(s_buf[s_filling], len);
    s_filling ^= 1U;
    s_mask = 0;
}
