#include "repository.hpp"

#include <chrono>
#include <iostream>
#include <optional>
#include <sys/wait.h>

namespace {
using namespace mini;

void init() {
    const auto dir = fs::current_path() / metadata;
    const auto status = fs::symlink_status(dir);
    if (fs::exists(status)) {
        if (!fs::is_directory(status) || !fs::is_regular_file(fs::symlink_status(dir / "HEAD"))) {
            throw std::runtime_error("Existing .minigit is not an initialized repository");
        }
        std::cout << "Repository already initialized\n";
        return;
    }
    if (!fs::create_directory(dir)) throw std::runtime_error("Could not create repository");
    const Lock lock(dir / "lock");
    fs::create_directories(dir / "objects");
    fs::create_directories(dir / "refs" / "heads");
    replace(dir / "index", "");
    replace(dir / "refs" / "heads" / "main", "\n");
    replace(dir / "HEAD", "ref: refs/heads/main\n");
    std::cout << "Initialized .minigit\n";
}

std::string blobId(std::string_view bytes) {
    auto framed = "blob " + std::to_string(bytes.size()) + '\0';
    framed.append(bytes);
    return sha1(framed);
}

void add(Repository& repo, const std::vector<std::string>& paths) {
    auto index = repo.index();
    const auto committed = repo.snapshot(repo.tip(repo.head()));
    for (const auto& argument : paths) {
        const auto name = repo.relative(argument);
        const auto current = repo.status(name);
        if (fs::is_regular_file(current)) {
            index[name] = repo.store("blob", read(repo.root / name));
        } else if (current.type() == fs::file_type::not_found && (index.count(name) || committed.count(name))) {
            index.erase(name);
        } else {
            throw std::runtime_error("Expected a regular or removed tracked file: " + name);
        }
    }
    validateTree(index);
    repo.saveIndex(index);
}

void commit(Repository& repo, const std::string& message) {
    if (message.empty()) throw std::runtime_error("Commit message cannot be empty");
    const auto branch = repo.head();
    const auto parent = repo.tip(branch);
    const auto index = repo.index();
    if (index == repo.snapshot(parent)) throw std::runtime_error("Nothing staged");
    for (const auto& item : index) repo.load("blob", item.second);
    const auto tree = repo.store("tree", encodeTree(index));
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto id = repo.store("commit", encodeCommit({tree, parent, std::to_string(now), message}));
    replace(repo.ref(branch), id + "\n");
    std::cout << "[" << branch << " " << id << "] " << message << '\n';
}

void log(const Repository& repo) {
    for (auto id = repo.tip(repo.head()); !id.empty();) {
        const auto commit = repo.commit(id);
        std::cout << "commit " << id << "\nTime: " << commit.time << "\n\n" << commit.message << "\n\n";
        id = commit.parent;
    }
}

void branch(Repository& repo, const std::optional<std::string>& name) {
    const auto current = repo.head();
    if (name) {
        const auto ref = repo.ref(*name);
        if (fs::exists(fs::symlink_status(ref))) throw std::runtime_error("Branch already exists");
        const auto tip = repo.tip(current);
        if (tip.empty()) throw std::runtime_error("Create a commit first");
        replace(ref, tip + "\n");
        return;
    }
    std::vector<std::string> names;
    for (const auto& item : fs::directory_iterator(repo.dir / "refs" / "heads")) {
        if (item.is_regular_file()) names.push_back(item.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    for (const auto& item : names) std::cout << (item == current ? "* " : "  ") << item << '\n';
}

void checkout(Repository& repo, const std::string& branchName) {
    const auto active = repo.head();
    const auto target = repo.snapshot(repo.tip(branchName));
    if (branchName == active) return;
    const auto current = repo.snapshot(repo.tip(active));
    if (repo.index() != current) throw std::runtime_error("Checkout would discard staged changes");
    for (const auto& [name, id] : current) {
        if (!fs::is_regular_file(repo.status(name)) || blobId(read(repo.root / name)) != id) {
            throw std::runtime_error("Checkout would discard local changes: " + name);
        }
    }

    // Preflight every destination and load changed blobs before touching the worktree.
    std::vector<std::pair<std::string, std::string>> writes;
    for (const auto& [name, id] : target) {
        const auto old = current.find(name);
        if (old != current.end() && old->second == id) continue;
        const auto status = repo.status(name);
        if (old == current.end() && status.type() != fs::file_type::not_found) {
            throw std::runtime_error("Checkout would replace an untracked path: " + name);
        }
        writes.emplace_back(name, repo.load("blob", id));
    }

    for (const auto& [name, bytes] : writes) {
        const auto destination = repo.root / name;
        fs::create_directories(destination.parent_path());
        replace(destination, bytes);
    }
    for (const auto& entry : current) {
        if (!target.count(entry.first)) fs::remove(repo.root / entry.first);
    }
    repo.saveIndex(target);
    replace(repo.dir / "HEAD", "ref: refs/heads/" + branchName + "\n");
    std::cout << "Switched to " << branchName << '\n';
}

void printDiff(const Repository& repo, const std::string& name,
               const std::optional<std::string>& old, const std::optional<std::string>& next) {
    if (old == next) return;
    std::cout << "diff -- " << name << '\n' << std::flush;
    if (!old) std::cout << "new file\n" << std::flush;
    if (!next) std::cout << "deleted file\n" << std::flush;
    const Temporary before(repo.dir, old.value_or(""));
    const Temporary after(repo.dir, next.value_or(""));
    const auto oldLabel = old ? "a/" + name : "/dev/null";
    const auto nextLabel = next ? "b/" + name : "/dev/null";
    const auto child = ::fork();
    if (child < 0) throw osError("Start diff");
    if (child == 0) {
        // Pass paths as arguments directly, including filenames with spaces.
        ::execlp("diff", "diff", "-u", "--label", oldLabel.c_str(), "--label", nextLabel.c_str(),
                 "--", before.path().c_str(), after.path().c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) throw osError("Wait for diff");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) > 1) throw std::runtime_error("diff failed (GNU diff is required)");
}

void diff(const Repository& repo, bool staged) {
    const auto index = repo.index();
    if (staged) {
        const auto previous = repo.snapshot(repo.tip(repo.head()));
        auto paths = previous;
        paths.insert(index.begin(), index.end());
        const auto content = [&](const Tree& tree, const std::string& path) -> std::optional<std::string> {
            const auto item = tree.find(path);
            if (item == tree.end()) return std::nullopt;
            return repo.load("blob", item->second);
        };
        for (const auto& entry : paths) {
            const auto& path = entry.first;
            const auto old = previous.find(path);
            const auto next = index.find(path);
            if (old != previous.end() && next != index.end() && old->second == next->second) continue;
            printDiff(repo, path, content(previous, path), content(index, path));
        }
    } else {
        for (const auto& [name, id] : index) {
            const auto status = repo.status(name);
            if (status.type() == fs::file_type::not_found) {
                printDiff(repo, name, repo.load("blob", id), std::nullopt);
            } else if (fs::is_regular_file(status)) {
                printDiff(repo, name, repo.load("blob", id), read(repo.root / name));
            } else {
                throw std::runtime_error("Not a regular file: " + name);
            }
        }
    }
}
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) throw std::runtime_error("Usage: minigit init|add|commit|log|branch|checkout|diff");
        const std::string command = argv[1];
        if (command == "init" && argc == 2) {
            init();
            return 0;
        }
        Repository repo;
        if (command == "add" && argc >= 3) add(repo, std::vector<std::string>(argv + 2, argv + argc));
        else if (command == "commit" && argc == 4 && std::string_view(argv[2]) == "-m") commit(repo, argv[3]);
        else if (command == "log" && argc == 2) log(repo);
        else if (command == "branch" && argc <= 3) branch(repo, argc == 3 ? std::optional<std::string>(argv[2]) : std::nullopt);
        else if (command == "checkout" && argc == 3) checkout(repo, argv[2]);
        else if (command == "diff" && (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--staged"))) diff(repo, argc == 3);
        else throw std::runtime_error("Unknown command or invalid arguments");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "minigit: " << error.what() << '\n';
        return 1;
    }
}
