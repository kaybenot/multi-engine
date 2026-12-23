#pragma once
// The .NET SDK on this computer: the game's scripts are compiled with it ("dotnet build"). The runtime alone is not enough.
#include <string>
#include <string_view>

namespace me::editor {

// The oldest major version that builds the scripts (TargetFramework in templates/project/Scripts/Directory.Build.props).
inline constexpr int kDotNetSdkMajor = 11;

struct DotNetSdks {
    int newestMajor = 0;  // 0: no SDK (or no dotnet at all)
    std::string newest;   // "9.0.321"; empty: none
    bool enough() const { return newestMajor >= kDotNetSdkMajor; }
};

// Reads a line of `dotnet --list-sdks` ("9.0.321 [C:\Program Files\dotnet\sdk]") into `sdks`, which keeps the newest.
void addSdkLine(DotNetSdks& sdks, std::string_view line);
// Runs `dotnet --list-sdks` (about 0.1 s: call it on a worker thread).
DotNetSdks findDotNetSdks();
// What is missing and what was found, for the user.
std::string dotNetSdkProblem(const DotNetSdks& sdks);
// The download page of the SDK the engine needs.
std::string dotNetSdkUrl();

}  // namespace me::editor
