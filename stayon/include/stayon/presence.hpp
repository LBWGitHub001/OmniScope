#ifndef STAYON_PRESENCE_HPP_
#define STAYON_PRESENCE_HPP_

#include "stayon/config.hpp"

#include <QObject>
#include <QUdpSocket>

class QTimer;

namespace stayon
{

class Core;

/// 周期性 UDP 广播 stayon.hello（含各物理网卡子网广播与本机回环），并应答 stayon.who。
class Presence : public QObject
{
  Q_OBJECT

public:
  explicit Presence(Core * core, QObject * parent = nullptr);

  bool Start();
  void Stop();

private slots:
  void OnTick();
  void OnReadyRead();

private:
  QByteArray MakeHello(const QString & ip_override = QString()) const;
  QString LocalIpv4() const;
  void SendTo(const QHostAddress & addr, quint16 port, const QByteArray & payload);

  Core * core_;
  QUdpSocket sock_;
  QTimer * timer_ = nullptr;
};

}  // namespace stayon

#endif  // STAYON_PRESENCE_HPP_
