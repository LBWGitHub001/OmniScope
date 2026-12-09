#ifndef STAYON_CLI_HPP_
#define STAYON_CLI_HPP_

#include <QStringList>

namespace stayon
{

/// Host 联调入口。`stayon discover|status|wake|sleep`，不创建托盘。
/// @param args `QCoreApplication::arguments()`，args[0] 为程序名。
/// @return 进程退出码。
int RunCli(const QStringList & args);

}  // namespace stayon

#endif  // STAYON_CLI_HPP_
