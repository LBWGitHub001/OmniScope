#ifndef STAYON_CORE_HPP_
#define STAYON_CORE_HPP_

#include "stayon/config.hpp"
#include "stayon/recipes.hpp"

#include <QElapsedTimer>
#include <QObject>

namespace stayon
{

class ControlServer;
class Presence;

/// 进程内内核：配置、两态、配方、空闲回收。Presence / TLS 由它拉起。
class Core : public QObject
{
  Q_OBJECT

public:
  explicit Core(QObject * parent = nullptr);
  ~Core() override;

  /// 读配置、确保证书、启动宣告和 TLS 口。失败时 error() 有说明。
  bool Start();

  QString error() const { return error_; }
  Config * config() { return &config_; }
  const Config * config() const { return &config_; }
  Recipes * recipes() { return &recipes_; }
  const Recipes * recipes() const { return &recipes_; }

  Mode mode() const { return mode_; }
  bool Wake(QString * error = nullptr);
  bool Sleep();

  /// 本机操作或远程写操作刷新空闲计时。GET /v1/status 不刷新。
  void TouchActivity();

  bool SetMachine(const QString & name, QString * error = nullptr);

  /// 写一行设置窗日志。带上本地时分秒。
  void Log(const QString & text);

signals:
  void modeChanged(stayon::Mode mode);
  void configChanged();
  void jobsChanged();
  void logLine(const QString & line);

private slots:
  void OnIdleTick();

private:
  Config config_;
  Recipes recipes_;
  Presence * presence_ = nullptr;
  ControlServer * control_ = nullptr;
  Mode mode_ = Mode::kSleep;
  QElapsedTimer idle_;
  QString error_;
};

}  // namespace stayon

#endif  // STAYON_CORE_HPP_
