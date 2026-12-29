#ifndef USERS_HPP
#define USERS_HPP

#include <filesystem.hpp>

struct User { char name[32]; uint16_t uid, gid; char home[96]; bool sudoer; };
bool userFind(const char* name, User* u);   // from /etc/passwd and /etc/group
const char* userName(uint16_t uid);         // the number if there is no such user
const char* groupName(uint16_t gid);
// Refuse with a message unless root is asking.
bool needRoot(const char* command);
// Read a line without showing it. False when interrupted.
bool askPassword(const char* prompt, char* t, uint32_t cap);
extern char DEFAULT_USER[32];       // "user", or what was chosen at the start
// Names the default user, at the start only. shown: as it was typed. Null, or why not.
const char* userSetup(const char* shown, const char* password);
const char* userNewPassword(const char* now, const char* word); // of the default user; null, or why not
const char* userSetPassword(const char* word); // of the default user, without asking for the old one
void userRestore(const char* name, const char* shown); // from the encrypted storage
bool userPasswordOk(const char* name, const char* password);
bool userHasPassword(const char* name);
const char* userShown();            // the name to greet with

#endif
