#include "stayon/recipes.hpp"

#include <csignal>
#include <unistd.h>

namespace stayon
{
namespace
{

/// 子进程进入独立进程组，休眠时可以整组 SIGTERM，避免只杀掉外壳。
class GroupedProcess : public QProcess
{
public:
  explicit GroupedProcess(QObject * parent = nullptr) : QProcess(parent) {}

protected:
  void setupChildProcess() override { ::setpgid(0, 0); }
};

}  // namespace

Recipes::Recipes(QObject * parent) : QObject(parent) {}

void Recipes::SetSpecs(const QVector<RecipeSpec> & specs)
{
  specs_ = specs;
}

Recipes::Job * Recipes::Find(const QString & id)
{
  auto it = jobs_.find(id);
  return it == jobs_.end() ? nullptr : &it.value();
}

const Recipes::Job * Recipes::Find(const QString & id) const
{
  auto it = jobs_.find(id);
  return it == jobs_.end() ? nullptr : &it.value();
}

bool Recipes::running(const QString & id) const
{
  const Job * job = Find(id);
  return job && job->proc && job->proc->state() != QProcess::NotRunning;
}

qint64 Recipes::pid(const QString & id) const
{
  const Job * job = Find(id);
  return (job && job->proc) ? job->proc->processId() : 0;
}

void Recipes::KillGroup(QProcess * proc)
{
  if (!proc || proc->state() == QProcess::NotRunning) return;
  const qint64 pid = proc->processId();
  if (pid > 0) ::kill(static_cast<pid_t>(-pid), SIGTERM);
  if (!proc->waitForFinished(2000)) {
    if (pid > 0) ::kill(static_cast<pid_t>(-pid), SIGKILL);
    proc->waitForFinished(1000);
  }
}

bool Recipes::Start(const QString & id, QString * error)
{
  RecipeSpec spec;
  bool found = false;
  for (const RecipeSpec & s : specs_) {
    if (s.id == id) {
      spec = s;
      found = true;
      break;
    }
  }
  if (!found) {
    if (error) *error = QStringLiteral("未知配方");
    return false;
  }
  Job * existing = Find(id);
  if (existing && existing->proc &&
      existing->proc->state() != QProcess::NotRunning) {
    return true;
  }
  auto * proc = new GroupedProcess(this);
  if (!spec.cwd.isEmpty()) proc->setWorkingDirectory(spec.cwd);
  QStringList args = spec.argv;
  const QString program = args.takeFirst();
  connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
          this, [this](int, QProcess::ExitStatus) { emit jobsChanged(); });
  proc->start(program, args);
  if (!proc->waitForStarted(3000)) {
    if (error) *error = proc->errorString();
    proc->deleteLater();
    return false;
  }
  Job job;
  job.spec = spec;
  job.proc = proc;
  jobs_.insert(id, job);
  emit logMessage(QStringLiteral("配方启动 %1 pid=%2").arg(id).arg(proc->processId()));
  emit jobsChanged();
  return true;
}

bool Recipes::Stop(const QString & id, QString * error)
{
  Job * job = Find(id);
  if (!job || !job->proc) {
    if (error) *error = QStringLiteral("未在运行");
    return false;
  }
  KillGroup(job->proc);
  job->proc->deleteLater();
  job->proc = nullptr;
  emit logMessage(QStringLiteral("配方停止 %1").arg(id));
  emit jobsChanged();
  return true;
}

bool Recipes::Restart(const QString & id, QString * error)
{
  Job * job = Find(id);
  if (job && job->proc) KillGroup(job->proc);
  if (job && job->proc) {
    job->proc->deleteLater();
    job->proc = nullptr;
  }
  return Start(id, error);
}

void Recipes::StopAll()
{
  bool any = false;
  for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
    if (it->proc) {
      KillGroup(it->proc);
      it->proc->deleteLater();
      it->proc = nullptr;
      any = true;
    }
  }
  if (any) emit logMessage(QStringLiteral("已停止全部配方"));
  emit jobsChanged();
}

}  // namespace stayon
