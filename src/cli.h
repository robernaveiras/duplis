#pragma once

#include <QStringList>

namespace Cli {

// Returns true when arguments request a display-less command (--help, --version, scan, cache).
bool isHeadlessCommand(int argc, char *argv[]);

// Executes a headless CLI command and returns 0 on success, 1 on error.
int runHeadless(int argc, char *argv[]);

// Extracts folder paths passed for GUI launch (e.g. `duplis open /path` or `duplis /path`).
QStringList guiFoldersFromArgs(const QStringList &args);

}  // namespace Cli
