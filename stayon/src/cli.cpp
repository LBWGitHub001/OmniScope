#include "stayon/cli.hpp"

#include <QEventLoop>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslSocket>
#include <QTextStream>
#include <QTimer>
#include <QUdpSocket>

namespace stayon
{
namespace
{

constexpr quint16 kHelloPort = 16999;
constexpr quint16 kDefaultApi = 16080;
constexpr int kDiscoverMs = 4000;
constexpr int kTlsMs = 5000;

QTextStream & Out()
{
  static QTextStream s(stdout);
  return s;
}

QTextStream & Err()
{
  static QTextStream s(stderr);
  return s;
}

/// 打印完整用法。无子命令、help、-h、--help 以及未知命令都会走到这里。
void PrintHelp()
{
  Out() << QStringLiteral(
      R"(stayon-host — Stayon 联调客户端（笔记本）

用法
  stayon-host [--json] [-t <token>] [-m <名字或ip>] <命令> [参数...]

车上跑的是 stayon-sliver（托盘、hello、TLS 控制口）。
默认 cmake/make 是 Release，只走局域网广播。

全局选项
  -m, --machine <名字或ip>
      目标机器。可省略：网上只有一台时自动选中；多台必须指定。
      认机器名或局域网 IPv4。写成 ip 时直接连 TLS，不再等 hello。
  -t, --token <token>
      Bearer token。wake / sleep / recipe / config 必填。
      也可设环境变量 STAYON_TOKEN。
      token 在车上设置窗，或 ~/.config/stayon/stayon.json。
  --json
      ls 打 JSON 数组；其它命令打 TLS 原始响应体。
  -h, --help
      打印本说明（与 help 相同）。无子命令时也打印，退出码 2。

命令
  ls
      听 UDP :16999 上的 stayon.hello，列出机器名、ip、mode、
      api 口。约等 4 秒。不需要 token。discover 是同义命令。

  status [name]
      GET /v1/status。公开精简状态，不需要 token。
      name 可省略，规则同 -m。

  wake [name]
      POST /v1/mode/wake。把车上从休眠唤起。需要 token。

  sleep [name]
      POST /v1/mode/sleep。停掉本会话配方并休眠。需要 token。

  recipe ls [name]
      GET /v1/recipes。列出白名单配方。需要 token。
  recipe start|stop|restart <id> [name]
      POST /v1/recipes/<id>/<动作>。只接受配置里的配方 id。
      需要 token。休眠态不能 start。

  config get [name]
      GET /v1/config。需要 token。
  config set-name <新名> [name]
      PUT /v1/config，改车上机器名（hello 里的 machine）。
      需要 token。

  help
      打印本说明。退出码 0。

发现与控制口
  发现：UDP 255.255.255.255:16999，包 kind=stayon.hello /
  stayon.who。
  控制：TCP TLS :16080。自签证书，本客户端不做校验。
  与 OmniScope 的 15999 / 15000 无关。

目标选择顺序
  1. -m / --machine
  2. 命令后的 [name]
  3. 发现列表恰好一台（否则报错，要求 -m）

例子
  stayon-host ls
  stayon-host status -m nuc
  stayon-host --json ls
  stayon-host wake -m nuc -t <token>
  stayon-host sleep -m nuc -t "$STAYON_TOKEN"
  stayon-host recipe ls
  stayon-host recipe start aim
  stayon-host config get
  stayon-host config set-name nuc-sentry

退出码
  0  成功
  1  发现或连接失败
  2  用法错误
)");
#ifdef STAYON_LOOPBACK
  Out() << QStringLiteral(
      R"(
本机构建（Debug）
  cmake -DCMAKE_BUILD_TYPE=Debug ..
  hello 会额外单播 127.0.0.1；无外网卡时宣告 ip 为 127.0.0.1。
  stayon-host 认 localhost / 127.0.0.1。Release 没有这些。
  例：先开 stayon-sliver，再 stayon-host ls
      stayon-host status 127.0.0.1
      stayon-host wake -m 127.0.0.1 -t <token>
)");
#endif
}

/// 本机回环名或 127.0.0.0/8。Release 拒绝以此为联调目标。
bool IsLoopbackTarget(const QString & s)
{
  if (s.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) {
    return true;
  }
  QHostAddress addr;
  return addr.setAddress(s) && addr.isLoopback();
}

/// 可直接当 TLS 目标的 IPv4。Release 排除回环；Debug 才认 localhost。
bool LooksLikeIpv4(const QString & s)
{
#ifdef STAYON_LOOPBACK
  if (IsLoopbackTarget(s)) return true;
#endif
  QHostAddress addr;
  return addr.setAddress(s) &&
         addr.protocol() == QAbstractSocket::IPv4Protocol &&
         !addr.isLoopback();
}

QString CanonicalIp(const QString & s)
{
  return s.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0
             ? QStringLiteral("127.0.0.1")
             : s;
}

struct Hello
{
  QString machine;
  QString ip;
  QString mode;
  quint16 api = kDefaultApi;
};

struct Opts
{
  bool json = false;
  QByteArray token;
  QString machine;
  QStringList rest;
};

Opts ParseOpts(const QStringList & args)
{
  Opts o;
  for (int i = 1; i < args.size(); ++i) {
    const QString & a = args[i];
    if (a == QLatin1String("--json")) {
      o.json = true;
    } else if ((a == QLatin1String("-t") || a == QLatin1String("--token")) &&
               i + 1 < args.size()) {
      o.token = args[++i].toUtf8();
    } else if ((a == QLatin1String("-m") || a == QLatin1String("--machine")) &&
               i + 1 < args.size()) {
      o.machine = args[++i];
    } else {
      o.rest.push_back(a);
    }
  }
  if (o.token.isEmpty()) o.token = qgetenv("STAYON_TOKEN");
  return o;
}

QList<Hello> Discover(int timeout_ms)
{
  QUdpSocket sock;
  sock.bind(QHostAddress::AnyIPv4, kHelloPort,
            QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
  const QByteArray who = "{\"v\":1,\"kind\":\"stayon.who\"}";
  sock.writeDatagram(who, QHostAddress::Broadcast, kHelloPort);
#ifdef STAYON_LOOPBACK
  sock.writeDatagram(who, QHostAddress::LocalHost, kHelloPort);
#endif

  QHash<QString, Hello> found;
  QObject::connect(&sock, &QUdpSocket::readyRead, &sock, [&]() {
    while (sock.hasPendingDatagrams()) {
      QByteArray buf;
      buf.resize(static_cast<int>(sock.pendingDatagramSize()));
      sock.readDatagram(buf.data(), buf.size());
      const QJsonObject o = QJsonDocument::fromJson(buf).object();
      if (o.value("kind").toString() != QLatin1String("stayon.hello")) continue;
      Hello h;
      h.machine = o.value("machine").toString();
      h.ip = o.value("ip").toString();
      h.mode = o.value("mode").toString();
      h.api = static_cast<quint16>(o.value("api").toInt(kDefaultApi));
      if (h.machine.isEmpty() || h.ip.isEmpty() ||
          h.ip == QLatin1String("0.0.0.0")) {
        continue;
      }
#ifndef STAYON_LOOPBACK
      if (IsLoopbackTarget(h.ip)) continue;
#endif
      found.insert(h.machine, h);
    }
  });

  QEventLoop loop;
  QTimer::singleShot(timeout_ms, &loop, &QEventLoop::quit);
  loop.exec();
  return found.values();
}

Hello * FindHello(QList<Hello> * list, const QString & key)
{
  const QString want = CanonicalIp(key);
  for (Hello & h : *list) {
    if (h.machine == key || h.ip == key || h.ip == want) return &h;
  }
  return nullptr;
}

bool Resolve(const Opts & opts, const QString & positional, Hello * out,
             QString * error)
{
  QString key = opts.machine;
  if (key.isEmpty()) key = positional;
#ifndef STAYON_LOOPBACK
  if (!key.isEmpty() && IsLoopbackTarget(key)) {
    if (error) {
      *error = QStringLiteral(
          "回环联调仅 Debug 可用：cmake -DCMAKE_BUILD_TYPE=Debug ..");
    }
    return false;
  }
#endif
  if (key.isEmpty()) {
    QList<Hello> list = Discover(kDiscoverMs);
    if (list.isEmpty()) {
      if (error) *error = QStringLiteral("未发现 Stayon 机器，请指定 -m");
      return false;
    }
    if (list.size() > 1) {
      if (error) *error = QStringLiteral("发现多台，请用 -m 指定");
      return false;
    }
    *out = list.front();
    return true;
  }
  if (LooksLikeIpv4(key)) {
    out->ip = CanonicalIp(key);
    out->machine = key;
    out->api = kDefaultApi;
    return true;
  }
  QList<Hello> list = Discover(kDiscoverMs);
  Hello * hit = FindHello(&list, key);
  if (!hit) {
    if (error) *error = QStringLiteral("未发现机器 ") + key;
    return false;
  }
  *out = *hit;
  return true;
}

QByteArray TlsHttp(const QString & ip, quint16 port, const QByteArray & method,
                   const QByteArray & path, const QByteArray & token,
                   const QByteArray & body, QString * error)
{
  QSslSocket sock;
  QObject::connect(
      &sock, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors),
      [&sock](const QList<QSslError> &) { sock.ignoreSslErrors(); });
  sock.connectToHostEncrypted(ip, port);
  if (!sock.waitForEncrypted(kTlsMs)) {
    if (error) *error = sock.errorString();
    return {};
  }
  QByteArray req = method + " " + path + " HTTP/1.1\r\nHost: " + ip.toUtf8() +
                   "\r\nConnection: close\r\n";
  if (!token.isEmpty()) req += "Authorization: Bearer " + token + "\r\n";
  if (!body.isEmpty()) {
    req += "Content-Type: application/json\r\n";
  }
  req += "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n";
  req += body;
  sock.write(req);
  sock.waitForBytesWritten(kTlsMs);
  QByteArray raw;
  while (sock.waitForReadyRead(kTlsMs)) raw += sock.readAll();
  raw += sock.readAll();
  const int sep = raw.indexOf("\r\n\r\n");
  if (sep < 0) {
    if (error) *error = QStringLiteral("无 HTTP 响应");
    return {};
  }
  return raw.mid(sep + 4);
}

int PrintBody(const Opts & opts, const QByteArray & body, const QString & err)
{
  if (body.isEmpty() && !err.isEmpty()) {
    Err() << err << "\n";
    return 1;
  }
  Out() << QString::fromUtf8(body) << "\n";
  Q_UNUSED(opts);
  return 0;
}

int Call(const Opts & opts, const QString & positional, const QByteArray & method,
         const QByteArray & path, const QByteArray & body, bool need_token)
{
  if (need_token && opts.token.isEmpty()) {
    Err() << QStringLiteral("需要 -t 或 STAYON_TOKEN\n");
    return 2;
  }
  Hello h;
  QString err;
  if (!Resolve(opts, positional, &h, &err)) {
    Err() << err << "\n";
    return 1;
  }
  const QByteArray resp =
      TlsHttp(h.ip, h.api, method, path, opts.token, body, &err);
  return PrintBody(opts, resp, err);
}

int CmdLs(const Opts & opts)
{
  const QList<Hello> list = Discover(kDiscoverMs);
  if (list.isEmpty()) {
    Err() << QStringLiteral("未听到 stayon.hello\n");
    return 1;
  }
  if (opts.json) {
    QJsonArray arr;
    for (const Hello & h : list) {
      QJsonObject o;
      o.insert("machine", h.machine);
      o.insert("ip", h.ip);
      o.insert("mode", h.mode);
      o.insert("api", h.api);
      arr.push_back(o);
    }
    Out() << QJsonDocument(arr).toJson(QJsonDocument::Compact) << "\n";
    return 0;
  }
  for (const Hello & h : list) {
    Out() << h.machine << "  " << h.ip << "  mode=" << h.mode
          << "  api=" << h.api << "\n";
  }
  return 0;
}

}  // namespace

int RunCli(const QStringList & args)
{
  const Opts opts = ParseOpts(args);
  if (opts.rest.isEmpty() || opts.rest[0] == QLatin1String("help") ||
      opts.rest[0] == QLatin1String("-h") ||
      opts.rest[0] == QLatin1String("--help")) {
    PrintHelp();
    return opts.rest.isEmpty() ? 2 : 0;
  }
  const QString cmd = opts.rest[0];
  if (cmd == QLatin1String("ls") || cmd == QLatin1String("discover")) {
    return CmdLs(opts);
  }
  if (cmd == QLatin1String("status")) {
    const QString name = opts.rest.size() > 1 ? opts.rest[1] : QString();
    return Call(opts, name, "GET", "/v1/status", {}, false);
  }
  if (cmd == QLatin1String("wake")) {
    const QString name = opts.rest.size() > 1 ? opts.rest[1] : QString();
    return Call(opts, name, "POST", "/v1/mode/wake", {}, true);
  }
  if (cmd == QLatin1String("sleep")) {
    const QString name = opts.rest.size() > 1 ? opts.rest[1] : QString();
    return Call(opts, name, "POST", "/v1/mode/sleep", {}, true);
  }
  if (cmd == QLatin1String("recipe")) {
    if (opts.rest.size() < 2) {
      Err() << QStringLiteral("stayon-host recipe ls|start|stop|restart\n");
      return 2;
    }
    const QString sub = opts.rest[1];
    if (sub == QLatin1String("ls")) {
      const QString name = opts.rest.size() > 2 ? opts.rest[2] : QString();
      return Call(opts, name, "GET", "/v1/recipes", {}, true);
    }
    if (opts.rest.size() < 3) {
      Err() << QStringLiteral("需要配方 id\n");
      return 2;
    }
    const QString id = opts.rest[2];
    const QString name = opts.rest.size() > 3 ? opts.rest[3] : QString();
    QByteArray action;
    if (sub == QLatin1String("start")) action = "start";
    else if (sub == QLatin1String("stop")) action = "stop";
    else if (sub == QLatin1String("restart")) action = "restart";
    else {
      Err() << QStringLiteral("未知 recipe 动作\n");
      return 2;
    }
    const QByteArray path = "/v1/recipes/" + id.toUtf8() + "/" + action;
    return Call(opts, name, "POST", path, {}, true);
  }
  if (cmd == QLatin1String("config")) {
    if (opts.rest.size() < 2) {
      Err() << QStringLiteral("stayon-host config get|set-name\n");
      return 2;
    }
    const QString sub = opts.rest[1];
    if (sub == QLatin1String("get")) {
      const QString name = opts.rest.size() > 2 ? opts.rest[2] : QString();
      return Call(opts, name, "GET", "/v1/config", {}, true);
    }
    if (sub == QLatin1String("set-name")) {
      if (opts.rest.size() < 3) {
        Err() << QStringLiteral("需要新机器名\n");
        return 2;
      }
      const QString neu = opts.rest[2];
      const QString name = opts.rest.size() > 3 ? opts.rest[3] : QString();
      QJsonObject o;
      o.insert("machine", neu);
      return Call(opts, name, "PUT", "/v1/config",
                  QJsonDocument(o).toJson(QJsonDocument::Compact), true);
    }
    Err() << QStringLiteral("未知 config 动作\n");
    return 2;
  }
  Err() << QStringLiteral("未知命令 ") << cmd << "\n";
  PrintHelp();
  return 2;
}

}  // namespace stayon
