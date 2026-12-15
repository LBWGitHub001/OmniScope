/**
 * @file plot_uart.h
 * @brief OmniScope Plot UART 出口：按通道 id 组 OMSU 帧。
 *
 * 名字对照表仍是 `g_omniscope_plot.channels[]`，id 就是下标 0..15。
 * 串口不再发名字。工程通过 `omniscope_uart_ops_t` 填 write/ready，SDK 不含 HAL。
 *
 * 帧：`"OMSU" | 0x02 | n | ts_us | n × (id:u8, f32)`。
 * 双缓冲；`ready()` 为假则丢这一拍。
 */

#ifndef OMNISCOPE_MCU_PLOT_UART_H
#define OMNISCOPE_MCU_PLOT_UART_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 工程提供的 UART 发送口。
 *
 * `write` 把一帧交给外设（可 DMA）。`ready` 为真才允许占用下一缓冲。
 * 绑定后指针一直有效。
 */
typedef struct {
    void (*write)(const uint8_t *data, uint16_t len);
    bool (*ready)(void);
} omniscope_uart_ops_t;

/**
 * @brief 绑定工程 UART。不绑则 stage/flush 直接返回。
 * @param ops 工程静态 ops，生命周期覆盖整个运行期。
 */
void omniscope_plot_uart_bind(const omniscope_uart_ops_t *ops);

/**
 * @brief 把本拍一个通道记进待发缓冲。
 * @param id 通道下标，与 `channels[]` 一致。
 * @param ts_us 固件时间戳，flush 用最后一次 stage 的值。
 * @param value 采样值。
 */
void omniscope_plot_uart_stage(uint8_t id, uint32_t ts_us, float value);

/**
 * @brief 把本拍已 stage 的通道打成一帧 OMSU。
 *
 * 未绑定或 `ready()` 为假时丢掉本拍，不清空对照表。
 */
void omniscope_plot_uart_flush(void);

#ifdef __cplusplus
}
#endif

#endif /* OMNISCOPE_MCU_PLOT_UART_H */
