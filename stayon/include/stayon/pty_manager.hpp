#ifndef STAYON_PTY_MANAGER_HPP_
#define STAYON_PTY_MANAGER_HPP_

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

class QSocketNotifier;

namespace stayon
{

struct PtySessionInfo
{
  QString id;
  QString cwd;
  int cols = 120;
  int rows = 40;
  int pid = -1;
  bool alive = false;
  int exit_code = 0;
};

/// 持久 PTY 会话管理器（Linux openpty/forkpty）。
/// 上限 8 个并发会话，单会话 256 KB 环形输出缓存，断开不发 SIGHUP。
class PtyManager : public QObject
{
  Q_OBJECT

public:
  static constexpr int kMaxSessions = 8;
  static constexpr int kRingBufferBytes = 256 * 1024;

  explicit PtyManager(QObject * parent = nullptr);
  ~PtyManager() override;

  /// 创建新 PTY 会话。超限返回空串且 error 非空。
  QString CreateSession(int cols, int rows, const QString & cwd, QString * error);
  bool RemoveSession(const QString & id);
  bool Exists(const QString & id) const;
  QVector<PtySessionInfo> ListSessions() const;
  int ActiveCount() const;

  bool WriteInput(const QString & id, const QByteArray & data);
  bool Resize(const QString & id, int cols, int rows);
  QByteArray ReplayBuffer(const QString & id) const;
  bool IsAlive(const QString & id) const;
  int ExitCode(const QString & id) const;

signals:
  void sessionOutput(const QString & id, const QByteArray & data);
  void sessionExited(const QString & id, int exit_code);
  void sessionsChanged();

private slots:
  void OnChildPoll();

private:
  struct Session
  {
    QString id;
    QString cwd;
    int master_fd = -1;
    int pid = -1;
    int cols = 120;
    int rows = 40;
    bool alive = false;
    int exit_code = 0;
    QByteArray ring;
    QSocketNotifier * notifier = nullptr;
  };

  QString GenerateId() const;
  void AppendRing(Session & s, const QByteArray & chunk);
  void OnMasterReadable(const QString & id);
  void CleanupSession(Session & s, bool kill_child);

  QHash<QString, Session> sessions_;
};

}  // namespace stayon

#endif  // STAYON_PTY_MANAGER_HPP_
