#ifndef STAYON_CORE_HPP_
#define STAYON_CORE_HPP_

#include "stayon/config.hpp"
#include "stayon/pty_manager.hpp"

#include <QObject>

namespace stayon
{

class ControlServer;
class Presence;
class WsServer;

/// 进程内内核：配置、局域网发现、持久 PTY、HTTP REST 与 WebSocket 服务。
class Core : public QObject
{
  Q_OBJECT

public:
  explicit Core(QObject * parent = nullptr);
  ~Core() override;

  bool Start();

  QString error() const { return error_; }
  Config * config() { return &config_; }
  const Config * config() const { return &config_; }
  PtyManager * pty() { return &pty_; }
  const PtyManager * pty() const { return &pty_; }
  WsServer * ws() { return ws_; }

  bool SetMachine(const QString & name, QString * error = nullptr);
  void Log(const QString & text);

signals:
  void configChanged();
  void ptyChanged();
  void logLine(const QString & line);

private:
  Config config_;
  PtyManager pty_;
  Presence * presence_ = nullptr;
  ControlServer * control_ = nullptr;
  WsServer * ws_ = nullptr;
  QString error_;
};

}  // namespace stayon

#endif  // STAYON_CORE_HPP_
