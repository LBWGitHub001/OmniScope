#ifndef OMNISCOPE_OMNISCOPE_HPP
#define OMNISCOPE_OMNISCOPE_HPP

/**
 * @file omniscope.hpp
 * @brief OmniScope C++ Client Master Header
 *
 * Provides a clean, modern, zero-verbosity API for high-frequency remote debugging,
 * real-time waveform telemetry, ROS 2-compatible 3D visualization markers, and
 * image streaming. For the bare-metal / RTOS mailbox and trace buffer, use the
 * embedded SDK (<omniscope/mcu/mailbox.h>, target OmniScope::Embedded) instead.
 */

#include <chrono>
#include <cstdint>
#include <functional>

#include "omniscope/logger.hpp"
#include "omniscope/remote_logger.hpp"
#include "omniscope/marker.hpp"

namespace omniscope
{

/// Unix 纪元纳秒（system_clock），与 SDK 内部 plot 发布时间戳同源。
inline uint64_t now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
           std::chrono::system_clock::now().time_since_epoch())
    .count();
}

// ============================================================================
// Lifecycle & Configuration
// ============================================================================

/// 初始化 OmniScope 遥测调试引擎（通过结构体配置）
inline void init(const RemoteLogger::Config & cfg)
{
  RemoteLogger::instance().init(cfg);
}

/// 初始化 OmniScope 遥测调试引擎（通过 YAML 配置文件路径）
inline void init(const std::string & config_path)
{
  RemoteLogger::instance().init(config_path);
}

/// 优雅关闭遥测引擎，刷新落盘与后台队列
inline void shutdown()
{
  RemoteLogger::instance().shutdown();
}

// ============================================================================
// Telemetry Waveforms (示波器曲线遥测)
// ============================================================================

/// 极简高频遥测上报，例如：omniscope::plot({{"yaw", 12.5}, {"pitch", -3.2}});
/// SDK 出口始终写入 `ts`=发布时刻；调用方可通过 `t_mark` 或带 `t_mark_ns` 的重载写数据标记时间。
inline void plot(const nlohmann::json & data)
{
  RemoteLogger::instance().plot(data);
}

inline void plot(const nlohmann::json & data, uint64_t t_mark_ns)
{
  nlohmann::json j = data;
  j["t_mark"] = t_mark_ns;
  RemoteLogger::instance().plot(j);
}

/// 仅落盘缓存到 .rlog，不通过 UDP 实时推送，也不在 Replay 中绘制曲线（用于离线推算/回放）。
inline void cache(const nlohmann::json & data)
{
  RemoteLogger::instance().cache(data);
}

inline void cache(const nlohmann::json & data, uint64_t t_mark_ns)
{
  nlohmann::json j = data;
  j["t_mark"] = t_mark_ns;
  RemoteLogger::instance().cache(j);
}

// ============================================================================
// Structured Remote Logging (分级远程日志)
// ============================================================================

/// 发送基础分级日志
inline void log(const std::string & level, const std::string & msg)
{
  RemoteLogger::instance().log(level, msg);
}

/// 发送支持 fmt 格式化的分级日志
template <typename... Args>
inline void log(const std::string & level, const std::string & fmt_str, Args &&... args)
{
  RemoteLogger::instance().log(level, fmt_str, std::forward<Args>(args)...);
}

/// [INFO] 级别日志
template <typename... Args>
inline void info(const std::string & fmt_str, Args &&... args)
{
  RemoteLogger::instance().log("INFO", fmt_str, std::forward<Args>(args)...);
}

/// [WARN] 级别日志
template <typename... Args>
inline void warn(const std::string & fmt_str, Args &&... args)
{
  RemoteLogger::instance().log("WARN", fmt_str, std::forward<Args>(args)...);
}

/// [ERROR] 级别日志
template <typename... Args>
inline void error(const std::string & fmt_str, Args &&... args)
{
  RemoteLogger::instance().log("ERROR", fmt_str, std::forward<Args>(args)...);
}

/// [DEBUG] 级别日志
template <typename... Args>
inline void debug(const std::string & fmt_str, Args &&... args)
{
  RemoteLogger::instance().log("DEBUG", fmt_str, std::forward<Args>(args)...);
}

// ============================================================================
// 3D Visualization Markers (ROS 2 兼容 3D 空间标记)
// ============================================================================

/// 上报单个 3D Marker 标记
inline void plot_marker(const Marker & marker)
{
  RemoteLogger::instance().plot_marker(marker);
}

inline void plot_marker(const Marker & marker, uint64_t t_mark_ns)
{
  nlohmann::json j;
  j["marker"] = marker.to_json();
  j["t_mark"] = t_mark_ns;
  RemoteLogger::instance().plot(j);
}

/// 批量上报多个 3D Marker 标记
inline void plot_markers(const std::vector<Marker> & markers)
{
  RemoteLogger::instance().plot_markers(markers);
}

inline void plot_markers(const std::vector<Marker> & markers, uint64_t t_mark_ns)
{
  nlohmann::json arr = nlohmann::json::array();
  for (const auto & m : markers) arr.push_back(m.to_json());
  nlohmann::json j;
  j["markers"] = arr;
  j["t_mark"] = t_mark_ns;
  RemoteLogger::instance().plot(j);
}

/// 上报一条 TF（parent → child）
inline void plot_tf(const TransformStamped & tf)
{
  RemoteLogger::instance().plot_tf(tf);
}

inline void plot_tf(const TransformStamped & tf, uint64_t t_mark_ns)
{
  nlohmann::json j;
  j["tf"] = tf;
  j["t_mark"] = t_mark_ns;
  RemoteLogger::instance().plot(j);
}

/// 批量上报 TF
inline void plot_tfs(const std::vector<TransformStamped> & tfs)
{
  RemoteLogger::instance().plot_tfs(tfs);
}

inline void plot_tfs(const std::vector<TransformStamped> & tfs, uint64_t t_mark_ns)
{
  nlohmann::json j;
  j["tfs"] = tfs;
  j["t_mark"] = t_mark_ns;
  RemoteLogger::instance().plot(j);
}

// ============================================================================
// Vision & Image Stream (视觉图像遥测流)
// ============================================================================

/// 上报图像帧（自动限频与 JPEG 压缩，支持元数据注入）
inline void plot_image(const cv::Mat & img, const nlohmann::json & meta = {})
{
  RemoteLogger::instance().plot_image(img, meta);
}

// ============================================================================
// Remote Command Polling (上位机反向控制命令接收)
// ============================================================================

/// 轮询上位机下发的 JSON 命令
inline bool poll_json(nlohmann::json & data)
{
  return RemoteLogger::instance().poll_json(data);
}

/// 注册上位机 type=json 下行回调（控制线程、锁外、异常保护）
inline void set_json_callback(std::function<void(const nlohmann::json &)> cb)
{
  RemoteLogger::instance().set_json_callback(std::move(cb));
}

/// 设置远程 UDP JPEG 画质上限（不影响本地 .rlog）
inline void apply_tx_cap(int max_width, int max_quality, int max_fps, int max_level = -1)
{
  RemoteLogger::instance().apply_tx_cap(max_width, max_quality, max_fps, max_level);
}

}  // namespace omniscope

#endif  // OMNISCOPE_OMNISCOPE_HPP
