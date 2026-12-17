# Mini Git

A C++17 command-line version control system with SHA-1 objects, a staging index, commits, and local branches.

## Build

On Linux, install a C++17 compiler, Make, OpenSSL development headers, and GNU diff. On Debian or Ubuntu the development package is `libssl-dev`. Python 3 runs the tests.

```sh
make
make test
```

The executable is `build/minigit`. The example assumes it is on PATH. Run commands inside the directory you want to track.

```sh
minigit init
printf 'first version\n' > notes.txt
minigit add notes.txt
minigit diff --staged
minigit commit -m "Add notes"
minigit branch draft
minigit checkout draft
printf 'second version\n' > notes.txt
minigit diff
minigit add notes.txt
minigit commit -m "Revise notes"
minigit log
minigit checkout main
```

| Command | Behavior |
| --- | --- |
| `init` | Create a repository with an empty `main` branch in the current directory. |
| `add FILE [FILE ...]` | Stage regular files by path. Remove a tracked file from disk and add its path to stage the deletion. |
| `commit -m MESSAGE` | Commit exactly what is staged and advance the current branch. |
| `log` | Walk the current branch's commits from newest to oldest. |
| `branch [NAME]` | List branches with the current one marked, or create a branch at the current commit. |
| `checkout NAME` | Switch to a branch and update tracked files and the index. |
| `diff [--staged]` | Show unified worktree changes against the index, or staged changes against the current commit. |

Checkout checks that tracked files and the staging index match the current commit. It refuses to overwrite an untracked path. Unrelated untracked files remain in place. Supported worktree entries are regular files. Directory changes can be represented with individual file adds and deletions. A checkout that requires replacing a directory with a file or a file with a directory is refused.

This implementation uses its own `.minigit` repository format. Branches are local, each commit has at most one parent, and there is no merge, remote, ignore-file, or file-mode tracking support. [Object model](docs/object-model.md)
