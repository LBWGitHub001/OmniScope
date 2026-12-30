#ifndef STAYON_WS_SERVER_HPP_
#define STAYON_WS_SERVER_HPP_

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QTcpServer>

class QTcpSocket;

namespace stayon
{

class PtyManager;

/// 基于 QTcpServer 的轻量 RFC 6455 WebSocket 服务端，承载 WS /v1/pty/{id}/ws。
/// Binary 帧传输 PTY 字节流，Text 帧传输 JSON 控制消息，单帧上限 64 KB。
class WsServer : public QTcpServer
{
  Q_OBJECT

public:
  static constexpr quint64 kMaxFrameBytes = 64 * 1024;

  explicit WsServer(PtyManager * pty, quint16 port, QObject * parent = nullptr);

  bool Start();
  void Stop();
  QString error() const { return error_; }
  int ConnectedClients() const { return clients_.size(); }

signals:
  void clientsChanged(int count);

protected:
  void incomingConnection(qintptr fd) override;

private:
  struct Client
  {
    QTcpSocket * sock = nullptr;
    QString session_id;
    bool upgraded = false;
    QByteArray rx;
  };

  void OnReadyRead(QTcpSocket * sock);
  void OnDisconnected(QTcpSocket * sock);
  bool HandleHandshake(Client & c);
  void HandleFrames(Client & c);
  void SendFrame(QTcpSocket * sock, quint8 opcode, const QByteArray & payload);
  void OnPtyOutput(const QString & id, const QByteArray & data);
  void OnPtyExited(const QString & id, int exit_code);

  PtyManager * pty_;
  quint16 port_;
  QString error_;
  QHash<QTcpSocket *, Client> clients_;
};

}  // namespace stayon

#endif  // STAYON_WS_SERVER_HPP_
