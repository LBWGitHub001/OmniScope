#include "stayon/config.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>

namespace stayon
{
namespace
{

QString DefaultConfigDir()
{
  const QString base =
      QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
  return QDir(base).filePath("stayon");
}

}  // namespace

QString ModeName(Mode mode)
{
  return mode == Mode::kWake ? QStringLiteral("wake") : QStringLiteral("sleep");
}

Mode ModeFromName(const QString & name)
{
  return name == QLatin1String("wake") ? Mode::kWake : Mode::kSleep;
}

QString Config::ConfigDir() { return DefaultConfigDir(); }

QString Config::tls_cert_path() const
{
  return QDir(ConfigDir()).filePath("tls/cert.pem");
}

QString Config::tls_key_path() const
{
  return QDir(ConfigDir()).filePath("tls/key.pem");
}

void Config::set_machine(const QString & name)
{
  const QString trimmed = name.trimmed();
  if (!trimmed.isEmpty()) machine_ = trimmed;
}

QString Config::GenerateToken()
{
  QByteArray bytes(32, 0);
  for (int i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<char>(QRandomGenerator::global()->bounded(256));
  }
  return QString::fromLatin1(bytes.toHex());
}

bool Config::ParseJson(const QByteArray & bytes)
{
  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
  if (!doc.isObject()) {
    error_ = err.errorString();
    return false;
  }
  const QJsonObject o = doc.object();
  if (o.contains("machine")) machine_ = o.value("machine").toString(machine_);
  if (o.contains("hello_port")) {
    hello_port_ = static_cast<quint16>(o.value("hello_port").toInt(hello_port_));
  }
  if (o.contains("api_port")) {
    api_port_ = static_cast<quint16>(o.value("api_port").toInt(api_port_));
  }
  if (o.contains("hello_hz")) hello_hz_ = o.value("hello_hz").toDouble(hello_hz_);
  if (o.contains("session_idle_s")) {
    session_idle_s_ = o.value("session_idle_s").toInt(session_idle_s_);
  }
  if (o.contains("token")) token_ = o.value("token").toString(token_);
  recipes_.clear();
  const QJsonArray arr = o.value("recipes").toArray();
  for (const QJsonValue & v : arr) {
    const QJsonObject r = v.toObject();
    RecipeSpec spec;
    spec.id = r.value("id").toString();
    spec.cwd = r.value("cwd").toString();
    const QJsonArray argv = r.value("argv").toArray();
    for (const QJsonValue & a : argv) spec.argv.push_back(a.toString());
    if (!spec.id.isEmpty() && !spec.argv.isEmpty()) recipes_.push_back(spec);
  }
  if (hello_hz_ < 0.1) hello_hz_ = 0.5;
  if (session_idle_s_ < 30) session_idle_s_ = 30;
  if (hello_port_ == 0) hello_port_ = 16999;
  if (api_port_ == 0) api_port_ = 16080;
  return true;
}

QByteArray Config::ToJson() const
{
  QJsonObject o;
  o.insert("machine", machine_);
  o.insert("hello_port", static_cast<int>(hello_port_));
  o.insert("api_port", static_cast<int>(api_port_));
  o.insert("hello_hz", hello_hz_);
  o.insert("session_idle_s", session_idle_s_);
  o.insert("token", token_);
  QJsonArray arr;
  for (const RecipeSpec & spec : recipes_) {
    QJsonObject r;
    r.insert("id", spec.id);
    r.insert("cwd", spec.cwd);
    QJsonArray argv;
    for (const QString & a : spec.argv) argv.push_back(a);
    r.insert("argv", argv);
    arr.push_back(r);
  }
  o.insert("recipes", arr);
  return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

bool Config::Load()
{
  error_.clear();
  QDir dir(ConfigDir());
  if (!dir.exists() && !dir.mkpath(".")) {
    error_ = QStringLiteral("无法创建配置目录");
    return false;
  }
  config_path_ = dir.filePath("stayon.json");
  QFile user(config_path_);
  if (!user.exists()) {
    QFile sample(QStringLiteral(":/stayon/stayon.json"));
    if (sample.open(QIODevice::ReadOnly)) {
      ParseJson(sample.readAll());
    }
    if (token_.isEmpty()) token_ = GenerateToken();
    return Save();
  }
  if (!user.open(QIODevice::ReadOnly)) {
    error_ = QStringLiteral("无法读取配置");
    return false;
  }
  if (!ParseJson(user.readAll())) return false;
  if (token_.isEmpty()) {
    token_ = GenerateToken();
    return Save();
  }
  return true;
}

bool Config::Save()
{
  error_.clear();
  QDir().mkpath(ConfigDir());
  QFile f(config_path_.isEmpty() ? QDir(ConfigDir()).filePath("stayon.json")
                                 : config_path_);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    error_ = QStringLiteral("无法写入配置");
    return false;
  }
  f.write(ToJson());
  return true;
}

bool Config::EnsureTlsFiles()
{
  error_.clear();
  const QString cert = tls_cert_path();
  const QString key = tls_key_path();
  if (QFile::exists(cert) && QFile::exists(key)) return true;
  QDir().mkpath(QFileInfo(cert).absolutePath());
  // 自签只服务局域网控制面，CN 固定 stayon，避免交互式 openssl。
  QProcess openssl;
  openssl.start("openssl",
                QStringList()
                    << "req" << "-x509" << "-newkey" << "rsa:2048" << "-sha256"
                    << "-days" << "3650" << "-nodes" << "-keyout" << key
                    << "-out" << cert << "-subj" << "/CN=stayon");
  if (!openssl.waitForFinished(15000) || openssl.exitCode() != 0) {
    error_ = QStringLiteral("生成 TLS 证书失败: ") +
             QString::fromUtf8(openssl.readAllStandardError());
    return false;
  }
  return QFile::exists(cert) && QFile::exists(key);
}

}  // namespace stayon
