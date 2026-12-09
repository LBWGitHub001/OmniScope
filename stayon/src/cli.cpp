#include "stayon/cli.hpp"

#include <QEventLoop>
#include <QHash>
#include <QHostAddress>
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

void PrintHelp()
{
  Out() << QStringLiteral(
      "Stayon Host 客户端\n"
      "  stayon discover              听 hello 约 4 秒\n"
      "  stayon status <ip|name>      GET /v1/status\n"
      "  stayon wake <ip|name>        POST /v1/mode/wake\n"
      "  stayon sleep <ip|name>       POST /v1/mode/sleep\n"
      "  stayon help\n"
      "\n"
      "token：-t 或环境变量 STAYON_TOKEN。自签证书不做校验。\n"
      "无参数启动车上托盘应用。\n");
}

bool LooksLikeIpv4(const QString & s)
{
  QHostAddress addr;
  return addr.setAddress(s) && addr.protocol() == QAbstractSocket::IPv4Protocol;
}

struct Hello
{
  QString machine;
  QString ip;
  QString mode;
  quint16 api = kDefaultApi;
};

QList<Hello> Discover(int timeout_ms)
{
  QUdpSocket sock;
  sock.bind(QHostAddress::AnyIPv4, kHelloPort,
            QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
  const QByteArray who = "{\"v\":1,\"kind\":\"stayon.who\"}";
  sock.writeDatagram(who, QHostAddress::Broadcast, kHelloPort);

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
      if (h.machine.isEmpty() || h.ip.isEmpty()) continue;
      found.insert(h.machine, h);
    }
  });

  QEventLoop loop;
  QTimer::singleShot(timeout_ms, &loop, &QEventLoop::quit);
  loop.exec();
  return found.values();
}

Hello * Find(QList<Hello> * list, const QString & key)
{
  for (Hello & h : *list) {
    if (h.machine == key || h.ip == key) return &h;
  }
  return nullptr;
}

/// 忽略自签证书，发一发 HTTP/1.1 请求。
QByteArray TlsHttp(const QString & ip, quint16 port, const QByteArray & method,
                   const QByteArray & path, const QByteArray & token,
                   QString * error)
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
  req += "Content-Length: 0\r\n\r\n";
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

QByteArray TokenFrom(const QStringList & args)
{
  for (int i = 0; i < args.size() - 1; ++i) {
    if (args[i] == QLatin1String("-t") || args[i] == QLatin1String("--token")) {
      return args[i + 1].toUtf8();
    }
  }
  return qgetenv("STAYON_TOKEN");
}

QString TargetFrom(const QStringList & args)
{
  for (int i = 2; i < args.size(); ++i) {
    if (args[i] == QLatin1String("-t") || args[i] == QLatin1String("--token")) {
      ++i;
      continue;
    }
    return args[i];
  }
  return {};
}

bool Resolve(const QString & key, Hello * out, QString * error)
{
  if (LooksLikeIpv4(key)) {
    out->ip = key;
    out->machine = key;
    out->api = kDefaultApi;
    return true;
  }
  QList<Hello> list = Discover(kDiscoverMs);
  Hello * hit = Find(&list, key);
  if (!hit) {
    if (error) *error = QStringLiteral("未发现机器 ") + key;
    return false;
  }
  *out = *hit;
  return true;
}

int CmdDiscover()
{
  const QList<Hello> list = Discover(kDiscoverMs);
  if (list.isEmpty()) {
    Err() << QStringLiteral("未听到 stayon.hello\n");
    return 1;
  }
  for (const Hello & h : list) {
    Out() << h.machine << "  " << h.ip << "  mode=" << h.mode
          << "  api=" << h.api << "\n";
  }
  return 0;
}

int CmdHttp(const QString & cmd, const QStringList & args)
{
  const QString target = TargetFrom(args);
  if (target.isEmpty()) {
    Err() << QStringLiteral("需要 <ip|name>\n");
    return 2;
  }
  Hello h;
  QString err;
  if (!Resolve(target, &h, &err)) {
    Err() << err << "\n";
    return 1;
  }
  QByteArray method = "GET";
  QByteArray path = "/v1/status";
  QByteArray token;
  if (cmd == QLatin1String("wake")) {
    method = "POST";
    path = "/v1/mode/wake";
    token = TokenFrom(args);
  } else if (cmd == QLatin1String("sleep")) {
    method = "POST";
    path = "/v1/mode/sleep";
    token = TokenFrom(args);
  } else {
    token = TokenFrom(args);
  }
  const QByteArray body = TlsHttp(h.ip, h.api, method, path, token, &err);
  if (body.isEmpty() && !err.isEmpty()) {
    Err() << err << "\n";
    return 1;
  }
  Out() << QString::fromUtf8(body) << "\n";
  return 0;
}

}  // namespace

int RunCli(const QStringList & args)
{
  if (args.size() < 2) {
    PrintHelp();
    return 2;
  }
  const QString cmd = args[1];
  if (cmd == QLatin1String("help") || cmd == QLatin1String("-h") ||
      cmd == QLatin1String("--help")) {
    PrintHelp();
    return 0;
  }
  if (cmd == QLatin1String("discover")) return CmdDiscover();
  if (cmd == QLatin1String("status") || cmd == QLatin1String("wake") ||
      cmd == QLatin1String("sleep")) {
    return CmdHttp(cmd, args);
  }
  Err() << QStringLiteral("未知命令 ") << cmd << "\n";
  PrintHelp();
  return 2;
}

}  // namespace stayon
