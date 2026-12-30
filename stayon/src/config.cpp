#include "stayon/config.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QSysInfo>

namespace stayon
{

QString Config::ConfigDir()
{
  return QDir::homePath() + QStringLiteral("/.config/stayon");
}

void Config::set_machine(const QString & name)
{
  const QString trimmed = name.trimmed();
  if (!trimmed.isEmpty()) machine_ = trimmed;
}

bool Config::Load()
{
  error_.clear();
  QDir dir(ConfigDir());
  if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
    error_ = QStringLiteral("无法创建配置目录: ") + dir.absolutePath();
    return false;
  }
  config_path_ = dir.filePath(QStringLiteral("stayon.json"));

  if (!QFile::exists(config_path_)) {
    const QString fallback =
        QStringLiteral(STAYON_DATADIR) + QStringLiteral("/stayon.json");
    if (QFile::exists(fallback)) {
      QFile::copy(fallback, config_path_);
    } else {
      machine_ = QSysInfo::machineHostName();
      if (machine_.isEmpty()) machine_ = QStringLiteral("nuc");
      return Save();
    }
  }

  QFile file(config_path_);
  if (!file.open(QIODevice::ReadOnly)) {
    error_ = QStringLiteral("无法读取配置: ") + file.errorString();
    return false;
  }
  return ParseJson(file.readAll());
}

bool Config::Save()
{
  error_.clear();
  QDir dir(ConfigDir());
  if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
    error_ = QStringLiteral("无法创建配置目录: ") + dir.absolutePath();
    return false;
  }
  if (config_path_.isEmpty()) {
    config_path_ = dir.filePath(QStringLiteral("stayon.json"));
  }
  const QString tmp = config_path_ + QStringLiteral(".tmp");
  QFile file(tmp);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    error_ = QStringLiteral("无法写入配置: ") + file.errorString();
    return false;
  }
  file.write(ToJson());
  file.close();
  QFile::remove(config_path_);
  if (!QFile::rename(tmp, config_path_)) {
    error_ = QStringLiteral("无法替换配置文件");
    return false;
  }
  return true;
}

bool Config::ParseJson(const QByteArray & bytes)
{
  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    error_ = QStringLiteral("配置 JSON 无效: ") + err.errorString();
    return false;
  }
  const QJsonObject o = doc.object();
  if (o.contains("machine")) machine_ = o.value("machine").toString(machine_);
  if (o.contains("param_binding")) {
    param_binding_ = o.value("param_binding").toString(param_binding_);
  }
  if (o.contains("hello_port")) {
    hello_port_ = static_cast<quint16>(o.value("hello_port").toInt(hello_port_));
  }
  if (o.contains("api_port")) {
    api_port_ = static_cast<quint16>(o.value("api_port").toInt(api_port_));
  }
  if (o.contains("ws_port")) {
    ws_port_ = static_cast<quint16>(o.value("ws_port").toInt(ws_port_));
  }
  if (o.contains("hello_hz")) {
    hello_hz_ = o.value("hello_hz").toDouble(hello_hz_);
  }
  return true;
}

QByteArray Config::ToJson() const
{
  QJsonObject o;
  o.insert("machine", machine_);
  o.insert("hello_port", static_cast<int>(hello_port_));
  o.insert("api_port", static_cast<int>(api_port_));
  o.insert("ws_port", static_cast<int>(ws_port_));
  o.insert("hello_hz", hello_hz_);
  o.insert("param_binding", param_binding_);
  return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

}  // namespace stayon
