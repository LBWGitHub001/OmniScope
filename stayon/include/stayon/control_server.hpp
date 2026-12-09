#ifndef STAYON_CONTROL_SERVER_HPP_
#define STAYON_CONTROL_SERVER_HPP_

#include <QByteArray>
#include <QSslCertificate>
#include <QSslKey>
#include <QTcpServer>

class QSslSocket;

namespace stayon
{

class Core;

/// Host → NUC 的 TLS HTTP 控制面。无 token 只给公开状态。
class ControlServer : public QTcpServer
{
  Q_OBJECT

public:
  explicit ControlServer(Core * core, QObject * parent = nullptr);

  /// 加载证书并监听 api_port。
  bool Start();
  void Stop();

  QString error() const { return error_; }

protected:
  void incomingConnection(qintptr fd) override;

private:
  void OnEncrypted();
  void OnReadyRead();
  void Handle(QSslSocket * sock, const QByteArray & raw);
  QByteArray Route(const QByteArray & method, const QString & path,
                   const QByteArray & body, bool authed, int * status);

  Core * core_;
  QSslCertificate cert_;
  QSslKey key_;
  QString error_;
};

}  // namespace stayon

#endif  // STAYON_CONTROL_SERVER_HPP_
