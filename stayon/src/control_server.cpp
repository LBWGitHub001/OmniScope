#include "stayon/control_server.hpp"

#include "stayon/core.hpp"
#include "stayon/pty_manager.hpp"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTemporaryFile>
#include <QThread>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace stayon
{
namespace
{

bool IsAllowedPeer(const QHostAddress & raw)
{
  if (raw.isLoopback()) return true;
  bool ok = false;
  const quint32 ip = raw.toIPv4Address(&ok);
  if (!ok) return false;
  if ((ip & 0xFF000000U) == 0x7F000000U) return true;
  if ((ip & 0xFF000000U) == 0x0A000000U) return true;
  if ((ip & 0xFFF00000U) == 0xAC100000U) return true;
  if ((ip & 0xFFFF0000U) == 0xC0A80000U) return true;
  return false;
}

QByteArray HttpResponse(int status, const QByteArray & body)
{
  const char * reason = "OK";
  if (status == 400) reason = "Bad Request";
  else if (status == 403) reason = "Forbidden";
  else if (status == 404) reason = "Not Found";
  else if (status == 409) reason = "Conflict";
  else if (status == 422) reason = "Unprocessable Entity";
  else if (status == 429) reason = "Too Many Requests";
  else if (status == 500) reason = "Internal Server Error";
  QByteArray out;
  out += "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n";
  out += "Content-Type: application/json\r\n";
  out += "Connection: close\r\n";
  out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n";
  out += body;
  return out;
}

QByteArray JsonErr(const QString & error)
{
  QJsonObject o;
  o.insert("ok", false);
  o.insert("error", error);
  return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QString ExpandHome(const QString & p)
{
  if (p.startsWith(QLatin1String("~/"))) return QDir::homePath() + p.mid(1);
  if (p == QLatin1String("~")) return QDir::homePath();
  return p;
}

bool TryParseCompleteHttp(const QByteArray & raw, QByteArray * method,
                          QString * path, QByteArray * body)
{
  const int sep = raw.indexOf("\r\n\r\n");
  if (sep < 0) return false;
  const QByteArray head = raw.left(sep);
  const QByteArray rest = raw.mid(sep + 4);
  const QList<QByteArray> lines = head.split('\n');
  if (lines.isEmpty()) return false;
  const QList<QByteArray> parts = lines[0].trimmed().split(' ');
  if (parts.size() < 2) return false;

  int content_len = 0;
  for (int i = 1; i < lines.size(); ++i) {
    const QByteArray line = lines[i].trimmed();
    const int c = line.indexOf(':');
    if (c < 0) continue;
    if (line.left(c).trimmed().toLower() == "content-length") {
      content_len = line.mid(c + 1).trimmed().toInt();
    }
  }
  if (rest.size() < content_len) return false;
  *method = parts[0].toUpper();
  *path = QString::fromUtf8(parts[1]);
  *body = rest.left(content_len);
  return true;
}

}  // namespace

bool ControlServer::LoadParamBinding(const QString & binding_path,
                                     QString * target, QString * templ,
                                     QString * checker, QString * backup_dir,
                                     QString * error)
{
  QFile f(ExpandHome(binding_path));
  if (!f.open(QIODevice::ReadOnly)) {
    if (error) {
      *error = QStringLiteral("无法读取 param_binding: %1").arg(f.fileName());
    }
    return false;
  }
  const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
  *target = ExpandHome(o.value("robot_config_path").toString());
  *templ = ExpandHome(o.value("template_path").toString());
  *checker = ExpandHome(o.value("param_check_bin").toString());
  *backup_dir = ExpandHome(o.value("backup_dir").toString());
  if (*backup_dir == QString() && !target->isEmpty()) {
    *backup_dir = QFileInfo(*target).absolutePath() + QStringLiteral("/backups");
  }
  if (target->isEmpty() || checker->isEmpty() || !QFile::exists(*checker)) {
    if (error) *error = QStringLiteral("binding.json 缺少 robot_config_path 或 param_check_bin 不存在");
    return false;
  }
  return true;
}

bool ControlServer::AcquireLock(const QString & target_path, int * lock_fd,
                                QString * error)
{
  const QString lock_path = target_path + QStringLiteral(".lock");
  QDir().mkpath(QFileInfo(lock_path).absolutePath());
  const int fd = ::open(lock_path.toLocal8Bit().constData(), O_CREAT | O_RDWR, 0644);
  if (fd < 0) {
    if (error) *error = QStringLiteral("无法打开锁文件: %1").arg(strerror(errno));
    return false;
  }
  QElapsedTimer timer;
  timer.start();
  while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    if (timer.elapsed() >= 2000) {
      ::close(fd);
      if (error) *error = QStringLiteral("获取参数文件锁超时 (2s)");
      return false;
    }
    QThread::msleep(25);
  }
  *lock_fd = fd;
  return true;
}

void ControlServer::ReleaseLock(int lock_fd)
{
  if (lock_fd >= 0) {
    ::flock(lock_fd, LOCK_UN);
    ::close(lock_fd);
  }
}

QByteArray ControlServer::RunParamChecker(const QString & checker,
                                          const QStringList & args,
                                          int * status)
{
  QProcess proc;
  proc.start(checker, args);
  if (!proc.waitForFinished(10000)) {
    proc.kill();
    *status = 500;
    return JsonErr(QStringLiteral("param_check 执行超时"));
  }
  const QByteArray out = proc.readAllStandardOutput().trimmed();
  const QByteArray err = proc.readAllStandardError().trimmed();
  *status = (proc.exitCode() == 0) ? 200 : 422;
  if (!out.isEmpty()) return out;
  return JsonErr(err.isEmpty() ? QStringLiteral("param_check 校验失败")
                               : QString::fromUtf8(err));
}

ControlServer::ControlServer(Core * core, QObject * parent)
    : QTcpServer(parent), core_(core)
{
}

bool ControlServer::Start()
{
  error_.clear();
  if (!listen(QHostAddress::AnyIPv4, core_->config()->api_port())) {
    error_ = errorString();
    return false;
  }
  return true;
}

void ControlServer::Stop() { close(); }

void ControlServer::incomingConnection(qintptr fd)
{
  auto * sock = new QTcpSocket(this);
  if (!sock->setSocketDescriptor(fd)) {
    sock->deleteLater();
    return;
  }
  if (!IsAllowedPeer(sock->peerAddress())) {
    sock->write(HttpResponse(403, JsonErr(QStringLiteral("仅允许回环与私有局域网来源"))));
    sock->flush();
    sock->disconnectFromHost();
    sock->deleteLater();
    return;
  }
  buffers_.insert(sock, {});
  connect(sock, &QTcpSocket::readyRead, this, [this, sock]() { OnReadyRead(sock); });
  connect(sock, &QTcpSocket::disconnected, this, [this, sock]() { OnDisconnected(sock); });
}

void ControlServer::OnReadyRead(QTcpSocket * sock)
{
  auto it = buffers_.find(sock);
  if (it == buffers_.end()) return;
  it.value().append(sock->readAll());
  if (it.value().size() > 8 * 1024 * 1024) {
    sock->write(HttpResponse(400, JsonErr(QStringLiteral("请求体过大"))));
    sock->disconnectFromHost();
    return;
  }
  QByteArray method;
  QString path;
  QByteArray body;
  if (!TryParseCompleteHttp(it.value(), &method, &path, &body)) return;
  HandleRequest(sock, method, path, body);
}

void ControlServer::OnDisconnected(QTcpSocket * sock)
{
  buffers_.remove(sock);
  sock->deleteLater();
}

void ControlServer::HandleRequest(QTcpSocket * sock, const QByteArray & method,
                                  const QString & path, const QByteArray & body)
{
  int status = 200;
  const QByteArray payload = Route(method, path, body, &status);
  sock->write(HttpResponse(status, payload));
  sock->flush();
  sock->disconnectFromHost();
}

QByteArray ControlServer::Route(const QByteArray & method, const QString & raw_path,
                                const QByteArray & body, int * status)
{
  *status = 200;
  const QString path = raw_path.section('?', 0, 0);

  if (method == "GET" && path == QLatin1String("/v1/info")) {
    QString target, templ, checker, backup_dir, err;
    const bool bound = LoadParamBinding(core_->config()->param_binding(),
                                        &target, &templ, &checker, &backup_dir, &err);
    QJsonObject o;
    o.insert("ok", true);
    o.insert("machine", core_->config()->machine());
    o.insert("platform", QStringLiteral("linux"));
    o.insert("api_port", static_cast<int>(core_->config()->api_port()));
    o.insert("ws_port", static_cast<int>(core_->config()->ws_port()));
    o.insert("param_configured", bound && QFile::exists(target));
    o.insert("active_pty_count", core_->pty()->ActiveCount());
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  if (method == "GET" && path == QLatin1String("/v1/params")) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(),
                          &target, &templ, &checker, &backup_dir, &err) ||
        !QFile::exists(target)) {
      QJsonObject o;
      o.insert("configured", false);
      o.insert("reason", err.isEmpty() ? QStringLiteral("参数文件不存在") : err);
      return QJsonDocument(o).toJson(QJsonDocument::Compact);
    }
    QFile f(target);
    if (!f.open(QIODevice::ReadOnly)) {
      *status = 500;
      return JsonErr(QStringLiteral("无法读取参数文件: %1").arg(f.errorString()));
    }
    QJsonObject o;
    o.insert("configured", true);
    o.insert("path", target);
    o.insert("content", QString::fromUtf8(f.readAll()));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  if (method == "POST" && path == QLatin1String("/v1/params/validate")) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(),
                          &target, &templ, &checker, &backup_dir, &err)) {
      *status = 400;
      return JsonErr(err);
    }
    const QString content =
        QJsonDocument::fromJson(body).object().value("content").toString();
    QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/stayon_chk_XXXXXX.yaml"));
    if (!tmp.open()) {
      *status = 500;
      return JsonErr(QStringLiteral("无法创建临时文件"));
    }
    tmp.write(content.toUtf8());
    tmp.flush();
    return RunParamChecker(
        checker,
        {QStringLiteral("--check"), QStringLiteral("--json"),
         QStringLiteral("--target"), tmp.fileName(),
         QStringLiteral("--template"), templ},
        status);
  }

  if (method == "PUT" && path == QLatin1String("/v1/params")) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(),
                          &target, &templ, &checker, &backup_dir, &err)) {
      *status = 400;
      return JsonErr(err);
    }
    const QString content =
        QJsonDocument::fromJson(body).object().value("content").toString();
    int lock_fd = -1;
    if (!AcquireLock(target, &lock_fd, &err)) {
      *status = 409;
      return JsonErr(err);
    }
    const QString tmp_path = target + QStringLiteral(".stayon_tmp");
    QFile tmp(tmp_path);
    if (!tmp.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      ReleaseLock(lock_fd);
      *status = 500;
      return JsonErr(QStringLiteral("无法写入临时文件"));
    }
    tmp.write(content.toUtf8());
    tmp.close();

    const QByteArray check_out = RunParamChecker(
        checker,
        {QStringLiteral("--check"), QStringLiteral("--json"),
         QStringLiteral("--target"), tmp_path,
         QStringLiteral("--template"), templ},
        status);
    if (*status != 200) {
      QFile::remove(tmp_path);
      ReleaseLock(lock_fd);
      return check_out;
    }

    if (QFile::exists(target) && !backup_dir.isEmpty()) {
      QDir().mkpath(backup_dir);
      const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
      QFile::copy(target, backup_dir + QStringLiteral("/robot.") + stamp + QStringLiteral(".yaml"));
    }
    QFile::remove(target);
    if (!QFile::rename(tmp_path, target)) {
      QFile::remove(tmp_path);
      ReleaseLock(lock_fd);
      *status = 500;
      return JsonErr(QStringLiteral("原子替换参数文件失败"));
    }
    ReleaseLock(lock_fd);
    core_->Log(QStringLiteral("参数已校验并保存: ") + target);
    QJsonObject ok;
    ok.insert("ok", true);
    ok.insert("path", target);
    return QJsonDocument(ok).toJson(QJsonDocument::Compact);
  }

  if (method == "GET" && path == QLatin1String("/v1/params/backups")) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(),
                          &target, &templ, &checker, &backup_dir, &err)) {
      *status = 400;
      return JsonErr(err);
    }
    QJsonArray arr;
    QDir dir(backup_dir);
    if (dir.exists()) {
      const QFileInfoList files =
          dir.entryInfoList({QStringLiteral("robot.*.yaml")}, QDir::Files, QDir::Time);
      for (const QFileInfo & fi : files) {
        QJsonObject item;
        item.insert("name", fi.fileName());
        item.insert("mtime", fi.lastModified().toSecsSinceEpoch());
        arr.push_back(item);
      }
    }
    QJsonObject o;
    o.insert("backups", arr);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  if (method == "POST" && path == QLatin1String("/v1/params/restore")) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(),
                          &target, &templ, &checker, &backup_dir, &err)) {
      *status = 400;
      return JsonErr(err);
    }
    const QString name =
        QFileInfo(QJsonDocument::fromJson(body).object().value("name").toString()).fileName();
    if (name.isEmpty()) {
      *status = 400;
      return JsonErr(QStringLiteral("缺少备份文件名 name"));
    }
    int lock_fd = -1;
    if (!AcquireLock(target, &lock_fd, &err)) {
      *status = 409;
      return JsonErr(err);
    }
    const QByteArray out = RunParamChecker(
        checker,
        {QStringLiteral("--restore"), QStringLiteral("--json"),
         QStringLiteral("--target"), target,
         QStringLiteral("--template"), templ,
         QStringLiteral("--backup-dir"), backup_dir,
         name},
        status);
    ReleaseLock(lock_fd);
    return out;
  }

  if (method == "POST" && path == QLatin1String("/v1/params/init")) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(),
                          &target, &templ, &checker, &backup_dir, &err)) {
      *status = 400;
      return JsonErr(err);
    }
    return RunParamChecker(
        checker,
        {QStringLiteral("--init"), QStringLiteral("--json"),
         QStringLiteral("--target"), target,
         QStringLiteral("--template"), templ},
        status);
  }

  if (method == "GET" && path == QLatin1String("/v1/pty")) {
    QJsonArray arr;
    for (const PtySessionInfo & s : core_->pty()->ListSessions()) {
      QJsonObject item;
      item.insert("id", s.id);
      item.insert("cwd", s.cwd);
      item.insert("cols", s.cols);
      item.insert("rows", s.rows);
      item.insert("pid", s.pid);
      item.insert("alive", s.alive);
      item.insert("exit_code", s.exit_code);
      arr.push_back(item);
    }
    QJsonObject o;
    o.insert("sessions", arr);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  if (method == "POST" && path == QLatin1String("/v1/pty")) {
    const QJsonObject req = QJsonDocument::fromJson(body).object();
    QString err;
    const QString id = core_->pty()->CreateSession(
        req.value("cols").toInt(120),
        req.value("rows").toInt(40),
        req.value("cwd").toString(),
        &err);
    if (id.isEmpty()) {
      *status = 429;
      return JsonErr(err);
    }
    core_->Log(QStringLiteral("创建 PTY 会话: ") + id);
    QJsonObject o;
    o.insert("ok", true);
    o.insert("id", id);
    o.insert("ws_port", static_cast<int>(core_->config()->ws_port()));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  const QRegularExpression del_re(QStringLiteral("^/v1/pty/([0-9a-fA-F]+)$"));
  const QRegularExpressionMatch dm = del_re.match(path);
  if (method == "DELETE" && dm.hasMatch()) {
    const QString id = dm.captured(1);
    if (!core_->pty()->RemoveSession(id)) {
      *status = 404;
      return JsonErr(QStringLiteral("PTY 会话不存在"));
    }
    core_->Log(QStringLiteral("销毁 PTY 会话: ") + id);
    QJsonObject o;
    o.insert("ok", true);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  *status = 404;
  return JsonErr(QStringLiteral("未知接口: ") + path);
}

}  // namespace stayon
