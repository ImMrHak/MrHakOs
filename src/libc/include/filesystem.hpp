#ifndef _LIBC_FILESYSTEM_H
#define _LIBC_FILESYSTEM_H

#include <stdint.h>
#include <heap.hpp>

// Unix-style filesystem in memory. Everything disappears at power-off, unless the
// user has asked for encrypted storage: keep.cpp then saves what has changed.

// Who is acting. Each task has its own; uid 0 may do everything. The checks are
// made here and in the commands. They separate users from each other's files, but
// all code still runs inside the kernel, so they are no defence against a bug.
struct Cred { uint16_t uid, gid; bool sudoer; };
extern Cred g_cred;
struct Fence;              // what a program may reach: fence.hpp
extern Fence* g_fence;
struct AsRoot { // for the system's own reads of protected files
    Cred saved;
    Fence* fence;
    AsRoot() : saved(g_cred), fence(g_fence) { g_cred = {0, 0, true}; g_fence = nullptr; }
    ~AsRoot() { g_cred = saved; g_fence = fence; }
};

struct Node {
    char* name;
    bool dir;
    bool link;              // a symbolic link: data holds the path it stands for
    bool gone;              // deleted, but a program still has it open
    uint32_t opens;         // Linux programs that use it
    uint32_t ino;           // a number of its own
    uint16_t mode;          // permission bits; 01000 = only owners may delete inside
    uint16_t uid, gid;
    uint16_t users;         // tasks that have it as their current directory
    int64_t mtime;
    Node* parent;
    Node* child;            // first entry, sorted by name (directories)
    Node* next;             // next entry in the same directory
    Buffer data;            // contents (regular files)
    struct Away* away;      // on a USB stick: where; its contents may not be in data yet (stick.hpp)
    struct Pieces* kept;    // where the storage has just these contents, or null (keep.cpp)
    bool made;              // the system makes it itself at every start, and nobody has changed it
    // Generated files (/proc, /dev): read fills a buffer, write consumes one.
    // Either may be null: reads as empty, writes are discarded.
    bool special;           // on a directory: only the kernel changes it
    void (*read)(Buffer& out);
    void (*sink)(const char* data, size_t len); // where writes go; null drops them
};

class FileSystem {
public:
    void init();

    Node* root() const { return rootNode; }
    Node* cwd() const { return cwdNode; }
    // Each task has its own current directory; it cannot be deleted meanwhile.
    void setCwd(Node* n) { if (n) n->users++; if (cwdNode) cwdNode->users--; cwdNode = n; }
    Node* cwdNode;          // registered as task-local

    enum { X = 1, W = 2, R = 4 };
    static bool may(const Node* n, int want);
    // Why the last find() returned null.
    const char* missing() const;
    const char* chown(const char* path, int uid, int gid); // -1 = keep
    const char* chmod(Node* n, uint16_t mode);

    // All functions that can fail return null on success or a message in the
    // usual Unix wording ("No such file or directory").
    Node* find(const char* path, bool follow = true) const; // follow: also a link at the very end
    const char* symlink(const char* target, const char* path);
    static void hold(Node* n) { n->opens++; }
    void drop(Node* n);     // the counterpart: a deleted one goes away with its last user
    const char* chdir(const char* path);
    const char* mkdir(const char* path, bool parents = false);
    const char* remove(const char* path, bool recursive);
    const char* rmdir(const char* path);
    // Creates the file if needed.
    const char* write(const char* path, const void* data, size_t len, bool append = false);
    const char* writeText(const char* path, const char* text);
    // Append the file's contents to out.
    const char* read(const char* path, Buffer& out) const;
    const char* copy(const char* from, const char* to, bool recursive);
    const char* move(const char* from, const char* to);
    const char* touch(const char* path);
    bool addSpecial(const char* path, void (*read)(Buffer&), uint16_t mode, void (*sink)(const char*, size_t) = nullptr);

    // Absolute path of a node; out must hold PATH_MAX_LEN bytes.
    static const uint32_t PATH_MAX_LEN = 1024;
    void pathOf(const Node* n, char* out) const;
    static const char* baseName(const char* path);
    uint32_t countNodes() const { return nodes; }
    static uint64_t usage(const Node* n); // bytes in n and below
    static void changed(Node* n);         // call it after every change to the contents or rights of n
    uint32_t changes;       // grows with every change to anything
    Node* plant(Node* dir, const char* name, bool isDir); // for stick.cpp: no questions, and dir keeps its time
    bool uproot(Node* n);   // takes n and all below away; false: out of sight, but still in use
    void allMade();         // what is there now comes from the system

private:
    friend struct FsWalk;
    Node* rootNode;
    int walkers;
    Node* graveyard;        // deleted while somebody was walking the tree
    mutable bool denied;
    uint32_t nodes;

    Node* walk(Node* at, const char* path, bool follow, int depth) const;
    Node* lookup(const Node* dir, const char* name, uint32_t len) const;
    // Directory that holds (or would hold) path's last component.
    const char* findParent(const char* path, Node** dir, char* name) const;
    Node* addNode(Node* dir, const char* name, bool isDir);
    void unlink(Node* n);
    void destroy(Node* n);
    bool isInside(const Node* n, const Node* dir) const;
    static bool inUse(const Node* n);
    const char* mayRemove(const Node* n) const;
    const char* copyInto(Node* from, Node* dir, const char* name);
};

extern FileSystem g_fs;

// Hold this while following Node pointers across interruptRequested(): nodes
// that other tasks delete stay readable until the walk is over.
struct FsWalk {
    FsWalk() { g_fs.walkers++; }
    FsWalk(const FsWalk&) = delete;
    ~FsWalk();
};

#endif
