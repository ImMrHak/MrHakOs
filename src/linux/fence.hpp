#ifndef FENCE_HPP
#define FENCE_HPP

#include <filesystem.hpp>

// What a program from elsewhere may reach. It gets the folder it was started in and what
// was named on its command line; the other files of the user, sticks and the secrets of the
// system stay closed until the user opens them with `allow`. The rights of users are
// checked as well: a fence only takes away.

struct Grant { Node* dir; char* name; };    // an entry of a folder, and all below it
struct Fence {
    int refs;                               // processes behind it
    bool all, offline;
    struct Task* runner;                    // waits for it; null: it is over, and what is left runs on its own
    Node* home;                             // it was started in this home folder: the files lying there are open too
    Grant* grants;
    int count, room;
    char program[256];                      // whose rules these are
    char kept[3][160];                      // what it asked for in vain
    int keeps;
    bool wanted;                            // the network, although it is offline
};

// path: the program or script the user started; null: out of memory.
Fence* fenceNew(const char* path, int argc, char** argv);
void fenceDrop(Fence* f);
void fenceReport(const Fence* f, const char* name); // tells the user what was kept from it
bool fenceLets(const Node* n, int want);    // want: as for FileSystem::may
bool fenceMoves(const Node* n);             // may it be renamed or deleted
void fenceMade(Node* dir, const char* name); // the program made this itself
int cmdAllow(int argc, char** argv);

#endif
