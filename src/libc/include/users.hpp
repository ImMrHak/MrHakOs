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
extern const char* const DEFAULT_USER;

#endif
