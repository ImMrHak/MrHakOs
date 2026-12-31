#ifndef LINUX_MEM_HPP
#define LINUX_MEM_HPP

#include <filesystem.hpp>
#include <linux.hpp>

// The memory of a program: linux_mem.cpp.

static const uint64_t PAGE = 4096;
static const uint64_t USER_LOW = 4u << 20, USER_TOP = 0x7FFFFFFFF000ull; // below lies the kernel itself: the only part of it that is there while a program runs
enum { PROT_READ = 1, PROT_WRITE = 2, PROT_EXEC = 4 };

struct Vma { // a piece of memory with one kind of content
    uint64_t from, to;
    uint8_t prot;
    bool shared;            // with forked programs, or written back to the file
    bool fixed;             // shared, and the file was opened for reading only: it never becomes writable
    Node* file;             // null: starts as zeros
    uint64_t off;
    Vma* next;              // by address
};
struct Space {
    int refs;               // programs that use it (vfork)
    uint64_t* pml4;
    Vma* vmas;
    uint64_t brk0, brk;
    uint64_t pages;         // in use
    bool secret;            // pages are overwritten before others get them
};

bool spaceShow(Space* s, uint64_t at, uint8_t* page); // a page of the kernel (pageNew) that the program can read
uint64_t spaceLend(Space* s, uint64_t at, const uint8_t* d, size_t n); // shows bytes of the kernel without copying them, for reading only; they have to stay until the space is gone. Where they are, 0: no memory
void spaceEmpty(Space* s, uint64_t from, uint64_t to); // the mapping stays, its pages go
uint8_t* pageNew(bool zero);
void pageDrop(uint8_t* p);

Space* spaceNew();
Space* spaceFork(Space* s);                 // null: out of memory
void spaceDrop(Space* s);
bool spaceFault(Space* s, uint64_t at, int want); // want: PROT_ bits; false: the program may not do that
int64_t spaceMap(Space* s, uint64_t at, uint64_t size, int prot, bool fixed, bool shared, Node* file, uint64_t off, bool readOnly = false); // address or -errno
void spaceUnmap(Space* s, uint64_t from, uint64_t to);
int spaceProtect(Space* s, uint64_t from, uint64_t to, int prot);
int64_t spaceMove(Space* s, uint64_t at, uint64_t old, uint64_t size, bool mayMove, uint64_t fixed);
void spaceSync(Space* s, uint64_t from, uint64_t to); // shared mappings of files back into them
Vma* spaceAt(Space* s, uint64_t at);        // what holds this address

// The same byte as the kernel sees it; null if the program may not touch it.
uint8_t* userByte(Space* s, uint64_t at, bool write);
bool copyIn(Space* s, void* to, uint64_t from, size_t n);
bool copyOut(Space* s, uint64_t to, const void* from, size_t n);
bool textIn(Space* s, char* to, uint64_t from, size_t cap); // false: bad address or too long

#endif
