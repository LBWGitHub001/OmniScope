#ifndef STAYON_CONTROL_SERVER_HPP_
#define STAYON_CONTROL_SERVER_HPP_

#include <QByteArray>
#include <QHash>
#include <QTcpServer>

class QTcpSocket;

namespace stayon
{

class Core;

/// HTTP/1.1 REST 控制面（TCP api_port, 默认 16080）。
/// 仅接受回环与 RFC1918 私有网段来源。
class ControlServer : public QTcpServer
{
  Q_OBJECT

public:
  explicit ControlServer(Core * core, QObject * parent = nullptr);

  bool Start();
  void Stop();
  QString error() const { return error_; }

  static bool LoadParamBinding(const QString & binding_path, QString * target,
                               QString * templ, QString * checker,
                               QString * backup_dir, QString * error);
  static bool AcquireLock(const QString & target_path, int * lock_fd,
                          QString * error);
  static void ReleaseLock(int lock_fd);
  static QByteArray RunParamChecker(const QString & checker,
                                    const QStringList & args, int * status);

protected:
  void incomingConnection(qintptr fd) override;

private:
  void OnReadyRead(QTcpSocket * sock);
  void OnDisconnected(QTcpSocket * sock);
  void HandleRequest(QTcpSocket * sock, const QByteArray & method,
                     const QString & path, const QByteArray & body);
  QByteArray Route(const QByteArray & method, const QString & path,
                   const QByteArray & body, int * status);

  Core * core_;
  QString error_;
  QHash<QTcpSocket *, QByteArray> buffers_;
};

}  // namespace stayon

#endif  // STAYON_CONTROL_SERVER_HPP_
