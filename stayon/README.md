# Stayon

NUC 托盘值守 + Host 测试命令。同一二进制：无参数开设置窗（左侧配置，右侧日志）；带子命令则不弹窗。设计见 [DESIGN.md](DESIGN.md)。

## 构建与安装

依赖：Qt5 Widgets、Qt5 Network（带 OpenSSL）、CMake ≥ 3.16、OpenSSL 命令行（车上首次生成自签证书）。

```bash
cd stayon
mkdir -p build && cd build
cmake ..
make -j
sudo make install
```

覆盖安装会换掉 `/usr/local` 里的程序文件，不会动 `~/.config/stayon/`。

登录图形会话后托盘出现，默认休眠。配置在 `~/.config/stayon/stayon.json`，证书在 `~/.config/stayon/tls/`。

## Host 联调

```bash
stayon discover
stayon status 192.168.1.20
stayon wake 192.168.1.20 -t <token>
stayon sleep nuc -t "$STAYON_TOKEN"
```

`status|wake|sleep` 可以跟 ip 或 hello 里的机器名（名会先 discover 再连 TLS）。自签证书不做校验。token 用 `-t` 或环境变量 `STAYON_TOKEN`。

发现口 UDP `16999`（`stayon.hello`）；控制口 TLS `16080`。
