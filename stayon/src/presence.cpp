#include "stayon/presence.hpp"

#include "stayon/core.hpp"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QTimer>

namespace stayon
{

Presence::Presence(Core * core, QObject * parent)
    : QObject(parent), core_(core)
{
}

bool Presence::Start()
{
  const quint16 port = core_->config()->hello_port();
  // ShareAddress：本机其它进程若误占 16999 也不要把值守整个拖死。
  const bool ok = sock_.bind(QHostAddress::AnyIPv4, port,
                             QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
  if (!ok) return false;
  connect(&sock_, &QUdpSocket::readyRead, this, &Presence::OnReadyRead);
  timer_ = new QTimer(this);
  const int ms = static_cast<int>(1000.0 / core_->config()->hello_hz());
  timer_->setInterval(ms < 500 ? 2000 : ms);
  connect(timer_, &QTimer::timeout, this, &Presence::OnTick);
  timer_->start();
#ifdef STAYON_LOOPBACK
  core_->Log(QStringLiteral("hello 已开始广播 :%1（含回环）").arg(port));
#else
  core_->Log(QStringLiteral("hello 已开始广播 :%1").arg(port));
#endif
  OnTick();
  return true;
}

void Presence::Stop()
{
  if (timer_) timer_->stop();
  sock_.close();
}

QString Presence::LocalIpv4() const
{
  const auto ifaces = QNetworkInterface::allInterfaces();
  for (const QNetworkInterface & iface : ifaces) {
    if (!(iface.flags() & QNetworkInterface::IsUp) ||
        !(iface.flags() & QNetworkInterface::IsRunning) ||
        (iface.flags() & QNetworkInterface::IsLoopBack)) {
      continue;
    }
    for (const QNetworkAddressEntry & e : iface.addressEntries()) {
      const QHostAddress ip = e.ip();
      if (ip.protocol() == QAbstractSocket::IPv4Protocol && !ip.isLoopback()) {
        return ip.toString();
      }
    }
  }
#ifdef STAYON_LOOPBACK
  // Debug：无外网卡时宣告回环，本机 stayon-host 才能对上。
  return QStringLiteral("127.0.0.1");
#else
  return {};
#endif
}

QByteArray Presence::MakeHello() const
{
  QJsonObject o;
  o.insert("v", 1);
  o.insert("kind", QStringLiteral("stayon.hello"));
  o.insert("machine", core_->config()->machine());
  o.insert("ip", LocalIpv4());
  o.insert("api", static_cast<int>(core_->config()->api_port()));
  o.insert("tls", true);
  o.insert("mode", ModeName(core_->mode()));
  o.insert("ts", static_cast<qint64>(QDateTime::currentSecsSinceEpoch()));
  return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

void Presence::SendTo(const QHostAddress & addr, quint16 port,
                      const QByteArray & payload)
{
  sock_.writeDatagram(payload, addr, port);
}

void Presence::OnTick()
{
  const QByteArray hello = MakeHello();
  const quint16 port = core_->config()->hello_port();
  SendTo(QHostAddress::Broadcast, port, hello);
#ifdef STAYON_LOOPBACK
  SendTo(QHostAddress::LocalHost, port, hello);
#endif
}

void Presence::OnReadyRead()
{
  while (sock_.hasPendingDatagrams()) {
    QByteArray buf;
    buf.resize(static_cast<int>(sock_.pendingDatagramSize()));
    QHostAddress from;
    quint16 port = 0;
    sock_.readDatagram(buf.data(), buf.size(), &from, &port);
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(buf, &err);
    if (!doc.isObject()) continue;
    const QString kind = doc.object().value("kind").toString();
    if (kind == QLatin1String("stayon.who")) {
      SendTo(from, port, MakeHello());
      core_->Log(QStringLiteral("应答 who ← ") + from.toString());
    }
  }
}

}  // namespace stayon
