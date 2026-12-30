#include "stayon/control_server.hpp"

#include "stayon/core.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSslSocket>

namespace stayon
{
namespace
{

QByteArray Http(int status, const QByteArray & body)
{
  const char * reason = "OK";
  if (status == 400) reason = "Bad Request";
  if (status == 401) reason = "Unauthorized";
  if (status == 403) reason = "Forbidden";
  if (status == 404) reason = "Not Found";
  if (status == 409) reason = "Conflict";
  QByteArray out;
  out += "HTTP/1.1 ";
  out += QByteArray::number(status);
  out += " ";
  out += reason;
  out += "\r\nContent-Type: application/json\r\nConnection: close\r\n";
  out += "Content-Length: ";
  out += QByteArray::number(body.size());
  out += "\r\n\r\n";
  out += body;
  return out;
}

QByteArray JsonMsg(const QString & error)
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

bool LoadParamBinding(const QString & binding_path, QString * target,
                      QString * templ, QString * checker, QString * backup_dir,
                      QString * error)
{
  QFile f(ExpandHome(binding_path));
  if (!f.open(QIODevice::ReadOnly)) {
    *error = QStringLiteral("无法读取 param_binding: %1").arg(f.fileName());
    return false;
  }
  const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
  *target = ExpandHome(o.value("robot_config_path").toString());
  *templ = ExpandHome(o.value("template_path").toString());
  *checker = ExpandHome(o.value("param_check_bin").toString());
  *backup_dir = ExpandHome(o.value("backup_dir").toString());
  if (checker->isEmpty() || !QFile::exists(*checker)) {
    *error = QStringLiteral("param_check_bin 未配置或不存在");
    return false;
  }
  return true;
}

QByteArray RunParamChecker(const QString & checker, const QStringList & args,
                           int * status)
{
  QProcess proc;
  proc.start(checker, args);
  if (!proc.waitForFinished(10000)) {
    proc.kill();
    *status = 500;
    return JsonMsg(QStringLiteral("param_check 执行超时"));
  }
  const QByteArray out = proc.readAllStandardOutput().trimmed();
  const QByteArray err = proc.readAllStandardError().trimmed();
  *status = (proc.exitCode() == 0) ? 200 : 400;
  if (!out.isEmpty()) return out;
  return JsonMsg(err.isEmpty() ? QStringLiteral("param_check 失败")
                               : QString::fromUtf8(err));
}

bool ParseHttp(const QByteArray & raw, QByteArray * method, QString * path,
               QByteArray * body)
{
  const int sep = raw.indexOf("\r\n\r\n");
  if (sep < 0) return false;
  const QByteArray head = raw.left(sep);
  *body = raw.mid(sep + 4);
  const QList<QByteArray> lines = head.split('\n');
  if (lines.isEmpty()) return false;
  const QByteArray req = lines[0].trimmed();
  const QList<QByteArray> parts = req.split(' ');
  if (parts.size() < 2) return false;
  *method = parts[0];
  *path = QString::fromUtf8(parts[1]);
  int content_len = 0;
  for (int i = 1; i < lines.size(); ++i) {
    const QByteArray line = lines[i].trimmed();
    const int c = line.indexOf(':');
    if (c < 0) continue;
    const QByteArray key = line.left(c).trimmed().toLower();
    const QByteArray val = line.mid(c + 1).trimmed();
    if (key == "content-length") content_len = val.toInt();
  }
  if (content_len > body->size()) return false;
  if (content_len >= 0 && content_len < body->size()) body->truncate(content_len);
  return true;
}

}  // namespace

ControlServer::ControlServer(Core * core, QObject * parent)
    : QTcpServer(parent), core_(core)
{
}

bool ControlServer::Start()
{
  error_.clear();
  QFile cert_file(core_->config()->tls_cert_path());
  QFile key_file(core_->config()->tls_key_path());
  if (!cert_file.open(QIODevice::ReadOnly) ||
      !key_file.open(QIODevice::ReadOnly)) {
    error_ = QStringLiteral("无法读取 TLS 证书");
    return false;
  }
  const QList<QSslCertificate> certs =
      QSslCertificate::fromData(cert_file.readAll(), QSsl::Pem);
  if (certs.isEmpty()) {
    error_ = QStringLiteral("证书无效");
    return false;
  }
  cert_ = certs.first();
  key_ = QSslKey(key_file.readAll(), QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
  if (key_.isNull()) {
    error_ = QStringLiteral("私钥无效");
    return false;
  }
  if (!QSslSocket::supportsSsl()) {
    error_ = QStringLiteral("Qt 未启用 OpenSSL");
    return false;
  }
  if (!listen(QHostAddress::AnyIPv4, core_->config()->api_port())) {
    error_ = errorString();
    return false;
  }
  core_->Log(QStringLiteral("TLS 控制口 :%1").arg(core_->config()->api_port()));
  return true;
}

void ControlServer::Stop() { close(); }

void ControlServer::incomingConnection(qintptr fd)
{
  auto * sock = new QSslSocket(this);
  if (!sock->setSocketDescriptor(fd)) {
    sock->deleteLater();
    return;
  }
  sock->setLocalCertificate(cert_);
  sock->setPrivateKey(key_);
  sock->setProtocol(QSsl::TlsV1_2OrLater);
  connect(sock, &QSslSocket::encrypted, this, &ControlServer::OnEncrypted);
  connect(sock, &QSslSocket::disconnected, sock, &QObject::deleteLater);
  sock->startServerEncryption();
}

void ControlServer::OnEncrypted()
{
  auto * sock = qobject_cast<QSslSocket *>(sender());
  if (!sock) return;
  connect(sock, &QSslSocket::readyRead, this, &ControlServer::OnReadyRead);
  if (sock->bytesAvailable() > 0) OnReadyRead();
}

void ControlServer::OnReadyRead()
{
  auto * sock = qobject_cast<QSslSocket *>(sender());
  if (!sock) return;
  const QByteArray raw = sock->readAll();
  if (!raw.contains("\r\n\r\n")) {
    // 控制面请求很小；头不完整就等下一次 readyRead 会丢缓冲。
    // 简化：不完整则关闭，客户端应一次发完。
    sock->disconnectFromHost();
    return;
  }
  Handle(sock, raw);
}

void ControlServer::Handle(QSslSocket * sock, const QByteArray & raw)
{
  QByteArray method;
  QString path;
  QByteArray body;
  int status = 200;
  QByteArray resp;
  if (!ParseHttp(raw, &method, &path, &body)) {
    resp = Http(400, JsonMsg(QStringLiteral("坏请求")));
    core_->Log(QStringLiteral("TLS 坏请求 ← ") + sock->peerAddress().toString());
  } else {
    resp = Route(method, path, body, &status);
    resp = Http(status, resp);
    core_->Log(QStringLiteral("%1 %2 → %3 ← %4")
                   .arg(QString::fromLatin1(method), path)
                   .arg(status)
                   .arg(sock->peerAddress().toString()));
  }
  sock->write(resp);
  sock->flush();
  sock->disconnectFromHost();
}

QByteArray ControlServer::Route(const QByteArray & method, const QString & path,
                                const QByteArray & body, int * status)
{
  *status = 200;
  if (method == "GET" && path == QLatin1String("/v1/status")) {
    // 探活不刷新空闲计时，避免 ls/status 把休眠拖住。
    QJsonObject o;
    o.insert("ok", true);
    o.insert("machine", core_->config()->machine());
    o.insert("mode", ModeName(core_->mode()));
    o.insert("api", static_cast<int>(core_->config()->api_port()));
    o.insert("tls", true);
    QJsonArray jobs;
    for (const RecipeSpec & spec : core_->recipes()->specs()) {
      QJsonObject j;
      j.insert("id", spec.id);
      j.insert("running", core_->recipes()->running(spec.id));
      j.insert("pid", core_->recipes()->pid(spec.id));
      jobs.push_back(j);
    }
    o.insert("recipes", jobs);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  core_->TouchActivity();

  if (method == "POST" && path == QLatin1String("/v1/session")) {
    QJsonObject o;
    o.insert("ok", true);
    o.insert("mode", ModeName(core_->mode()));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }
  if (method == "DELETE" && path == QLatin1String("/v1/session")) {
    core_->Sleep();
    QJsonObject o;
    o.insert("ok", true);
    o.insert("mode", ModeName(core_->mode()));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }
  if (method == "POST" && path == QLatin1String("/v1/mode/wake")) {
    QString err;
    if (!core_->Wake(&err)) {
      *status = 409;
      return JsonMsg(err);
    }
    QJsonObject o;
    o.insert("ok", true);
    o.insert("mode", ModeName(core_->mode()));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }
  if (method == "POST" && path == QLatin1String("/v1/mode/sleep")) {
    core_->Sleep();
    QJsonObject o;
    o.insert("ok", true);
    o.insert("mode", QStringLiteral("sleep"));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }
  if (method == "GET" && path == QLatin1String("/v1/config")) {
    QJsonObject o;
    o.insert("ok", true);
    o.insert("machine", core_->config()->machine());
    o.insert("hello_port", static_cast<int>(core_->config()->hello_port()));
    o.insert("api_port", static_cast<int>(core_->config()->api_port()));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }
  if (method == "PUT" && path == QLatin1String("/v1/config")) {
    const QJsonObject o = QJsonDocument::fromJson(body).object();
    const QString machine = o.value("machine").toString();
    QString err;
    if (!machine.isEmpty() && !core_->SetMachine(machine, &err)) {
      *status = 400;
      return JsonMsg(err);
    }
    QJsonObject ok;
    ok.insert("ok", true);
    ok.insert("machine", core_->config()->machine());
    return QJsonDocument(ok).toJson(QJsonDocument::Compact);
  }
  if (method == "GET" && path == QLatin1String("/v1/recipes")) {
    QJsonArray jobs;
    for (const RecipeSpec & spec : core_->recipes()->specs()) {
      QJsonObject j;
      j.insert("id", spec.id);
      j.insert("running", core_->recipes()->running(spec.id));
      jobs.push_back(j);
    }
    QJsonObject o;
    o.insert("ok", true);
    o.insert("recipes", jobs);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }
  if (path.startsWith(QLatin1String("/v1/params/"))) {
    QString target, templ, checker, backup_dir, err;
    if (!LoadParamBinding(core_->config()->param_binding(), &target, &templ,
                          &checker, &backup_dir, &err)) {
      *status = 409;
      return JsonMsg(err);
    }
    QStringList common;
    if (!target.isEmpty()) common << "--target" << target;
    if (!templ.isEmpty()) common << "--template" << templ;
    if (!backup_dir.isEmpty()) common << "--backup-dir" << backup_dir;

    if (method == "GET" && (path == QLatin1String("/v1/params/status") ||
                            path == QLatin1String("/v1/params/diff"))) {
      return RunParamChecker(checker, QStringList{"--diff", "--json"} + common,
                             status);
    }
    if (method == "GET" && path == QLatin1String("/v1/params/get")) {
      return RunParamChecker(checker, QStringList{"--get"} + common, status);
    }
    if (method == "GET" && path == QLatin1String("/v1/params/backups")) {
      return RunParamChecker(checker, QStringList{"--backups", "--json"} + common,
                             status);
    }
    if (method == "POST" && path == QLatin1String("/v1/params/init")) {
      const QJsonObject o = QJsonDocument::fromJson(body).object();
      QStringList args{"--init", "--json"};
      if (o.value("force").toBool(false)) args << "--force";
      return RunParamChecker(checker, args + common, status);
    }
    if (method == "POST" && path == QLatin1String("/v1/params/sync")) {
      return RunParamChecker(checker, QStringList{"--sync", "--json"} + common,
                             status);
    }
    if (method == "POST" && path == QLatin1String("/v1/params/set")) {
      const QJsonObject o = QJsonDocument::fromJson(body).object();
      const QString key = o.value("key").toString();
      const QString val = o.value("value").toString();
      if (key.isEmpty()) {
        *status = 400;
        return JsonMsg(QStringLiteral("缺少 key"));
      }
      return RunParamChecker(
          checker,
          QStringList{"--set", key + "=" + val, "--json"} + common, status);
    }
    if (method == "POST" && path == QLatin1String("/v1/params/restore")) {
      const QJsonObject o = QJsonDocument::fromJson(body).object();
      const QString name = o.value("name").toString();
      if (name.isEmpty()) {
        *status = 400;
        return JsonMsg(QStringLiteral("缺少 name"));
      }
      return RunParamChecker(
          checker, QStringList{"--restore", name, "--json"} + common, status);
    }
  }

  const QString prefix = QStringLiteral("/v1/recipes/");
  if (path.startsWith(prefix) && method == "POST") {
    if (core_->mode() != Mode::kWake) {
      *status = 403;
      return JsonMsg(QStringLiteral("先唤起"));
    }
    const QString rest = path.mid(prefix.size());
    const int slash = rest.lastIndexOf('/');
    if (slash < 0) {
      *status = 404;
      return JsonMsg(QStringLiteral("未知路径"));
    }
    const QString id = rest.left(slash);
    const QString action = rest.mid(slash + 1);
    QString err;
    bool ok = false;
    if (action == QLatin1String("start")) ok = core_->recipes()->Start(id, &err);
    else if (action == QLatin1String("stop")) ok = core_->recipes()->Stop(id, &err);
    else if (action == QLatin1String("restart")) {
      ok = core_->recipes()->Restart(id, &err);
    } else {
      *status = 404;
      return JsonMsg(QStringLiteral("未知动作"));
    }
    if (!ok) {
      *status = 409;
      return JsonMsg(err);
    }
    QJsonObject o;
    o.insert("ok", true);
    o.insert("id", id);
    o.insert("running", core_->recipes()->running(id));
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  *status = 404;
  return JsonMsg(QStringLiteral("未知路径"));
}

}  // namespace stayon
