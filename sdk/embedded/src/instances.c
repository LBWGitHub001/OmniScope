/**
 * @file instances.c
 * @brief OmniScope 嵌入式共享全局实例（weak，可被应用强符号覆盖放置）。
 */

#include "omniscope/omniscope.h"

omniscope_trace_buffer_t g_omniscope_trace __attribute__((weak));
omniscope_plot_t g_omniscope_plot __attribute__((weak));
omniscope_watch_table_t g_omniscope_watch __attribute__((weak));
