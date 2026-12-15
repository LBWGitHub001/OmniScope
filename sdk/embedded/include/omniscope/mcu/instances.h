/**
 * @file instances.h
 * @brief OmniScope 嵌入式共享全局实例。
 *
 * 弱符号定义在 src/instances.c。应用 include 后调用 omniscope_embedded_init()。
 * 上位机按 ELF 符号发现 g_omniscope_plot / g_omniscope_watch，不要改名。
 */

#ifndef OMNISCOPE_MCU_INSTANCES_H
#define OMNISCOPE_MCU_INSTANCES_H

#include "omniscope/mcu/plot.h"
#include "omniscope/mcu/seqlock.h"
#include "omniscope/mcu/trace.h"
#include "omniscope/mcu/watch.h"

#ifdef __cplusplus
extern "C" {
#endif

extern omniscope_trace_buffer_t g_omniscope_trace;
extern omniscope_plot_t g_omniscope_plot;
extern omniscope_watch_table_t g_omniscope_watch;

/**
 * @brief 初始化 plot / watch / trace 共享实例，启动时调用一次。
 */
static inline void omniscope_embedded_init(void)
{
    omniscope_trace_init(&g_omniscope_trace);
    omniscope_plot_init(&g_omniscope_plot);
    omniscope_watch_init(&g_omniscope_watch);
}

#ifdef __cplusplus
}
#endif

#endif /* OMNISCOPE_MCU_INSTANCES_H */
