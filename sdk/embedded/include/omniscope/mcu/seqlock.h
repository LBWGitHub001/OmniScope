/**
 * @file seqlock.h
 * @brief OmniScope Embedded MCU SeqLock。
 *
 * 奇数序号表示正在写，偶数且未变化表示快照可读。用于多变量一致读取。
 */

#ifndef OMNISCOPE_MCU_SEQLOCK_H
#define OMNISCOPE_MCU_SEQLOCK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 多变量一致读取的 SeqLock。
 */
typedef struct {
    volatile uint32_t sequence;
} omniscope_seqlock_t;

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
bool omniscope_seqlock_read_retry(const omniscope_seqlock_t *lock,
                                  uint32_t start_seq);

#ifdef __cplusplus
}
#endif

#endif /* OMNISCOPE_MCU_SEQLOCK_H */
