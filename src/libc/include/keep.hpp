#ifndef KEEP_HPP
#define KEEP_HPP

#include <stdint.h>

// Encrypted storage: what the user keeps from one start to the next. It is off until the
// user asks for it; without it everything is forgotten when the computer is switched off.
// It lies behind the system on the stick or disk that the computer was started from.
enum KeepState : uint8_t {
    KEEP_NONE,          // nothing found (yet)
    KEEP_ROOM,          // there is room for one
    KEEP_FOUND,         // there is one, and it is locked
    KEEP_WORKS,         // being opened or made
    KEEP_OPEN
};
extern volatile KeepState g_keep;
extern volatile int g_keepPart;         // of a thousand, while something large is read or written
extern bool g_keepNever;                // boot option: do not look for one
struct KeepFacts { char where[42]; uint64_t size, used; int64_t savedAt; uint32_t files; const char* trouble; }; // trouble: why the last saving failed, or null
KeepFacts keepFacts();

void keepLook();                        // from a task of its own: is there one on what the system was started from?
// These take their time and give null, or why it did not work.
const char* keepMake(const char* password);
const char* keepUnlock(const char* password); // and brings back everything in it
const char* keepSave();
const char* keepPassword(const char* password); // the storage gets the new one too; fine if there is none
const char* keepErase();
bool keepChanged();                     // something is not saved yet
int cmdKeep(int argc, char** argv);

// ---- What goes with it: settings.cpp ----
void settingsWrite();                   // into files of the storage
void settingsRead();                    // and back
void settingsLook();                    // the task of the desktop changes how it looks
extern char g_wallPicture[256];
void wifiRemember(const char* name, const char* word);
bool wifiKnown(const char* name, char* word, uint32_t cap);
void wifiForgetAll();
int wifiKnownCount();
void wifiJoinKnown();                   // starts a task that joins the best network it knows

#endif
