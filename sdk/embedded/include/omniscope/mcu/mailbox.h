/**
 * @file mailbox.h
 * @brief OmniScope Embedded MCU 高速迹缓冲与 SeqLock。
 *
 * 调参信箱已删除。本头只保留 ISR 环缓（trace）和多变量一致快照（seqlock）。
 * Trace 不上前端；Host 平时不读这块 SRAM。
 */

#ifndef OMNISCOPE_MCU_MAILBOX_H
#define OMNISCOPE_MCU_MAILBOX_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OMNISCOPE_TRACE_CHANNELS     4U
#define OMNISCOPE_TRACE_BUFFER_SIZE  256U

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
 * @brief 多变量一致读取的 SeqLock。
 */
typedef struct {
    volatile uint32_t sequence;
} omniscope_seqlock_t;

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

/**
 * @brief 把序号清零。
 * @param lock SeqLock。
 */
void omniscope_seqlock_init(omniscope_seqlock_t *lock);

/**
 * @brief 写开始：奇数序号表示正在写。
 * @param lock SeqLock。
 */
void omniscope_seqlock_write_begin(omniscope_seqlock_t *lock);

/**
 * @brief 写结束：偶数序号表示可读。
 * @param lock SeqLock。
 */
void omniscope_seqlock_write_end(omniscope_seqlock_t *lock);

/**
 * @brief 读开始：记下当时序号。
 * @param lock SeqLock。
 * @return 当前序号。
 */
uint32_t omniscope_seqlock_read_begin(const omniscope_seqlock_t *lock);

/**
 * @brief 读完后检查是否需要重读。
 * @param lock SeqLock。
 * @param start_seq `read_begin` 记下的序号。
 * @return 写穿或奇数序号则为真。
 */
bool omniscope_seqlock_read_retry(const omniscope_seqlock_t *lock, uint32_t start_seq);

#ifdef __cplusplus
}
#endif

#endif /* OMNISCOPE_MCU_MAILBOX_H */
