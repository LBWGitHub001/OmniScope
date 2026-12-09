# Stayon 设计

Stayon（stay-on）是装在 NUC 上的**一个桌面应用**：管这台机器还在不在、能不能被叫醒。核心与调参同一进程，登录图形会话后挂在状态栏。关设置窗不等于退出。

它不看曲线、不管云台、不解析自瞄。不读、不转发、不兼容 OmniScope 的 15999 / 15000 / `type=beacon` 协议。

源码在本目录。两个安装名：`stayon-sliver`（车上托盘）、`stayon-host`（联调 CLI）。OmniScope Host 网页、CLion 插件仍不在这里。

## 两个程序

- **stayon-sliver**：图形会话自启（XDG Autostart）。没有桌面就不跑。
- **stayon-host**：`stayon-host ls|status|wake|sleep|recipe|config`，不弹窗。

- 状态栏图标常驻，用官方 logo。休眠 / 唤起用同一套图形的饱和度区分。
- 左键打开设置窗：左侧 NUC 名 / 两态 / 配方，右侧运行日志。关窗收进托盘，宣告和 TLS 控制口继续。
- 托盘菜单：当前态、休眠、唤起、打开设置。退出要确认（退出后本机从发现里消失）。
- Presence、TLS 控制面、Session、Recipes 都在这个进程里，不经本机 socket 绕圈。

## 两态

自启进入 **休眠**。托盘一直在；差别是能不能跑配方。

| 态 | hello | 配方 | 本机设置 | 远程 TLS |
|---|---|---|---|---|
| 休眠 `sleep` | 0.5 Hz，带 `mode=sleep` | 不拉起 | 可改 NUC 名 | 可看精简状态、可申请唤起，不能 start 配方 |
| 唤起 `wake` | 0.5 Hz，带 `mode=wake` | 可 start/stop | 可改 NUC 名、可点休眠 | 有会话后可动配方 |

空闲超时或本机/远程点休眠：停掉本会话拉起的配方，回到休眠（图标还在）。宣告一直有；唤起不是「开始广播」。

## 加密边界

- **必须加密**：任何非本机客户端 → NUC 的控制通道（开会话、唤起、动配方、改配置）。TLS。hello 只公开「命令口是 TLS」。
- **不加密**：UDP hello（机器名、口、当前态）。发现要便宜，也不当控制面。
- **本机 UI**：同进程，无额外网络。token 不进广播。

没有会话的远程客户端最多读公开 hello。

## 内核三块

都在 `stayon-sliver` 进程内，外加显式 **Mode**。

1. **Presence** — 周期广播 `stayon.hello`，应答 `stayon.who`。`cmake` / `make` 默认 **Release**。**Debug** 才会把 hello 再发一份到 `127.0.0.1`，无外网卡时 `ip` 为 `127.0.0.1`；`stayon-host` 也只在 Debug 认 `localhost`。
2. **Session** — Bearer token。休眠时远程只能申请唤起；唤起后才能碰配方。空闲超时关会话并收配方。
3. **Recipes** — 配置里的白名单进程组。客户端只能点配方名。Stayon 不管程序内部协议。

## 第一期约定

细节仍可改，实现按下列默认值落地，避免口和包名漂着。

- 发现：UDP `255.255.255.255:16999`，0.5 Hz；包 `kind=stayon.hello`，`v=1`。
- 控制：TCP TLS `:16080`；HTTP `/v1/status`、`/v1/session`、`/v1/mode/wake|sleep`、`/v1/recipes/...`、`/v1/config`。
- 离线门槛（客户端侧）：约 8 秒（4 个 hello 周期）。
- 配置：用户目录 `~/.config/stayon/stayon.json`；安装前缀下有一份样例。首次启动生成 token 与自签证书。
- 依赖：Qt5 Widgets + Network，OpenSSL。不链接 `OmniScope::Cpp`。

hello 形状：

```json
{
  "v": 1,
  "kind": "stayon.hello",
  "machine": "nuc-sentry",
  "ip": "192.168.1.20",
  "api": 16080,
  "tls": true,
  "mode": "sleep",
  "ts": 0
}
```

## 标识

官方 logo 为蓝橙飞鸟 /「S」图形，源文件 `assets/logo.png`（透明底）。用于托盘、窗口、`.desktop`、hicolor 图标。

## 安装

独立 CMake，不并入 OmniScope SDK：

```bash
cd stayon
mkdir -p build && cd build
cmake ..                 # 默认 Release
make -j
sudo make install
```

本机回环：`cmake -DCMAKE_BUILD_TYPE=Debug ..`。

装出：`stayon-sliver`、`stayon-host`、图标、应用菜单、XDG Autostart、配置样例。

## stayon-host

```
stayon-host [--json] [-t token] [-m 名字或ip] <命令>
```

- `ls` / `status` / `wake` / `sleep`
- `recipe ls|start|stop|restart`
- `config get` / `config set-name <新名>`

本机回环仅 Debug：`stayon-sliver` 开着时 `stayon-host ls`、`stayon-host status 127.0.0.1`。

## 明确不做（本目录）

- OmniScope Host「机器」页、CLion 插件
- 业务遥测、源码级调试器、任意 shell
- 无头-only 守护进程
- 与 OmniScope 发现口或 host 队列互通
