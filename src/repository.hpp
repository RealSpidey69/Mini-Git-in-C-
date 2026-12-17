#pragma once

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <map>
#include <openssl/evp.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/file.h>
#include <unistd.h>
#include <vector>

namespace mini {
namespace fs = std::filesystem;
using Tree = std::map<std::string, std::string>;
inline const std::string metadata = ".minigit";

inline std::system_error osError(const char* message) {
    return {errno, std::generic_category(), message};
}

inline std::string read(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open " + file.string());
    std::string result;
    char chunk[16384];
    while (input.read(chunk, sizeof chunk) || input.gcount()) result.append(chunk, input.gcount());
    if (!input.eof() || input.bad()) throw std::runtime_error("Cannot read " + file.string());
    return result;
}

class Temporary {
    fs::path path_;
public:
    Temporary(const fs::path& parent, std::string_view bytes) {
        auto name = (parent / ".minigit-tmp-XXXXXX").string();
        const int fd = ::mkstemp(name.data());
        if (fd < 0) throw osError("Create temporary file");
        path_ = name;
        try {
            while (!bytes.empty()) {
                const auto n = ::write(fd, bytes.data(), bytes.size());
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) throw osError("Write temporary file");
                bytes.remove_prefix(static_cast<std::size_t>(n));
            }
        } catch (...) {
            ::close(fd);
            ::unlink(path_.c_str());
            throw;
        }
        if (::close(fd) < 0) {
            auto error = osError("Close temporary file");
            ::unlink(path_.c_str());
            throw error;
        }
    }
    ~Temporary() { if (!path_.empty()) ::unlink(path_.c_str()); }
    Temporary(const Temporary&) = delete;
    Temporary& operator=(const Temporary&) = delete;
    const fs::path& path() const { return path_; }
    void publish(const fs::path& destination) {
        fs::rename(path_, destination);
        path_.clear();
    }
};

inline void replace(const fs::path& destination, std::string_view bytes) {
    Temporary temporary(destination.parent_path(), bytes);
    temporary.publish(destination);
}

inline std::string sha1(std::string_view bytes) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest, &size, EVP_sha1(), nullptr) != 1 || size != 20) {
        throw std::runtime_error("SHA-1 unavailable");
    }
    constexpr auto digits = "0123456789abcdef";
    std::string id;
    for (unsigned i = 0; i < size; ++i) {
        id += digits[digest[i] >> 4];
        id += digits[digest[i] & 15];
    }
    return id;
}

inline bool validId(std::string_view id) {
    return id.size() == 40 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

inline void validateBranch(const std::string& name) {
    constexpr auto allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    if (name.empty() || name.size() > 100 || name[0] == '-' || name.find_first_not_of(allowed) != name.npos) {
        throw std::runtime_error("Invalid branch name");
    }
}

inline void validatePath(const std::string& name) {
    const fs::path path(name);
    if (name.empty() || path.is_absolute() || path.generic_string() != name ||
        name.find_first_of("\r\n") != name.npos || name.find('\0') != name.npos) {
        throw std::runtime_error("Invalid tracked path: " + name);
    }
    for (const auto& part : path) {
        if (part.empty() || part == ".." || part == "." || part == metadata || part == ".git") {
            throw std::runtime_error("Invalid tracked path: " + name);
        }
    }
}

inline void validateTree(const Tree& tree) {
    for (const auto& [name, id] : tree) {
        validatePath(name);
        if (!validId(id)) throw std::runtime_error("Invalid blob ID");
        for (auto parent = fs::path(name).parent_path(); !parent.empty(); parent = parent.parent_path()) {
            if (tree.count(parent.generic_string())) throw std::runtime_error("Path is both a file and a directory");
        }
    }
}

inline std::string encodeTree(const Tree& tree) {
    std::string bytes;
    for (const auto& [name, id] : tree) bytes += id + " " + name + "\n";
    return bytes;
}

inline Tree decodeTree(const std::string& bytes) {
    Tree tree;
    std::size_t begin = 0;
    while (begin < bytes.size()) {
        const auto end = bytes.find('\n', begin);
        if (end == bytes.npos || end - begin < 42 || bytes[begin + 40] != ' ') {
            throw std::runtime_error("Invalid tree or index entry");
        }
        const auto path = bytes.substr(begin + 41, end - begin - 41);
        const auto id = bytes.substr(begin, 40);
        if (!tree.emplace(path, id).second) throw std::runtime_error("Duplicate tracked path");
        begin = end + 1;
    }
    validateTree(tree);
    return tree;
}

struct Commit {
    std::string tree;
    std::string parent;
    std::string time;
    std::string message;
};

inline std::string encodeCommit(const Commit& commit) {
    return "tree " + commit.tree + "\nparent " + commit.parent + "\ntime " + commit.time + "\n\n" + commit.message;
}

inline Commit decodeCommit(const std::string& bytes) {
    const auto first = bytes.find('\n');
    const auto second = first == bytes.npos ? bytes.npos : bytes.find('\n', first + 1);
    const auto third = second == bytes.npos ? bytes.npos : bytes.find('\n', second + 1);
    if (third == bytes.npos || third + 1 >= bytes.size() || bytes[third + 1] != '\n' ||
        bytes.compare(0, 5, "tree ") != 0 || bytes.compare(first + 1, 7, "parent ") != 0 ||
        bytes.compare(second + 1, 5, "time ") != 0 || first != 45 || second < first + 8 || third < second + 7) {
        throw std::runtime_error("Invalid commit object");
    }
    Commit result{bytes.substr(5, 40), bytes.substr(first + 8, second - first - 8),
                  bytes.substr(second + 6, third - second - 6), bytes.substr(third + 2)};
    if (!validId(result.tree) || (!result.parent.empty() && !validId(result.parent)) ||
        result.time.find_first_not_of("0123456789") != result.time.npos) {
        throw std::runtime_error("Invalid commit metadata");
    }
    return result;
}

class Lock {
    int fd_;
public:
    explicit Lock(const fs::path& path) : fd_(::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600)) {
        if (fd_ < 0) throw osError("Open repository lock");
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            auto error = osError("Lock repository");
            ::close(fd_);
            throw error;
        }
    }
    ~Lock() { ::close(fd_); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};

class Repository {
    static fs::path discover() {
        auto path = fs::current_path();
        while (true) {
            if (fs::is_directory(fs::symlink_status(path / metadata))) return path;
            if (path == path.parent_path()) throw std::runtime_error("Run minigit init first");
            path = path.parent_path();
        }
    }
    static std::string line(const fs::path& file) {
        auto value = read(file);
        if (value.empty() || value.back() != '\n') throw std::runtime_error("Invalid metadata: " + file.string());
        value.pop_back();
        return value;
    }
    fs::path objectPath(const std::string& id) const {
        if (!validId(id)) throw std::runtime_error("Invalid object ID");
        return dir / "objects" / id.substr(0, 2) / id.substr(2);
    }
public:
    const fs::path root = discover();
    const fs::path dir = root / metadata;
    Lock lock{dir / "lock"};

    std::string store(const std::string& type, std::string_view payload) {
        auto bytes = type + " " + std::to_string(payload.size()) + '\0';
        bytes.append(payload);
        const auto id = sha1(bytes);
        const auto path = objectPath(id);
        fs::create_directories(path.parent_path());
        if (!fs::exists(path)) replace(path, bytes);
        else if (read(path) != bytes) throw std::runtime_error("Object collision or corruption: " + id);
        return id;
    }

    std::string load(const std::string& type, const std::string& id) const {
        const auto bytes = read(objectPath(id));
        const auto end = bytes.find('\0');
        if (end == bytes.npos || sha1(bytes) != id ||
            bytes.substr(0, end) != type + " " + std::to_string(bytes.size() - end - 1)) {
            throw std::runtime_error("Invalid " + type + " object " + id);
        }
        return bytes.substr(end + 1);
    }

    fs::path ref(const std::string& name) const {
        validateBranch(name);
        return dir / "refs" / "heads" / name;
    }
    std::string head() const {
        auto value = line(dir / "HEAD");
        constexpr std::string_view prefix = "ref: refs/heads/";
        if (value.compare(0, prefix.size(), prefix) != 0) throw std::runtime_error("Invalid HEAD");
        auto branch = value.substr(prefix.size());
        validateBranch(branch);
        return branch;
    }
    std::string tip(const std::string& branch) const {
        const auto value = line(ref(branch));
        if (!value.empty() && !validId(value)) throw std::runtime_error("Invalid branch ref");
        return value;
    }
    Commit commit(const std::string& id) const { return decodeCommit(load("commit", id)); }
    Tree snapshot(const std::string& id) const {
        return id.empty() ? Tree{} : decodeTree(load("tree", commit(id).tree));
    }
    Tree index() const { return decodeTree(read(dir / "index")); }
    void saveIndex(const Tree& tree) { replace(dir / "index", encodeTree(tree)); }

    std::string relative(const std::string& argument) const {
        const auto path = fs::absolute(argument).lexically_normal().lexically_relative(root).generic_string();
        validatePath(path);
        return path;
    }

    fs::file_status status(const std::string& name) const {
        validatePath(name);
        auto path = root;
        for (const auto& part : fs::path(name)) {
            path /= part;
            const auto current = fs::symlink_status(path);
            if (fs::is_symlink(current)) throw std::runtime_error("Symbolic links are unsupported: " + name);
            if (path == root / name || !fs::exists(current)) return current;
            if (!fs::is_directory(current)) throw std::runtime_error("Non-directory parent: " + name);
        }
        throw std::runtime_error("Invalid worktree path");
    }
};
}
