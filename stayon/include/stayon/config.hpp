#ifndef STAYON_CONFIG_HPP_
#define STAYON_CONFIG_HPP_

#include <QString>
#include <cstdint>

namespace stayon
{

/// 磁盘上的 Stayon 配置。用户文件优先，缺失时从安装样例 / 内置资源拷出。
class Config
{
public:
  bool Load();
  bool Save();

  QString error() const { return error_; }

  QString machine() const { return machine_; }
  void set_machine(const QString & name);

  QString param_binding() const { return param_binding_; }

  quint16 hello_port() const { return hello_port_; }
  quint16 api_port() const { return api_port_; }
  quint16 ws_port() const { return ws_port_; }
  double hello_hz() const { return hello_hz_; }

  QString config_path() const { return config_path_; }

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
  quint16 ws_port_{16081};
  double hello_hz_{0.5};
};

}  // namespace stayon

#endif  // STAYON_CONFIG_HPP_
