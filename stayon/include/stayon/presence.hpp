#ifndef STAYON_PRESENCE_HPP_
#define STAYON_PRESENCE_HPP_

#include "stayon/config.hpp"

#include <QObject>
#include <QUdpSocket>

class QTimer;

namespace stayon
{

class Core;

/// 0.5 Hz 局域网 hello，并应答 stayon.who。明文，不当控制面。
/// Debug（`STAYON_LOOPBACK`）才会把 hello 单播到 127.0.0.1。
class Presence : public QObject
{
  Q_OBJECT

public:
  explicit Presence(Core * core, QObject * parent = nullptr);

  /// 绑定 hello 口并开始周期广播。
  bool Start();
  void Stop();

private slots:
  void OnTick();
  void OnReadyRead();

private:
  QByteArray MakeHello() const;
  QString LocalIpv4() const;
  void SendTo(const QHostAddress & addr, quint16 port, const QByteArray & payload);

  Core * core_;
  QUdpSocket sock_;
  QTimer * timer_ = nullptr;
};

}  // namespace stayon

#endif  // STAYON_PRESENCE_HPP_
