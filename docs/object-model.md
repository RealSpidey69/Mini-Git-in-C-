# Object model

Mini Git stores content in immutable files and keeps branch pointers and the staging index in mutable metadata.

```mermaid
flowchart LR
  HEAD --> Ref[Branch ref]
  Ref --> Commit
  Commit -->|parent| Earlier[Earlier commit]
  Commit -->|tree| Tree
  Tree -->|file paths| Blob
  Index -->|staged paths| Blob
  Worktree -->|add| Index
  Index -->|commit| Tree
```

## Object identity

An object is the byte sequence `TYPE SPACE PAYLOAD_LENGTH NUL PAYLOAD`. The length is the base-10 payload size in bytes. The object ID is the lowercase hexadecimal SHA-1 of the whole sequence. The first two characters select a directory and the remaining 38 name the file. For example, object ID `abcdef0123456789abcdef0123456789abcdef01` lives under `objects/ab/cdef0123456789abcdef0123456789abcdef01`.

Objects are stored uncompressed. Reads verify the hash and the expected header. If a new write hashes to an existing name, the existing bytes must match. SHA-1 is used for object identity in this exercise. The format has no signatures or trust protocol.

| Type | Payload |
| --- | --- |
| blob | Exact file bytes, including NUL bytes and line endings. Two files with the same content can reference the same blob. |
| tree | A flat snapshot of all tracked files. Every line is a 40-character blob ID, a space, a repository-relative path, and LF. Entries are ordered by path. |
| commit | A tree ID, optional parent ID, Unix timestamp in seconds, and the commit message. |

A root commit uses an empty parent field. The blank line separates metadata from the message, which can span multiple lines.

```text
tree TREE_ID
parent PARENT_ID
time UNIX_SECONDS

Commit message
```

Tree paths can contain spaces. Paths cannot contain NUL or line breaks, be absolute, or contain traversal components or repository metadata directories.

## Mutable metadata

```text
.minigit/
  HEAD
  index
  lock
  objects/
  refs/heads/main
```

- **HEAD** contains a symbolic pointer such as `ref: refs/heads/main` followed by LF.
- **Branch refs** store one commit ID followed by LF. An empty line represents the unborn branch created by init.
- **The index** uses the tree payload format. It is a complete staged snapshot, so removing a tracked path from the index stages its deletion.
- **The lock** serializes CLI commands against the same repository.

`add` hashes the specified file bytes and updates the index. `commit` saves the index as a tree, links to the current tip, and moves the branch ref after writing the objects. `log` follows parent IDs. `checkout` preflights the destination and restores changed files before writing the index and HEAD. Default `diff` compares tracked worktree contents with the index. `diff --staged` compares the index with the committed tree. GNU diff renders the per-file unified patches.

Objects and individual metadata files are published via same-directory renames. Checkout updates several paths and has no crash journal. An interruption during checkout can leave a partially updated worktree. The format does not garbage-collect unreferenced objects.
