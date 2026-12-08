// eg: plain-English shortcuts for everyday git.
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

extern char **environ;

using Args = std::vector<std::string>;

namespace {

const char *HELP_TEXT = R"(eg: plain-English git shortcuts

Starting out
  eg create [name] [--public]  Make this folder a repo on GitHub (private unless --public)

Where am I?
  eg st                        Short status: what changed, which branch
  eg log                       Last 20 commits as a graph
  eg branches                  Branches, most recently used first

Saving work
  eg save "message"            Commit everything with that message
  eg save "message" <file...>  Commit only those files
  eg amend                     Fold staged changes into the last commit (unpushed only)
  eg undo                      Take back the last commit, keeping your changes

Sharing work
  eg sync                      Pull the latest, then push yours
  eg publish                   First push of a new branch

Branches
  eg new <name>                Create a branch and switch to it
  eg go <name>                 Switch to a branch
  eg tidy                      Delete local branches that are already merged

Fixing mistakes
  eg unstage [file...]         Take files out of the next commit (keeps edits)
  eg discard [file...]         Throw away edits to tracked files (asks first)
  eg stash / eg unstash        Set changes aside / bring them back

Anything else is passed to git:  eg diff  ->  git diff
)";

const bool useColor = isatty(STDERR_FILENO);

[[noreturn]] void die(const std::string &message) {
    std::cerr << "eg: " << message << "\n";
    std::exit(1);
}

// Echo each command so the user learns the real git.
void printCommand(const Args &command) {
    std::string line = "→";
    for (const auto &arg : command)
        line += " " + (arg.empty() || arg.find_first_of(" \t'\"") != std::string::npos ? "\"" + arg + "\"" : arg);
    std::cerr << (useColor ? "\033[2m" : "") << line << (useColor ? "\033[0m" : "") << "\n";
}

// No shell involved, so messages and file names need no escaping. Returns -1 if it can't start.
pid_t startProcess(const Args &command, const posix_spawn_file_actions_t *fileActions) {
    std::vector<char *> argv;
    for (const auto &arg : command) argv.push_back(const_cast<char *>(arg.c_str()));
    argv.push_back(nullptr);
    pid_t childPid;
    return posix_spawnp(&childPid, argv[0], fileActions, nullptr, argv.data(), environ) == 0 ? childPid : -1;
}

int waitForExit(pid_t childPid) {
    if (childPid < 0) return 127;  // same code a shell uses for "command not found"
    int status = 0;
    while (waitpid(childPid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int run(const Args &command) {
    printCommand(command);
    pid_t childPid = startProcess(command, nullptr);
    if (childPid < 0) std::cerr << "eg: couldn't run " << command[0] << "\n";
    return waitForExit(childPid);
}

struct Result {
    int exitCode;
    std::string output;
};

// Runs silently and returns stdout without trailing newlines. Used for checks, not real work.
Result capture(const Args &command) {
    int pipeFds[2];
    if (pipe(pipeFds) != 0) return {1, ""};
    const int readEnd = pipeFds[0], writeEnd = pipeFds[1];

    posix_spawn_file_actions_t fileActions;
    posix_spawn_file_actions_init(&fileActions);
    posix_spawn_file_actions_adddup2(&fileActions, writeEnd, STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fileActions, readEnd);
    posix_spawn_file_actions_addclose(&fileActions, writeEnd);
    posix_spawn_file_actions_addopen(&fileActions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t childPid = startProcess(command, &fileActions);
    posix_spawn_file_actions_destroy(&fileActions);
    close(writeEnd);

    std::string output;
    char chunk[4096];
    ssize_t bytesRead;
    while ((bytesRead = read(readEnd, chunk, sizeof chunk)) > 0 || (bytesRead < 0 && errno == EINTR))
        if (bytesRead > 0) output.append(chunk, bytesRead);
    close(readEnd);

    while (!output.empty() && output.back() == '\n') output.pop_back();
    return {waitForExit(childPid), output};
}

bool succeeds(const Args &command) { return capture(command).exitCode == 0; }

bool confirm(const std::string &question) {
    std::cerr << question << " [y/N] ";
    std::string answer;
    if (!std::getline(std::cin, answer)) {
        std::cerr << "\n";
        return false;
    }
    const bool approved = !answer.empty() && (answer[0] == 'y' || answer[0] == 'Y');
    if (!approved) std::cerr << "Cancelled.\n";
    return approved;
}

Args concat(Args base, const Args &extra) {
    base.insert(base.end(), extra.begin(), extra.end());
    return base;
}

std::string joinWords(const Args &words) {
    std::string joined;
    for (const auto &word : words) joined += (joined.empty() ? "" : " ") + word;
    return joined;
}

std::vector<std::string> splitLines(const std::string &text) {
    std::vector<std::string> nonEmptyLines;
    std::istringstream stream(text);
    for (std::string line; std::getline(stream, line);)
        if (!line.empty()) nonEmptyLines.push_back(line);
    return nonEmptyLines;
}

void requireRepo() {
    if (!succeeds({"git", "rev-parse", "--git-dir"})) die("not inside a git repo");
}

bool hasCommits() { return succeeds({"git", "rev-parse", "--verify", "-q", "HEAD"}); }

// Pushed means any remote branch already contains HEAD.
bool isHeadPushed() { return !capture({"git", "branch", "-r", "--contains", "HEAD"}).output.empty(); }

std::string currentFolder() {
    char path[PATH_MAX];
    if (!getcwd(path, sizeof path)) die("can't read the current folder");
    return path;
}

int create(const Args &args) {
    bool isPublic = false;
    std::string repoName;
    for (const auto &arg : args) {
        if (arg == "--public") isPublic = true;
        else if (arg[0] == '-' || !repoName.empty()) die("usage: eg create [name] [--public]");
        else repoName = arg;
    }
    const std::string folder = currentFolder();
    if (repoName.empty()) repoName = folder.substr(folder.find_last_of('/') + 1);
    if (repoName.empty()) die("give the repo a name: eg create <name>");

    if (!succeeds({"gh", "--version"})) die("needs the GitHub CLI: brew install gh, then gh auth login");
    if (!succeeds({"gh", "auth", "status"})) die("not signed in to GitHub: run gh auth login");

    const bool isRepo = succeeds({"git", "rev-parse", "--git-dir"});
    if (isRepo) {
        const std::string repoRoot = capture({"git", "rev-parse", "--show-toplevel"}).output;
        if (repoRoot != folder) die("this folder is inside the repo at " + repoRoot + ": run eg create from there");
        const Result origin = capture({"git", "remote", "get-url", "origin"});
        if (origin.exitCode == 0) die("this repo already has a remote called origin: " + origin.output);
    }

    const std::string visibility = isPublic ? "public" : "private";
    if (!confirm("Create " + visibility + " GitHub repo '" + repoName + "' from " + folder + " and push it?")) return 1;

    if (!isRepo && run({"git", "init", "-b", "main"})) return 1;
    if (!hasCommits()) {
        const bool folderEmpty = capture({"git", "status", "--porcelain", "--untracked-files=all"}).output.empty();
        if (folderEmpty) {
            printCommand({"write", "README.md"});
            std::ofstream("README.md") << "# " << repoName << "\n";
        }
        if (run({"git", "add", "-A"}) || run({"git", "commit", "-m", "Initial commit"})) return 1;
    }
    return run({"gh", "repo", "create", repoName, "--" + visibility, "--source=.", "--remote=origin", "--push"});
}

int save(const Args &args) {
    // The shell strips the quotes, so a quoted message arrives as exactly one argument.
    const std::string message = args.empty() ? "" : args[0];
    if (message.empty()) die("put the message in quotes: eg save \"your message\" [file...]");
    const Args files(args.begin() + 1, args.end());
    if (files.empty()) {
        if (int exitCode = run({"git", "add", "-A"})) return exitCode;
        return run({"git", "commit", "-m", message});
    }
    if (int exitCode = run(concat({"git", "add", "--"}, files))) {
        std::cerr << "eg: if those words were your message, put it in quotes: eg save \"your message\"\n";
        return exitCode;
    }
    // Paths after -- commit only those files, even if other changes are staged.
    return run(concat({"git", "commit", "-m", message, "--"}, files));
}

int amend() {
    requireRepo();
    if (!hasCommits()) die("no commit to amend yet");
    if (isHeadPushed()) die("the last commit is already pushed, so amending it would rewrite shared history. Use eg save for a new commit.");
    return run({"git", "commit", "--amend", "--no-edit"});
}

int undo() {
    requireRepo();
    if (!hasCommits()) die("no commits to undo");
    const std::string lastCommit = capture({"git", "log", "-1", "--format=%h %s"}).output;

    if (!isHeadPushed()) {
        if (!confirm("Undo commit '" + lastCommit + "'? Your changes stay staged.")) return 1;
        if (succeeds({"git", "rev-parse", "--verify", "-q", "HEAD~1"})) return run({"git", "reset", "--soft", "HEAD~1"});
        return run({"git", "update-ref", "-d", "HEAD"});  // first commit has no parent to reset to
    }

    std::cerr << "'" << lastCommit << "' is already pushed, so deleting it would rewrite shared history.\n";
    if (!confirm("Add a new commit that reverses it instead?")) return 1;
    if (int exitCode = run({"git", "revert", "--no-edit", "HEAD"})) return exitCode;
    return confirm("Push the revert now?") ? run({"git", "push"}) : 0;
}

// Not named sync(): that clashes with the POSIX sync() in unistd.h.
int syncBranch() {
    requireRepo();
    if (!succeeds({"git", "rev-parse", "--abbrev-ref", "@{u}"})) die("this branch isn't on GitHub yet: run eg publish");
    if (int exitCode = run({"git", "pull", "--rebase"})) return exitCode;
    return run({"git", "push"});
}

int tidy() {
    requireRepo();
    const std::string currentBranch = capture({"git", "branch", "--show-current"}).output;
    // --format must come before --merged, or git reads it as the commit to compare against.
    const std::string merged = capture({"git", "branch", "--format=%(refname:short)", "--merged"}).output;
    Args branchesToDelete;
    for (const auto &branch : splitLines(merged))
        if (branch != currentBranch && branch != "main" && branch != "master") branchesToDelete.push_back(branch);

    if (branchesToDelete.empty()) {
        std::cout << "Nothing to tidy.\n";
        return 0;
    }
    std::cout << "Merged branches:\n";
    for (const auto &branch : branchesToDelete) std::cout << "  " << branch << "\n";
    if (!confirm("Delete these?")) return 1;
    return run(concat({"git", "branch", "-d"}, branchesToDelete));
}

int discard(const Args &files) {
    const std::string target = files.empty() ? "all tracked files" : joinWords(files);
    if (!confirm("Throw away uncommitted edits to " + target + "? This can't be undone.")) return 1;
    return run(concat({"git", "restore", "--"}, files.empty() ? Args{"."} : files));
}

std::string requireOneArg(const Args &args, const std::string &usage) {
    if (args.size() != 1) die("usage: " + usage);
    return args[0];
}

}  // namespace

int main(int argc, char **argv) {
    const Args allArgs(argv + 1, argv + argc);
    if (allArgs.empty() || allArgs[0] == "help" || allArgs[0] == "-h" || allArgs[0] == "--help") {
        std::cout << HELP_TEXT;
        return 0;
    }
    const std::string command = allArgs[0];
    const Args args(allArgs.begin() + 1, allArgs.end());

    if (command == "create") return create(args);
    if (command == "st") return run(concat({"git", "status", "-sb"}, args));
    if (command == "log") return run(concat({"git", "log", "--oneline", "--graph", "--decorate", "-20"}, args));
    if (command == "branches") return run(concat({"git", "branch", "--sort=-committerdate"}, args));
    if (command == "save") return save(args);
    if (command == "amend") return amend();
    if (command == "undo") return undo();
    if (command == "sync") return syncBranch();
    if (command == "publish") return run({"git", "push", "-u", "origin", "HEAD"});
    if (command == "new") return run({"git", "switch", "-c", requireOneArg(args, "eg new <branch>")});
    if (command == "go") return run({"git", "switch", requireOneArg(args, "eg go <branch>")});
    if (command == "tidy") return tidy();
    if (command == "unstage") return run(concat({"git", "restore", "--staged", "--"}, args.empty() ? Args{"."} : args));
    if (command == "discard") return discard(args);
    if (command == "stash") return run({"git", "stash", "push", "-u"});
    if (command == "unstash") return run({"git", "stash", "pop"});
    return run(concat({"git"}, allArgs));
}
