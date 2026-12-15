/**
 * @file seqlock.c
 * @brief OmniScope SeqLock 实现。
 */

#include "omniscope/mcu/seqlock.h"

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

bool omniscope_seqlock_read_retry(const omniscope_seqlock_t *lock,
                                  uint32_t start_seq)
{
    return (start_seq & 1U) || (lock->sequence != start_seq);
}
