#pragma once
#include <stdint.h>
#include <filesystem.hpp>

// Ordinary USB sticks, with FAT12, FAT16, FAT32 or exFAT: they appear in /media. Names and
// sizes are read when a stick is plugged in, the contents of a file when somebody wants them.
// Changes are made in memory first and written within two seconds.
struct Away;                            // of a node: where it is on its stick

// For filesystem.cpp and whoever uses Node::data directly:
uint64_t fileSize(const Node* n);       // data.len is 0 while the contents are only on the stick
const char* stickLoad(Node* n);         // brings the contents to n->data; null, or why not. Fine for any node
const char* stickRead(const Node* n, Buffer& out); // appends them to out instead
bool stickOnly(const Node* n);          // the contents are not in memory
const void* stickOf(const Node* n);     // which stick it is on; null: none
bool stickRoot(const Node* n);
void stickFresh(Node* n);               // new contents are about to take the place of the old ones
void stickChanged(Node* n);
void stickMoved(Node* n);               // it is going to another place on the same stick
void stickCut(Node* n);                 // it is taken out of its folder for good
void stickGone(Node* n);                // its memory is about to be freed

void stickStart();
struct StickFacts { char name[48], path[64], kind[8]; uint64_t size, free; bool unsaved; const char* trouble; };
int stickCount();
const char* stickName(int i);           // null: no more
extern uint32_t g_stickTurn;            // another number whenever one comes or goes
bool stickFacts(int i, StickFacts& f);
const char* stickEject(const char* name); // writes what is left; null: it can be pulled out
void stickRelease(int unit);            // the installer is going to overwrite that disk; g_drivesBusy is held
void stickSaveAll();
int cmdStick(int argc, char** argv);
