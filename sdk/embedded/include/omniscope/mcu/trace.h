/**
 * @file trace.h
 * @brief OmniScope Embedded MCU 高速迹缓冲。
 *
 * ISR 可写的 4 通道环形采样。Host 前端不展示 trace，平时也不经 SWD 读取。
 * 符号仍是 `g_omniscope_trace`，不要改名。
 */

#ifndef OMNISCOPE_MCU_TRACE_H
#define OMNISCOPE_MCU_TRACE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OMNISCOPE_TRACE_CHANNELS 4U
#define OMNISCOPE_TRACE_BUFFER_SIZE 256U

/**
 * @brief 高速迹采样点（ISR 可写）。
 */
typedef struct {
    uint32_t timestamp_us;
    float channels[OMNISCOPE_TRACE_CHANNELS];
} __attribute__((aligned(4))) omniscope_trace_point_t;

/**
 * @brief 触发前后抓拍用的环形缓冲。
 */
typedef struct {
    volatile uint32_t head;
    volatile uint32_t triggered;
    volatile uint32_t trigger_index;
    uint32_t buffer_size;
    omniscope_trace_point_t samples[OMNISCOPE_TRACE_BUFFER_SIZE];
} __attribute__((aligned(4))) omniscope_trace_buffer_t;

/**
 * @brief 清空环缓并写好容量。
 * @param buf 共享迹缓冲。
 */
void omniscope_trace_init(omniscope_trace_buffer_t *buf);

/**
 * @brief 往环里写一路 4 通道采样。
 * @param buf 共享迹缓冲。
 * @param timestamp_us 采样时刻。
 * @param channels 4 路 float。
 */
void omniscope_trace_record(omniscope_trace_buffer_t *buf, uint32_t timestamp_us,
                            const float channels[OMNISCOPE_TRACE_CHANNELS]);

/**
 * @brief 记下当前 head 作为触发点。
 * @param buf 共享迹缓冲。
 */
void omniscope_trace_trigger(omniscope_trace_buffer_t *buf);

#ifdef __cplusplus
}
#endif

#endif /* OMNISCOPE_MCU_TRACE_H */
