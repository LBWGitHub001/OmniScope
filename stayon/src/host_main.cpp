#include "stayon/cli.hpp"

#include <QCoreApplication>

int main(int argc, char * argv[])
{
  QCoreApplication app(argc, argv);
  app.setApplicationName(QStringLiteral("stayon-host"));
  app.setApplicationVersion(QStringLiteral(STAYON_VERSION));
  return stayon::RunCli(app.arguments());
}
