#pragma once
// Crash reports of a built game (GameClient, GameServer): a crash (an invalid pointer, a fault in a graphics driver, a
// C++ exception nobody caught, abort) writes crash-<date>.txt (what, in which module, the call stack) and
// crash-<date>.dmp (a minidump, Windows) into a folder, adds a line to the log and, for a client with a window, shows a
// message where the report is. A player sends the two files; the developer opens the .dmp in Visual Studio / WinDbg
// next to the .pdb files of the same engine build.
//
// Costs nothing while the game runs: it only registers handlers; symbols are loaded and files written after a crash.
#include <filesystem>
#include <string>

namespace me {

// productName: in the report and the message ("MMOGame"). showMessage: a message box after a crash (a client with a
// window; never a server or a background client).
void installGameCrashHandler(const std::filesystem::path& reportDir, const std::string& productName, bool showMessage);

}  // namespace me
