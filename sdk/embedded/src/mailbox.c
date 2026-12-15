/**
 * @file mailbox.c
 * @brief OmniScope 迹缓冲与 SeqLock 实现（调参信箱已删除）。
 */

#include "omniscope/mcu/mailbox.h"

void omniscope_trace_init(omniscope_trace_buffer_t *buf)
{
    buf->head = 0;
    buf->triggered = 0;
    buf->trigger_index = 0;
    buf->buffer_size = OMNISCOPE_TRACE_BUFFER_SIZE;
    for (uint32_t i = 0; i < OMNISCOPE_TRACE_BUFFER_SIZE; ++i) {
        buf->samples[i].timestamp_us = 0;
        for (uint32_t ch = 0; ch < OMNISCOPE_TRACE_CHANNELS; ++ch) {
            buf->samples[i].channels[ch] = 0.0f;
        }
    }
}

void omniscope_trace_record(omniscope_trace_buffer_t *buf, uint32_t timestamp_us,
                            const float channels[OMNISCOPE_TRACE_CHANNELS])
{
    uint32_t idx = buf->head % OMNISCOPE_TRACE_BUFFER_SIZE;
    buf->samples[idx].timestamp_us = timestamp_us;
    for (uint32_t ch = 0; ch < OMNISCOPE_TRACE_CHANNELS; ++ch) {
        buf->samples[idx].channels[ch] = channels[ch];
    }
    buf->head++;
}

void omniscope_trace_trigger(omniscope_trace_buffer_t *buf)
{
    buf->triggered = 1;
    buf->trigger_index = buf->head % OMNISCOPE_TRACE_BUFFER_SIZE;
}

void omniscope_seqlock_init(omniscope_seqlock_t *lock)
{
    lock->sequence = 0;
}

void omniscope_seqlock_write_begin(omniscope_seqlock_t *lock)
{
    lock->sequence++;
}

void omniscope_seqlock_write_end(omniscope_seqlock_t *lock)
{
    lock->sequence++;
}

uint32_t omniscope_seqlock_read_begin(const omniscope_seqlock_t *lock)
{
    return lock->sequence;
}

bool omniscope_seqlock_read_retry(const omniscope_seqlock_t *lock, uint32_t start_seq)
{
    return (start_seq & 1U) || (lock->sequence != start_seq);
}
