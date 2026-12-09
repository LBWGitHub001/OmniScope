# Stayon

- **`stayon-sliver`**：NUC 托盘（设置窗左侧配置、右侧日志；hello + TLS 服务）
- **`stayon-host`**：笔记本 / 本机联调 CLI

设计见 [DESIGN.md](DESIGN.md)。

## 构建与安装

依赖：Qt5 Widgets、Qt5 Network（带 OpenSSL）、CMake ≥ 3.16、OpenSSL 命令行（车上首次生成自签证书）。

```bash
cd stayon
mkdir -p build && cd build
cmake ..                 # 默认 Release
make -j
sudo make install
```

覆盖安装会换掉 prefix 里的两个二进制和图标，不会动 `~/.config/stayon/`。

本机回环（hello 打 `127.0.0.1`、CLI 认 `localhost`）只在 Debug：

```bash
cmake -DCMAKE_BUILD_TYPE=Debug ..
make -j
```

登录图形会话后 `stayon-sliver` 自启，默认休眠。配置在 `~/.config/stayon/stayon.json`。

## stayon-host

```bash
stayon-host ls
stayon-host status -m nuc
stayon-host wake -m nuc -t <token>
stayon-host sleep -m nuc -t "$STAYON_TOKEN"
stayon-host recipe ls
stayon-host recipe start aim
stayon-host config get
stayon-host config set-name nuc-sentry
stayon-host help
```

全局：`-m` 名字或 ip（可省略；多台必须指定）、`-t` / `STAYON_TOKEN`、`--json`。

本机回环测试（仅 Debug）：先开 `stayon-sliver`，再 `stayon-host ls` 或 `stayon-host status 127.0.0.1`。

发现口 UDP `16999`；控制口 TLS `16080`（自签证书不校验）。
