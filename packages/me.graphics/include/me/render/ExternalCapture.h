#pragma once
// Graphics debuggers outside the engine (RenderDoc): when the editor or the game was started from one
// (its in-app API is loaded into the process), the Frame Debugger offers a capture there too. The pass
// labels and object names of the engine (ContextSettings::debugMarkers) reach it, so its event list
// reads like the Frame Debugger's tree.
#include <string>

namespace me::render {

struct ExternalCapture {
    /// The name of the attached tool ("RenderDoc"), or empty when none is.
    static std::string tool();
    /// Captures the next frame in the tool. False when no tool is attached.
    static bool trigger();
    /// Captures the tool has made in this session.
    static int captureCount();
    /// Opens the tool's own window on the newest capture (if it is not open already).
    static bool openTool();
};

}  // namespace me::render
