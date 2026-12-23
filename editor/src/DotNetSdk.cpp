#include "DotNetSdk.h"

#include <charconv>

#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {

void addSdkLine(DotNetSdks& sdks, std::string_view line) {
    int major = 0;
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), major);
    // an error message of dotnet does not start with "<number>."
    if (error != std::errc() || end == line.data() + line.size() || *end != '.') return;
    if (major < sdks.newestMajor) return;
    sdks.newestMajor = major;  // the list is sorted: the last of the same major is the newest
    sdks.newest = std::string(line.substr(0, line.find(' ')));
}

DotNetSdks findDotNetSdks() {
    DotNetSdks sdks;
    runCaptured("dotnet --list-sdks", [&](std::string_view line) { addSdkLine(sdks, line); });
    return sdks;
}

std::string dotNetSdkProblem(const DotNetSdks& sdks) {
    if (sdks.newest.empty()) return trf("The .NET SDK is not installed. C# scripts need .NET SDK {} or newer.", kDotNetSdkMajor);
    return trf("The newest .NET SDK on this computer is {}. C# scripts need .NET SDK {} or newer.", sdks.newest, kDotNetSdkMajor);
}

std::string dotNetSdkUrl() { return "https://dotnet.microsoft.com/download/dotnet/" + std::to_string(kDotNetSdkMajor) + ".0"; }

}  // namespace me::editor
