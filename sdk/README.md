# OmniScope Modern C++ & Embedded SDK

OmniScope 下位机 SDK 面向机器人车载工控机（Linux / ROS / Jetson）、嵌入式微控制器（STM32 / Cortex-M 系列）及控制算法工程，提供标准化、高内聚的组件库与现代化公共头文件体系。

---

## 1. 架构与目录组织

SDK 统一收敛公共暴露接口（Public Headers）与内部私有实现（Private Sources），所有头文件统一位于 `include/omniscope/`，所有实现源码位于 `src/`：

```
sdk/
├── CMakeLists.txt                         # 统一现代 CMake：组件化配置与安装导出 (Modern CMake Package)
├── README.md                              # 本文档
│
├── include/                               # 【统一公共头文件根目录】
│   └── omniscope/
│       ├── omniscope.hpp                  # 【统揽头文件】现代极简 API、便捷函数与流畅 Marker 构造
│       ├── logger.hpp                     # 遥测核心客户端（RemoteLogger 类定义）
│       ├── remote_logger.hpp              # 兼容性头文件别名
│       ├── marker.hpp                     # ROS 2 兼容 3D Marker 定义 + Fluent Static Builders
│       ├── mcu/
│       │   ├── trace.h                    # ISR 迹缓冲
│       │   ├── seqlock.h                  # 奇偶序号快照
│       │   ├── plot.h                     # 命名通道 FIFO
│       │   └── plot_uart.h                # OMSU：UART 只带通道 id
│       ├── rmbag/                         # 满帧率视觉姿态数据集录放库公共头文件
│       │   ├── proto.hpp                  # RMB1 数据格式协议 (纳秒对齐、四元数、欧拉角)
│       │   ├── meta.hpp                   # 录制元信息与统计采集
│       │   ├── reader.hpp                 # 数据集读取器
│       │   ├── writer.hpp                 # 高吞吐无损写盘器
│       │   └── playback.hpp               # 硬件在环回放器
│       └── calibration/                   # 相机与手眼标定公共头文件
│           ├── calibrator.hpp             # 高精度标定核心（SB/多模型/RO/外点剔除/ROS 2 ost.yaml）
│           └── test_feed.hpp              # 物理精确 3D 畸变仿真数据源与圆点/棋盘纹理生成
│
└── src/                                   # 【统一源码实现根目录】
    ├── logger/                            # 遥测实现 (UDP 传输、协议引擎、图像压缩、异步落盘)
    │   ├── internal/*.hpp
    │   └── *.cpp
    ├── mcu/                               # MCU 纯 C 实现 (零 CPU 暂停 SWD 通讯)
    │   ├── trace.c
    │   ├── seqlock.c
    │   └── plot_uart.c
    ├── rmbag/                             # RMBag 数据集读写源码
    │   └── *.cpp
    └── calibration/                       # 标定算法与独立可执行标定节点
        ├── calibrator.cpp
        └── calibrate_node.cpp
```

---

## 2. CMake 引入使用

### 方式 A：源码子目录方式 (`add_subdirectory`)

在机器人或算法工程的 `CMakeLists.txt` 中添加：

```cmake
# 引入 SDK 子目录
add_subdirectory(path/to/OmniScope/sdk)

# 一键链接全部组件（统一接口）
target_link_libraries(your_robot_target PRIVATE OmniScope::All)

# 或者按需链接具体模块
target_link_libraries(your_robot_target PRIVATE OmniScope::Logger)
target_link_libraries(your_mcu_target   PRIVATE OmniScope::MCU)
target_link_libraries(your_vision_target PRIVATE OmniScope::RMBag)
target_link_libraries(your_calib_target  PRIVATE OmniScope::Calibrator)
```

### 方式 B：现代包导入方式 (`find_package`)

在编译并 `make install` 之后，在外部工程的 `CMakeLists.txt` 中：

```cmake
# 自动发现 OmniScope Package
find_package(OmniScope CONFIG REQUIRED)

# 链接目标
target_link_libraries(your_target PRIVATE OmniScope::All)
```

---

## 3. C++ 现代调用示例

### 极简统揽头文件 (`<omniscope/omniscope.hpp>`)

推荐直接包含统揽头文件，即可享受极简顶层 API：

```cpp
#include <omniscope/omniscope.hpp>

int main() {
    // 1. 初始化遥测引擎
    omniscope::RemoteLogger::Config cfg;
    cfg.sender_name = "sentry_robot";
    omniscope::init(cfg);

    // 2. 实时高频上报多通道波形（极简一行）
    omniscope::plot({
        {"yaw", 12.5},
        {"pitch", -3.2},
        {"speed", 28.0}
    });

    // 2.1 离线缓存：仅写入 .rlog，不发 UDP、不画曲线（用于离线推算/回放）
    omniscope::cache({
        {"ekf_P_yaw", 0.01},
        {"nis", 1.23}
    });

    // 3. 结构化日志打印（原生支持 fmt 占位符）
    omniscope::info("Armor detected at distance: {:.2f}m", 3.45);
    omniscope::warn("Approaching gimbal limit: angle={:.1f}deg", 48.5);

    // 4. 发送 3D 可视化标记（使用便捷工厂构建器）
    omniscope::plot_marker(
        omniscope::Marker::make_arrow({0, 0, 0}, {2.0f, 0.5f, 0.0f})
            .set_ns("trajectory")
            .set_id(1)
            .set_lifetime(0.5f)
    );

    omniscope::plot_marker(
        omniscope::Marker::make_cube({2.0f, 0.5f, 0.0f}, {0.3f, 0.3f, 0.3f})
            .set_ns("target_box")
    );

    omniscope::plot_marker(
        omniscope::Marker::make_text({2.0f, 0.5f, 0.4f}, "Target #1")
    );

    // 5. 实时图像回传（自动限频与 JPEG 压缩）
    cv::Mat frame = ...;
    omniscope::plot_image(frame, {{"name", "sentry_main_camera"}});

    omniscope::shutdown();
    return 0;
}
```

### 通用 XY 曲线发布（频域发布）

`plot` 消息中，任何值为对象且含 `x` / `y` 两个**等长数值数组**的键，Watch 前端将其渲染为一条 XY 曲线，**键名即通道名**。频域发布（FFT 频谱）是其典型用法，也可用于相平面图、标定曲线、直方图等任意 XY 数据。无需新增 API，直接复用 `omniscope::plot`：

```cpp
// 示例：发布一通道 FFT 频谱（FFT 由调用方计算）
nlohmann::json msg;
msg["obs_x_spectrum"] = {
    {"x", freq},   // 频率轴 (Hz)
    {"y", mag},    // 幅度
    {"meta", {{"xlabel", "Hz"}, {"kind", "spectrum"}, {"fs", sample_rate}}}  // 可选展示提示
};
omniscope::plot(msg);
```

- `meta` 可选：`xlabel` 为 x 轴单位标签；`kind="spectrum"` 提示前端按频谱展示（默认开启 dB 纵轴与最高峰标注）
- 数字值照旧进入时域曲线，与 XY 曲线互不干扰
- Watch 页将面板类型切换为「XY 曲线」即可选择对应通道查看

---

## 4. 单片机嵌入式调用 (`OmniScope::MCU`)

在 STM32 / FreeRTOS 纯 C 工程中，直接引入头文件并链接 `OmniScope::Embedded`（或把 `instances.c` / `trace.c` / `seqlock.c` / `plot_uart.c` 加入源列表）：

```c
#include "omniscope/mcu/instances.h"

volatile float pid_kp = 1.0f;

void main(void) {
    omniscope_embedded_init();
    omniscope_watch_register_param(&g_omniscope_watch, "pid.kp", &pid_kp,
                                   OMNISCOPE_TYPE_F32, 0.0f, 10.0f, 0.1f);
    while (1) {
        OMNISCOPE_PLOT(&g_omniscope_plot, "pid.kp", pid_kp);
    }
}
```

---

## 5. 满帧率视觉姿态录制 (`OmniScope::RMBag`)

```cpp
#include <omniscope/rmbag/writer.hpp>

omniscope::rmbag::Writer writer;
writer.open("records/session.rmbag");
writer.write_header(header_json);

omniscope::rmbag::Frame frame;
frame.hdr.ts_ns = get_now_ns();
frame.hdr.q_w = q.w(); frame.hdr.q_x = q.x(); frame.hdr.q_y = q.y(); frame.hdr.q_z = q.z();
frame.hdr.width = 1280; frame.hdr.height = 1024; frame.hdr.step = 1280 * 3;
frame.hdr.data_len = frame.hdr.step * frame.hdr.height;
frame.pixels = std::move(raw_bgr8_bytes);

writer.write_frame(frame);
```
