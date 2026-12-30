#include "stayon/presence.hpp"

#include "stayon/core.hpp"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAddressEntry>
#include <QNetworkInterface>
#include <QTimer>
#include <algorithm>
#include <sys/socket.h>

namespace stayon
{
namespace
{

bool IsVirtualIface(const QString & name)
{
  return name.startsWith(QLatin1String("docker")) ||
         name.startsWith(QLatin1String("br-")) ||
         name.startsWith(QLatin1String("veth")) ||
         name.startsWith(QLatin1String("virbr")) ||
         name == QLatin1String("lo");
}

}  // namespace

Presence::Presence(Core * core, QObject * parent)
    : QObject(parent), core_(core)
{
}

bool Presence::Start()
{
  const quint16 port = core_->config()->hello_port();
  if (!sock_.bind(QHostAddress::AnyIPv4, port,
                  QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
    return false;
  }
  // 显式开启 SO_BROADCAST，确保 Linux/多网卡环境下广播包能发出。
  const int on = 1;
  ::setsockopt(static_cast<int>(sock_.socketDescriptor()), SOL_SOCKET,
               SO_BROADCAST, &on, sizeof(on));

  connect(&sock_, &QUdpSocket::readyRead, this, &Presence::OnReadyRead);

  timer_ = new QTimer(this);
  const double hz = core_->config()->hello_hz() > 0.0
                        ? core_->config()->hello_hz()
                        : 0.5;
  const int ms = std::max(200, static_cast<int>(1000.0 / hz));
  timer_->setInterval(ms);
  connect(timer_, &QTimer::timeout, this, &Presence::OnTick);
  timer_->start();
  OnTick();
  return true;
}

void Presence::Stop()
{
  if (timer_) timer_->stop();
  sock_.close();
}

void Presence::OnTick()
{
  const quint16 port = core_->config()->hello_port();
  // 遍历所有活跃物理网卡，逐个发送子网定向广播（避免多网卡默认路由发错）。
  for (const QNetworkInterface & iface : QNetworkInterface::allInterfaces()) {
    if (!iface.flags().testFlag(QNetworkInterface::IsUp) ||
        !iface.flags().testFlag(QNetworkInterface::IsRunning) ||
        iface.flags().testFlag(QNetworkInterface::IsLoopBack) ||
        IsVirtualIface(iface.name())) {
      continue;
    }
    for (const QNetworkAddressEntry & entry : iface.addressEntries()) {
      const QHostAddress ip = entry.ip();
      if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback()) {
        continue;
      }
      const QHostAddress bcast = entry.broadcast();
      if (!bcast.isNull()) {
        SendTo(bcast, port, MakeHello(ip.toString()));
      }
    }
  }
  const QByteArray payload = MakeHello();
  SendTo(QHostAddress::Broadcast, port, payload);
  SendTo(QHostAddress::LocalHost, port, payload);
}

void Presence::OnReadyRead()
{
  while (sock_.hasPendingDatagrams()) {
    QByteArray buf;
    buf.resize(static_cast<int>(sock_.pendingDatagramSize()));
    QHostAddress from;
    quint16 from_port = 0;
    sock_.readDatagram(buf.data(), buf.size(), &from, &from_port);
    const QJsonObject o = QJsonDocument::fromJson(buf).object();
    if (o.value("kind").toString() == QLatin1String("stayon.who")) {
      SendTo(from, from_port, MakeHello());
    }
  }
}

QByteArray Presence::MakeHello(const QString & ip_override) const
{
  QJsonObject o;
  o.insert("v", 2);
  o.insert("kind", QStringLiteral("stayon.hello"));
  o.insert("machine", core_->config()->machine());
  o.insert("ip", ip_override.isEmpty() ? LocalIpv4() : ip_override);
  o.insert("api", static_cast<int>(core_->config()->api_port()));
  o.insert("ws", static_cast<int>(core_->config()->ws_port()));
  o.insert("ts", static_cast<qint64>(QDateTime::currentSecsSinceEpoch()));
  return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QString Presence::LocalIpv4() const
{
  QString fallback;
  for (const QNetworkInterface & iface : QNetworkInterface::allInterfaces()) {
    if (!iface.flags().testFlag(QNetworkInterface::IsUp) ||
        !iface.flags().testFlag(QNetworkInterface::IsRunning) ||
        iface.flags().testFlag(QNetworkInterface::IsLoopBack)) {
      continue;
    }
    const bool virt = IsVirtualIface(iface.name());
    for (const QNetworkAddressEntry & entry : iface.addressEntries()) {
      const QHostAddress ip = entry.ip();
      if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback()) {
        continue;
      }
      if (!virt) return ip.toString();
      if (fallback.isEmpty()) fallback = ip.toString();
    }
  }
  return fallback.isEmpty() ? QStringLiteral("127.0.0.1") : fallback;
}

void Presence::SendTo(const QHostAddress & addr, quint16 port,
                      const QByteArray & payload)
{
  sock_.writeDatagram(payload, addr, port);
}

}  // namespace stayon
