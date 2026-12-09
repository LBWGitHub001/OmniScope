# Stayon

NUC 上的机器值守应用：状态栏托盘、休眠 / 唤起、局域网发现、TLS 控制口。设计见 [DESIGN.md](DESIGN.md)。

本目录只含车上程序。笔记本 Host / CLion 插件不在这里，日后作为 TLS 客户端另开。

## 构建与安装

依赖：Qt5 Widgets、Qt5 Network（带 OpenSSL）、CMake ≥ 3.16、OpenSSL 命令行（首次生成自签证书）。

```bash
cmake -S stayon -B stayon/build
cmake --build stayon/build -j
sudo cmake --install stayon/build
```

默认安装到 `/usr/local`：二进制、hicolor 图标、应用菜单、`/usr/local/etc/xdg/autostart`（或 prefix 下的 `etc/xdg/autostart`）、配置样例。

登录图形会话后托盘出现，默认休眠。用户配置写在 `~/.config/stayon/stayon.json`，证书在 `~/.config/stayon/tls/`。

## 发现与控制

- UDP 广播 `16999`，0.5 Hz，`kind=stayon.hello`（明文）
- TCP TLS `16080`，HTTP `/v1/...`，`Authorization: Bearer <token>`

```bash
# 公开状态（无 token）
echo | openssl s_client -quiet -connect <nuc-ip>:16080
# 随后在同一连接写 HTTP；或用 curl：
curl -k --http1.1 https://<nuc-ip>:16080/v1/status
curl -k -X POST https://<nuc-ip>:16080/v1/mode/wake \
  -H "Authorization: Bearer <token>"
```

token 在设置窗查看，或读 `~/.config/stayon/stayon.json`。
