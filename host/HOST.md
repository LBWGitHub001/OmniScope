# Remote Debugger — Host 端

调试 PC 上的统一门户：一个进程挂载 Watch / Calibrate / Replay / Dump / Netcheck / SWD / Serial / Export。种类以 `rdbg.features.registry.KINDS` 为准。  
Unix 入口经 `_env.sh` 自动使用 `host/.venv`（离线无 venv 则回退系统 Python）。  
dump 导出视频优先 `imageio-ffmpeg`（venv 内 ffmpeg），否则 `opencv-python-headless`（均在 `requirements.txt`）。

**内部构造与扩展** 见 [`DESIGN.md`](DESIGN.md)。协议见 [`PROTOCOL.md`](PROTOCOL.md)。车上见 [`../REMOTE_LOGGER.md`](../REMOTE_LOGGER.md)。

## 快速开始

```bash
./host/start.sh                          # 门户 http://127.0.0.1:8080
# 浏览器首页：车辆列表按 beacon 打开 Watch 或标定页；也可点 Replay / Dump / Netcheck
```

构建前端（改 `host/ui` 后）：

```bash
./host/ui/build.sh                       # 需要 Node 18+（可用 host/ui/.tools/node）
# 产物写入 host/rdbg/static_ui/
```

兼容旧入口（均转到门户）：

```bash
./host/watch.sh                          # 打开门户首页，再点车辆进 Watch
./host/calibrate.sh                      # 打开门户首页，再点 Calibrate 新开页面
./host/replay.sh logs/run_xxx.rlog       # 打开门户；在新开的 Replay 页填路径
./host/dump.sh logs/run_xxx.rlog         # 仍可命令行 dump；也可用门户 Dump 页
./host/netcheck.sh discover              # 仍可命令行；也可用门户 Netcheck 页
```

## 目录

```
host/
  start.sh                 统一门户入口（Watch / Calibrate / Replay / Dump / Netcheck）
  calibrate.sh             兼容入口，转到门户首页
  _env.sh / requirements.txt / .venv/
  ui/                      Vite + React + TS 源码
  rdbg/
    apps/hub_app.py        Hub 生命周期
    features/              Feature 插件，登记在 registry.KINDS
    static_ui/             门户前端构建产物
  HOST.md / DESIGN.md / PROTOCOL.md
```

标定：车上 `./build/calibrate`（beacon 带 `app=calibrate`），门户首页「车辆」里点对应项打开标定页。步骤见 `calibration/calibration.md`。

## 参数（start.sh / serve）

| 参数 | 默认 | 说明 |
|------|------|------|
| `--port` | 8080 | HTTP |
| `--host` | 0.0.0.0 | 绑定地址 |
| `--no-browser` | off | 不自动开浏览器 |
| `--open` | `/` | 打开路径（首页） |

## 使用提示

- 首页点功能会 **新开页面**，每个页面一条线程，可以多开。关掉页面（或点「关闭」）会停掉这条线程。
- 打开 Watch 时先选一辆车。Host 给每辆车分配不同的空闲 UDP 口（从 15001 起），这辆车的数据只打到那个口。同一辆车的多个 Watch 共用该口；最后一个关掉后才释放。
- 首页「车辆」按 beacon `app` 打开：`calibrate` → 标定页，其余（含缺省 `normal`）→ Watch。
- Replay：在页面输入 `.rlog` 绝对/相对路径后点「加载」。
- Dump：导出目录含 `log.txt` / `plot.txt` / `images.mp4`。
- 标定：车上 `./build/calibrate`（beacon `app=calibrate`），首页车辆列表点进去即可。

## SWD 页（OpenOCD 非侵入式调试）
- 左中右：示波设置 / 曲线 / Watch。固件 `g_omniscope_plot` 按名推流；对照表是 `channels[]`（id=下标）。Host 用 SWD 读表。UART 只带 u8 id（OMSU+CRC）；无魔数 / CRC 错 / 非法 id 当干扰丢掉。
- 左栏数据源默认 **串口 921600**（也可改 SWD FIFO）。记住上次端口/波特率，旧 115200 当未设置。端口还在则自动打开。串口源不叠 FIFO 曲线。Watch 始终走 SWD。工程只调 `OMNISCOPE_PLOT`，SDK 自己成帧、入环、DMA 踢下一帧。
- 示波器工具条：滑动 / 居中 / 暂停、窗口秒、历史秒；鼠标视窗与 Watch「绘图」共用 `chartjs-plugin-zoom`。UART 横轴用 Host 收到时刻。
- `g_omniscope_watch` 打标的变量置顶并可滑杆 poke。Watch 主列表只显示轮询集。右上角 `+` 搜索 `application/` `bsp/` `components/` 全局量并勾选加入轮询。
- 带宽：Watch 预留约 2KB/s，剩余动态给 plot 排空。总额度在左栏「速率限制」调节，默认 8192 B/s。
