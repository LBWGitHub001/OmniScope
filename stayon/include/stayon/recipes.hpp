#ifndef STAYON_RECIPES_HPP_
#define STAYON_RECIPES_HPP_

#include "stayon/config.hpp"

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>

namespace stayon
{

/// 按配置拉起 / 停止白名单进程组。仅应在唤起态调用 Start。
class Recipes : public QObject
{
  Q_OBJECT

public:
  explicit Recipes(QObject * parent = nullptr);

  void SetSpecs(const QVector<RecipeSpec> & specs);

  /// @param id 配方名。
  /// @param error 失败原因。
  /// @return 已在跑或拉起成功为 true。
  bool Start(const QString & id, QString * error);

  bool Stop(const QString & id, QString * error);
  bool Restart(const QString & id, QString * error);

  /// 休眠时收掉全部子进程。
  void StopAll();

  bool running(const QString & id) const;
  qint64 pid(const QString & id) const;

  QVector<RecipeSpec> specs() const { return specs_; }

signals:
  void jobsChanged();
  void logMessage(const QString & text);

private:
  struct Job
  {
    RecipeSpec spec;
    QProcess * proc = nullptr;
  };

  Job * Find(const QString & id);
  const Job * Find(const QString & id) const;
  void KillGroup(QProcess * proc);

  QVector<RecipeSpec> specs_;
  QHash<QString, Job> jobs_;
};

}  // namespace stayon

#endif  // STAYON_RECIPES_HPP_
