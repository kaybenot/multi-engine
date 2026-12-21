#include "me/editor/Git.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "me/core/Log.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t start = s.find_first_not_of(' ');
    return start == std::string::npos ? std::string() : s.substr(start);
}

// "path with \"quotes\"" -> path with "quotes"  (porcelain quotes unusual names)
std::string unquote(std::string s) {
    if (s.size() < 2 || s.front() != '"' || s.back() != '"') return s;
    std::string out;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        if (s[i] == '\\' && i + 2 < s.size()) {
            char n = s[++i];
            out += n == 't' ? '\t' : n == 'n' ? '\n' : n;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string generic(const fs::path& p) {
    std::string s = pathToUtf8(p.lexically_normal().generic_u8string());
    while (s.size() > 1 && s.back() == '/') s.pop_back();
#ifdef _WIN32
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));  // case-insensitive file system
#endif
    return s;
}

}  // namespace

GitClient::GitClient() {
    // Never wait for a password on stdin (there is no terminal); credential helpers with their
    // own window (Git Credential Manager) still work.
#ifdef _WIN32
    _putenv_s("GIT_TERMINAL_PROMPT", "0");
#else
    setenv("GIT_TERMINAL_PROMPT", "0", 1);
#endif
    thread_ = std::thread([this] { worker(); });
}

GitClient::~GitClient() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
        jobs_.clear();
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void GitClient::open(const fs::path& projectRoot) {
    {
        std::lock_guard lock(mutex_);
        jobs_.clear();
        root_ = projectRoot;
        ++generation_;
        refreshQueued_ = false;
    }
    state_ = GitState{};
    statusIndex_.clear();
    lastOutput_.clear();
    refresh();
}

void GitClient::close() {
    std::lock_guard lock(mutex_);
    jobs_.clear();
    root_.clear();
    ++generation_;
    refreshQueued_ = false;
    state_ = GitState{};
    statusIndex_.clear();
}

std::string GitClient::quote(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\"&|<>^%()") == std::string::npos) return arg;
    std::string out = "\"";
    for (char c : arg) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    return out + "\"";
}

std::string GitClient::commandLine(const std::vector<std::string>& args, const fs::path& dir) const {
    // core.quotepath=false: UTF-8 file names as they are (not \305\202 escapes)
    std::string cmd = "git -C " + quoted(dir) + " -c core.quotepath=false";
    for (const auto& a : args) cmd += " " + quote(a);
    return cmd;
}

int GitClient::exec(const std::string& commandLine, std::string& output) {
    output.clear();
    return runCaptured(commandLine, [&](std::string_view line) {
        output.append(line);
        output += '\n';
    });
}

void GitClient::run(std::vector<std::string> args, std::string label, Done onDone) {
    runSequence({std::move(args)}, std::move(label), std::move(onDone));
}

void GitClient::runSequence(std::vector<std::vector<std::string>> commands, std::string label, Done onDone) {
    {
        std::lock_guard lock(mutex_);
        if (root_.empty()) return;
        jobs_.push_back(Job{{}, std::move(commands), std::move(label), std::move(onDone), false, generation_});
    }
    wake_.notify_one();
}

void GitClient::runProgram(std::string commandLine, std::string label, Done onDone) {
    {
        std::lock_guard lock(mutex_);
        if (root_.empty()) return;
        Job job{{}, {}, std::move(label), std::move(onDone), false, generation_};
        job.program = std::move(commandLine);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_one();
}

void GitClient::runIn(const fs::path& dir, std::vector<std::string> args, std::string label, Done onDone) {
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(Job{dir, {std::move(args)}, std::move(label), std::move(onDone), false, generation_});
    }
    wake_.notify_one();
}

void GitClient::refresh() {
    {
        std::lock_guard lock(mutex_);
        if (root_.empty() || refreshQueued_) return;
        refreshQueued_ = true;
        jobs_.push_back(Job{{}, {}, "refresh", {}, true, generation_});
    }
    wake_.notify_one();
}

bool GitClient::busy() const {
    std::lock_guard lock(mutex_);
    return running_ || std::any_of(jobs_.begin(), jobs_.end(), [](const Job& j) { return !j.refreshOnly; });
}

void GitClient::worker() {
    for (;;) {
        Job job;
        fs::path root;  // the worker never reads root_ directly (the UI thread may change it)
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            if (job.refreshOnly) refreshQueued_ = false;
            running_ = !job.refreshOnly;
            label_ = job.label;
            root = root_;
        }
        if (job.dir.empty() && root.empty()) {  // project closed meanwhile
            std::lock_guard lock(mutex_);
            running_ = false;
            continue;
        }
        Result result;
        result.ok = true;
        if (!job.program.empty()) result.ok = exec(job.program, result.output) == 0;
        for (const auto& args : job.commands) {
            std::string out;
            int rc = exec(commandLine(args, job.dir.empty() ? root : job.dir), out);
            result.output += out;
            if (rc != 0) {
                result.ok = false;
                break;
            }
        }
        // Every project job ends with a fresh view of the repository.
        if (job.dir.empty()) {
            result.state = readState(root);
            result.hasState = true;
        }
        result.job = std::move(job);
        std::lock_guard lock(mutex_);
        running_ = false;
        results_.push_back(std::move(result));
    }
}

GitState GitClient::readState(const fs::path& root) const {
    GitState s;
    std::string out;
    s.available = exec("git --version", out) == 0;
    if (!s.available) return s;
    auto git = [&](std::vector<std::string> args) {
        std::string o;
        bool ok = exec(commandLine(args, root), o) == 0;
        return std::make_pair(ok, o);
    };

    auto [isRepo, top] = git({"rev-parse", "--show-toplevel"});
    s.isRepo = isRepo;
    if (!isRepo) return s;
    s.top = pathFromUtf8(trim(top));
    if (auto [ok, b] = git({"symbolic-ref", "--short", "HEAD"}); ok) s.branch = trim(b);
    else if (auto [ok2, h] = git({"rev-parse", "--short", "HEAD"}); ok2) s.branch = "(" + trim(h) + ")";  // detached
    s.hasCommits = git({"rev-parse", "--verify", "--quiet", "HEAD"}).first;
    if (auto [ok, u] = git({"rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{u}"}); ok) {
        s.upstream = trim(u);
        if (auto [ok2, counts] = git({"rev-list", "--left-right", "--count", "@{u}...HEAD"}); ok2)
            std::sscanf(counts.c_str(), "%d %d", &s.behind, &s.ahead);
    }
    if (auto [ok, url] = git({"remote", "get-url", "origin"}); ok) s.remoteUrl = trim(url);

    if (auto [ok, status] = git({"status", "--porcelain=v1", "-uall"}); ok) {
        for (const std::string& line : splitLines(status)) {
            if (line.size() < 4) continue;
            GitChange c;
            c.index = line[0];
            c.worktree = line[1];
            std::string path = line.substr(3);
            if (auto arrow = path.find(" -> "); arrow != std::string::npos) path = path.substr(arrow + 4);  // rename: new name
            c.path = unquote(path);
            s.changes.push_back(std::move(c));
        }
    }
    if (auto [ok, branches] = git({"branch", "--format=%(refname:short)"}); ok)
        for (const std::string& b : splitLines(branches))
            if (!b.empty()) s.branches.push_back(b);
    if (s.hasCommits) {
        auto [ok, log] = git({"log", "--graph", "--all", "--date=short", "-n", "400", "--pretty=format:%x1f%h%x1f%D%x1f%s%x1f%an%x1f%ad"});
        if (ok) {
            for (const std::string& line : splitLines(log)) {
                GitLogLine l;
                size_t sep = line.find('\x1f');
                l.graph = line.substr(0, sep);
                if (sep != std::string::npos) {
                    std::vector<std::string> parts;
                    size_t start = sep + 1;
                    for (;;) {
                        size_t next = line.find('\x1f', start);
                        parts.push_back(line.substr(start, next == std::string::npos ? std::string::npos : next - start));
                        if (next == std::string::npos) break;
                        start = next + 1;
                    }
                    parts.resize(5);
                    l.hash = parts[0];
                    l.refs = parts[1];
                    l.subject = parts[2];
                    l.author = parts[3];
                    l.date = parts[4];
                }
                s.log.push_back(std::move(l));
            }
        }
    }
    return s;
}

void GitClient::rebuildStatusIndex() {
    statusIndex_.clear();
    if (!state_.isRepo) return;
    for (const GitChange& c : state_.changes) {
        fs::path abs = state_.top / pathFromUtf8(c.path);
        statusIndex_[generic(abs)] = c.code();
        // parent folders show that something inside changed
        for (fs::path p = abs.parent_path(); !p.empty() && p != state_.top && p.has_relative_path(); p = p.parent_path()) {
            auto [it, inserted] = statusIndex_.emplace(generic(p), 'M');
            if (!inserted) break;
        }
    }
}

char GitClient::statusOf(const fs::path& absolute) const {
    auto it = statusIndex_.find(generic(absolute));
    return it == statusIndex_.end() ? 0 : it->second;
}

void GitClient::update() {
    std::vector<Result> results;
    uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        results.swap(results_);
        generation = generation_;
    }
    for (Result& r : results) {
        if (r.hasState && r.job.generation == generation) {
            state_ = std::move(r.state);
            rebuildStatusIndex();
        }
        if (r.job.refreshOnly) continue;
        lastOutput_ = r.output;
        std::string text = trim(r.output);
        if (!r.ok) logError("git {}: {}", r.job.label, text.empty() ? "failed" : text);
        else if (!text.empty()) logInfo("git {}: {}", r.job.label, text);
        if (r.job.onDone) r.job.onDone(r.ok, r.output);
    }
}

fs::path GitClient::writeTemp(const std::string& name, const std::string& text) const {
    fs::path dir = root_ / "Library";
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path file = dir / name;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    return file;
}

void initRepository(GitClient& git, const std::filesystem::path& root, const std::filesystem::path& engineDir, bool commit) {
    namespace fs = std::filesystem;
    // .gitignore / .gitattributes from the template if the project has none (older projects)
    for (auto [templ, name] : {std::pair{"gitignore.txt", ".gitignore"}, std::pair{"gitattributes.txt", ".gitattributes"}}) {
        std::error_code ec;
        if (!fs::exists(root / name, ec)) fs::copy_file(engineDir / "templates" / "project" / templ, root / name, ec);
    }
    // runIn: works whether or not this client has the project open (the start screen's has none)
    auto done = [](bool ok, const std::string&) {
        if (ok) logInfo("{}", tr("Git repository created."));
    };
    git.runIn(root, {"init", "-b", "main"}, "init", commit ? GitClient::Done{} : done);
    if (commit) {
        git.runIn(root, {"add", "-A"}, "add");
        git.runIn(root, {"commit", "-q", "-m", "Initial commit"}, "commit", done);
    }
}

}  // namespace me::editor
