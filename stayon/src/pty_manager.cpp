#include "stayon/pty_manager.hpp"

#include <QDir>
#include <QRandomGenerator>
#include <QSocketNotifier>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace stayon
{

PtyManager::PtyManager(QObject * parent) : QObject(parent)
{
  auto * poll = new QTimer(this);
  poll->setInterval(250);
  connect(poll, &QTimer::timeout, this, &PtyManager::OnChildPoll);
  poll->start();
}

PtyManager::~PtyManager()
{
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
    CleanupSession(it.value(), true);
  }
  sessions_.clear();
}

QString PtyManager::GenerateId() const
{
  for (int attempt = 0; attempt < 16; ++attempt) {
    const quint32 val = QRandomGenerator::global()->generate();
    const QString id = QString::number(val, 16).rightJustified(8, QLatin1Char('0'));
    if (!sessions_.contains(id)) return id;
  }
  return QString::number(QRandomGenerator::global()->generate64(), 16).left(8);
}

QString PtyManager::CreateSession(int cols, int rows, const QString & cwd,
                                  QString * error)
{
  if (sessions_.size() >= kMaxSessions) {
    if (error) *error = QStringLiteral("已达到最大并发 PTY 会话数 (8)");
    return {};
  }
  if (cols <= 0) cols = 120;
  if (rows <= 0) rows = 40;
  QString workdir = cwd.trimmed();
  if (workdir.isEmpty() || !QDir(workdir).exists()) workdir = QDir::homePath();

  struct winsize ws{};
  ws.ws_col = static_cast<unsigned short>(cols);
  ws.ws_row = static_cast<unsigned short>(rows);

  int master_fd = -1;
  const pid_t pid = forkpty(&master_fd, nullptr, nullptr, &ws);
  if (pid < 0) {
    if (error) *error = QStringLiteral("forkpty 失败: %1").arg(strerror(errno));
    return {};
  }
  if (pid == 0) {
    if (chdir(workdir.toLocal8Bit().constData()) != 0) {
      // keep inherited cwd if chdir fails
    }
    QByteArray shell = qgetenv("SHELL");
    if (shell.isEmpty()) shell = "/bin/bash";
    if (qgetenv("TERM").isEmpty()) qputenv("TERM", "xterm-256color");
    execl(shell.constData(), shell.constData(), "-l", static_cast<char *>(nullptr));
    execl("/bin/sh", "/bin/sh", static_cast<char *>(nullptr));
    _exit(127);
  }

  const int flags = fcntl(master_fd, F_GETFL, 0);
  if (flags >= 0) fcntl(master_fd, F_SETFL, flags | O_NONBLOCK);

  const QString id = GenerateId();
  Session s;
  s.id = id;
  s.cwd = workdir;
  s.master_fd = master_fd;
  s.pid = static_cast<int>(pid);
  s.cols = cols;
  s.rows = rows;
  s.alive = true;
  s.notifier = new QSocketNotifier(master_fd, QSocketNotifier::Read, this);
  connect(s.notifier, &QSocketNotifier::activated, this,
          [this, id]() { OnMasterReadable(id); });

  sessions_.insert(id, s);
  emit sessionsChanged();
  return id;
}

bool PtyManager::RemoveSession(const QString & id)
{
  auto it = sessions_.find(id);
  if (it == sessions_.end()) return false;
  CleanupSession(it.value(), true);
  sessions_.erase(it);
  emit sessionsChanged();
  return true;
}

bool PtyManager::Exists(const QString & id) const
{
  return sessions_.contains(id);
}

QVector<PtySessionInfo> PtyManager::ListSessions() const
{
  QVector<PtySessionInfo> out;
  out.reserve(sessions_.size());
  for (auto it = sessions_.constBegin(); it != sessions_.constEnd(); ++it) {
    const Session & s = it.value();
    out.push_back({s.id, s.cwd, s.cols, s.rows, s.pid, s.alive, s.exit_code});
  }
  return out;
}

int PtyManager::ActiveCount() const
{
  int n = 0;
  for (auto it = sessions_.constBegin(); it != sessions_.constEnd(); ++it) {
    if (it.value().alive) ++n;
  }
  return n;
}

bool PtyManager::WriteInput(const QString & id, const QByteArray & data)
{
  auto it = sessions_.find(id);
  if (it == sessions_.end() || !it.value().alive || it.value().master_fd < 0) {
    return false;
  }
  const ssize_t n = ::write(it.value().master_fd, data.constData(),
                            static_cast<size_t>(data.size()));
  return n >= 0;
}

bool PtyManager::Resize(const QString & id, int cols, int rows)
{
  auto it = sessions_.find(id);
  if (it == sessions_.end() || it.value().master_fd < 0) return false;
  if (cols <= 0 || rows <= 0) return false;
  it.value().cols = cols;
  it.value().rows = rows;
  struct winsize ws{};
  ws.ws_col = static_cast<unsigned short>(cols);
  ws.ws_row = static_cast<unsigned short>(rows);
  return ::ioctl(it.value().master_fd, TIOCSWINSZ, &ws) == 0;
}

QByteArray PtyManager::ReplayBuffer(const QString & id) const
{
  auto it = sessions_.constFind(id);
  if (it == sessions_.constEnd()) return {};
  return it.value().ring;
}

bool PtyManager::IsAlive(const QString & id) const
{
  auto it = sessions_.constFind(id);
  return it != sessions_.constEnd() && it.value().alive;
}

int PtyManager::ExitCode(const QString & id) const
{
  auto it = sessions_.constFind(id);
  return it != sessions_.constEnd() ? it.value().exit_code : 0;
}

void PtyManager::AppendRing(Session & s, const QByteArray & chunk)
{
  s.ring.append(chunk);
  if (s.ring.size() > kRingBufferBytes) {
    s.ring.remove(0, s.ring.size() - kRingBufferBytes);
  }
}

void PtyManager::OnMasterReadable(const QString & id)
{
  auto it = sessions_.find(id);
  if (it == sessions_.end() || it.value().master_fd < 0) return;
  char buf[8192];
  for (;;) {
    const ssize_t n = ::read(it.value().master_fd, buf, sizeof(buf));
    if (n > 0) {
      const QByteArray chunk(buf, static_cast<int>(n));
      AppendRing(it.value(), chunk);
      emit sessionOutput(id, chunk);
    } else if (n == 0 || (n < 0 && errno == EIO)) {
      if (it.value().notifier) it.value().notifier->setEnabled(false);
      break;
    } else {
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        if (it.value().notifier) it.value().notifier->setEnabled(false);
      }
      break;
    }
  }
}

void PtyManager::OnChildPoll()
{
  bool changed = false;
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
    Session & s = it.value();
    if (!s.alive || s.pid <= 0) continue;
    int status = 0;
    const pid_t r = ::waitpid(s.pid, &status, WNOHANG);
    if (r == s.pid) {
      s.alive = false;
      s.exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                                      : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1);
      if (s.notifier) {
        s.notifier->setEnabled(false);
      }
      changed = true;
      emit sessionExited(s.id, s.exit_code);
    }
  }
  if (changed) emit sessionsChanged();
}

void PtyManager::CleanupSession(Session & s, bool kill_child)
{
  if (s.notifier) {
    s.notifier->setEnabled(false);
    s.notifier->deleteLater();
    s.notifier = nullptr;
  }
  if (s.master_fd >= 0) {
    ::close(s.master_fd);
    s.master_fd = -1;
  }
  if (kill_child && s.alive && s.pid > 0) {
    ::kill(s.pid, SIGHUP);
    int status = 0;
    ::waitpid(s.pid, &status, WNOHANG);
    s.alive = false;
  }
}

}  // namespace stayon
