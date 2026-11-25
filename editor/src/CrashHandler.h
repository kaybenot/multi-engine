#pragma once
// Keeping a failure in one part of the engine from taking the whole editor down, without
// slowing anything down while nothing fails (no checks on the normal path):
//
//  1. UI mistakes (unbalanced ImGui Push/Pop, ...): ImGui's error recovery reports them in the
//     console and repairs the UI state instead of asserting (set up in main.cpp).
//  2. C++ exceptions in a panel, a module or play mode: caught at that boundary
//     (EditorApp::guard), the UI state is restored, the module is switched off / play stops.
//  3. Hardware faults (access violation, division by zero) in play mode or in a module, on
//     Windows: caught the same way through structured exception handling (runProtected), with
//     a crash report. The process may be damaged afterwards, so the editor says so: save, restart.
//  4. Anything else (a crash outside those boundaries): the crash handler writes a report
//     (and a minidump on Windows) into the editor's user folder and an emergency copy of the
//     unsaved scene, which the editor offers to restore at the next start.
#include <filesystem>
#include <functional>
#include <string>

namespace me::editor {

// `emergency` runs when the process is about to die (best effort: keep it simple).
void installCrashHandler(const std::filesystem::path& reportDir, std::function<void()> emergency);
// quiet: no message box after a crash, only the report file (the editor in the background, docs/design/agent-mode.md).
void setCrashMessageQuiet(bool quiet);

// Runs fn(context). Returns false if it hit a hardware fault (Windows; elsewhere it just runs
// fn) and describes it in `fault`. C++ exceptions pass through to the caller.
bool runProtected(void (*fn)(void*), void* context, std::string& fault);

// Writes a crash report for a fault caught by runProtected (Windows: minidump of the moment).
std::filesystem::path lastFaultReport();

}  // namespace me::editor
