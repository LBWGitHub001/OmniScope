#include "stayon/presence.hpp"

#include "stayon/core.hpp"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAddressEntry>
#include <QNetworkInterface>
#include <QTimer>
#include <algorithm>

namespace stayon
{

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
  const QByteArray payload = MakeHello();
  const quint16 port = core_->config()->hello_port();
  SendTo(QHostAddress::Broadcast, port, payload);
  // 始终向本机回环发送 hello，便于同机 OmniScope/host 发现。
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

QByteArray Presence::MakeHello() const
{
  QJsonObject o;
  o.insert("v", 2);
  o.insert("kind", QStringLiteral("stayon.hello"));
  o.insert("machine", core_->config()->machine());
  o.insert("ip", LocalIpv4());
  o.insert("api", static_cast<int>(core_->config()->api_port()));
  o.insert("ws", static_cast<int>(core_->config()->ws_port()));
  o.insert("ts", static_cast<qint64>(QDateTime::currentSecsSinceEpoch()));
  return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QString Presence::LocalIpv4() const
{
  for (const QNetworkInterface & iface : QNetworkInterface::allInterfaces()) {
    if (!iface.flags().testFlag(QNetworkInterface::IsUp) ||
        !iface.flags().testFlag(QNetworkInterface::IsRunning) ||
        iface.flags().testFlag(QNetworkInterface::IsLoopBack)) {
      continue;
    }
    for (const QNetworkAddressEntry & entry : iface.addressEntries()) {
      const QHostAddress ip = entry.ip();
      if (ip.protocol() == QAbstractSocket::IPv4Protocol && !ip.isLoopback()) {
        return ip.toString();
      }
    }
  }
  return QStringLiteral("127.0.0.1");
}

void Presence::SendTo(const QHostAddress & addr, quint16 port,
                      const QByteArray & payload)
{
  sock_.writeDatagram(payload, addr, port);
}

}  // namespace stayon
