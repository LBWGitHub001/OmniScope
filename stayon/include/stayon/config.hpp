#ifndef STAYON_CONFIG_HPP_
#define STAYON_CONFIG_HPP_

#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>

namespace stayon
{

/// 运行态：休眠不跑配方，唤起后才允许 start。
enum class Mode
{
  kSleep,
  kWake
};

/// 一条白名单配方：只能按 id 启停，不能由客户端改 argv。
struct RecipeSpec
{
  QString id;
  QStringList argv;
  QString cwd;
};

/// 磁盘上的 Stayon 配置。用户文件优先，缺失时从安装样例 / 内置资源拷出。
class Config
{
public:
  /// 加载或创建 `~/.config/stayon/stayon.json`。
  /// @return 成功为 true；失败时 error() 有说明。
  bool Load();

  /// 把当前字段写回用户配置文件。
  bool Save();

  QString error() const { return error_; }

  QString machine() const { return machine_; }
  void set_machine(const QString & name);

  QString param_binding() const { return param_binding_; }

  quint16 hello_port() const { return hello_port_; }
  quint16 api_port() const { return api_port_; }
  double hello_hz() const { return hello_hz_; }
  int session_idle_s() const { return session_idle_s_; }

  QVector<RecipeSpec> recipes() const { return recipes_; }

  QString config_path() const { return config_path_; }
  QString tls_cert_path() const;
  QString tls_key_path() const;

  /// 首次运行时用 openssl 生成自签证书；已存在则跳过。
  /// @return 证书文件可用为 true。
  bool EnsureTlsFiles();

  static QString ConfigDir();

private:
  bool ParseJson(const QByteArray & bytes);
  QByteArray ToJson() const;

  QString error_;
  QString config_path_;
  QString machine_{"nuc"};
  QString param_binding_{"~/.config/omniscope/binding.json"};
  quint16 hello_port_{16999};
  quint16 api_port_{16080};
  double hello_hz_{0.5};
  int session_idle_s_{300};
  QVector<RecipeSpec> recipes_;
};

QString ModeName(Mode mode);
Mode ModeFromName(const QString & name);

}  // namespace stayon

#endif  // STAYON_CONFIG_HPP_
