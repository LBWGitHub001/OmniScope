/**
 * @file plot_uart.h
 * @brief OmniScope Plot UART 出口：按通道 id 组 OMSU 帧。
 *
 * 名字对照表仍是 `g_omniscope_plot.channels[]`，id 就是下标 0..15。
 * 串口不发名字、不发时间戳。工程通过 `omniscope_uart_ops_t` 填 write/ready
 * 和短临界区，SDK 不含 HAL。
 *
 * 帧：`"OMSU" | 0x02 | n | n × (id:u8, f32) | crc16`。
 * crc16 为 CCITT 0x1021、初值 0xFFFF，覆盖 type 到最后一个 f32。
 *
 * 工程只调 `OMNISCOPE_PLOT`。同一 id 再次 stage 时 SDK 把上一帧入环；
 * DMA 忙则排队，满了丢掉最旧帧。发送完成时调 `omniscope_plot_uart_tx_done`。
 *
 * 每通道一个 `omniscope_plot_uart_en[id]`，BSS 默认 0。Host 在用户勾选
 * 该通道时经 SWD 写成 1，MCU 才把这一路打进 OMSU；用户看不见这些标志。
 */

#ifndef OMNISCOPE_MCU_PLOT_UART_H
#define OMNISCOPE_MCU_PLOT_UART_H

#include <stdbool.h>
#include <stdint.h>

/** 与 `OMNISCOPE_PLOT_MAX_CHANNELS` 同宽，避免本头依赖 plot.h。 */
#define OMNISCOPE_PLOT_UART_CHANNELS 16U

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 工程提供的 UART 发送口。
 *
 * `write` 把一帧交给外设（可 DMA），只在 `ready` 为真时被调用。
 * `enter`/`leave` 包住 mask 入队和踢 DMA，须可在任务与 TX 完成中断里用
 * （关 IRQ 即可）。绑定后指针一直有效。
 */
typedef struct {
    void (*write)(const uint8_t *data, uint16_t len);
    bool (*ready)(void);
    void (*enter)(void);
    void (*leave)(void);
} omniscope_uart_ops_t;

/**
 * @brief 绑定工程 UART。不绑则 stage 直接返回。
 * @param ops 工程静态 ops，生命周期覆盖整个运行期。
 */
void omniscope_plot_uart_bind(const omniscope_uart_ops_t *ops);

/**
 * @brief 每通道 UART 使能，下标与 plot `channels[]` 相同。
 *
 * Host 勾选通道后对 `en[id]` 写 1；未勾选保持 0。不进 Watch 表。
 * 关某一路只挡串口，SWD FIFO 仍 push。
 */
extern volatile uint8_t omniscope_plot_uart_en[OMNISCOPE_PLOT_UART_CHANNELS];

/**
 * @brief 把本拍一个通道记进待发 mask。
 *
 * 若该 id 已在 mask 里，视为新的一拍：先把上一帧入环再写入。
 * `omniscope_plot_uart_en[id]==0` 时去掉该位并返回。
 *
 * @param id 通道下标，与 `channels[]` 一致。
 * @param ts_us 保留给 SRAM FIFO；UART 帧不携带。
 * @param value 采样值。
 */
void omniscope_plot_uart_stage(uint8_t id, uint32_t ts_us, float value);

/**
 * @brief DMA 发完一帧后由工程调用，立刻踢出环里下一帧。
 *
 * 在 `HAL_UART_TxCpltCallback` 里对 USART6 调用。
 */
void omniscope_plot_uart_tx_done(void);

#ifdef __cplusplus
}
#endif

#endif /* OMNISCOPE_MCU_PLOT_UART_H */
