#ifndef SHELL_HPP
#define SHELL_HPP

#include <stdint.h>
#include <heap.hpp>

// A small POSIX-style shell: quoting, variables, $(...), globs, pipes,
// redirection, here-documents, && || ; &, if/for/while/case, functions,
// subshells, arithmetic, jobs and script files. Commands are functions inside
// the kernel; a pipeline runs its stages one after another.

// ---- Standard streams, as commands see them ----
struct Stream {
    Buffer* buffer;     // null = the terminal
    bool discard;
};
extern Stream g_stdout, g_stderr;
extern const Buffer* g_stdin;       // null = the keyboard
void out(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void err(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void outBytes(const void* data, size_t len);
void streamWrite(Stream& s, const char* data, size_t len);
void outLabel(const char* name);     // the left column of a "name  value" line
bool outIsTerminal();               // colours and columns only make sense there

// ---- Terminal services (terminal.cpp) ----
void termWrite(const char* data, size_t len);   // understands ANSI sequences
char termReadKey();                 // waits; see SpecialKey for non-ASCII keys
extern int g_termCols, g_termRows;  // size of the screen in characters
void termTick();                    // from waiting loops: show what was printed
const char* const* termHistory(int* count);
void termClearHistory();
void termGreeting();
void termShell();                   // prompt and run until the task stops being the shell

// ---- Commands ----
typedef int (*CommandFn)(int argc, char** argv);
struct Command {
    const char* name;
    CommandFn run;
    const char* usage;
    const char* summary;
    const char* group;      // for help
};
extern const char G_FILES[], G_TEXT[], G_NET[], G_SYSTEM[];
extern const Command CORE_COMMANDS[], NET_COMMANDS[], USER_COMMANDS[], SYSTEM_COMMANDS[], SOUND_COMMANDS[], UNIX_COMMANDS[]; // end with a null name
const Command* findCommand(const char* name);
bool shellKnows(const char* name);      // a command, function, alias or built-in
struct SubCommand { const char* name; CommandFn run; bool root; }; // `tool name ...`; argv[0] becomes the name
int runSubCommand(const SubCommand* list, int argc, char** argv); // prints the usage if there is no such name
// Calls visit for every command, in table order.
void eachCommand(void (*visit)(const Command&, void*), void* ctx);
int usageError(const char* command);    // prints the usage line, returns 2
// Input for a filter: the named files, or stdin. Reports errors itself.
bool readInput(const char* command, int argc, char** argv, int first, Buffer& data);

int cmdTor(int argc, char** argv);      // torcmd.cpp

// ---- Shell ----
void shellInit();                   // log the default user in
struct Console;
void shellStart(Console* c);        // start a login shell in a task of its own
const char* shellEndTask(int id, bool really); // null, or why it cannot be ended
void shellEnd();                    // the terminal closes
void shellTitle(char* t, uint32_t cap); // user and folder
void shellLocals();                 // register what every task has its own copy of
int shellRun(const char* text);     // one line or a whole script
int shellCommandLine(const char* line); // one typed line: Ctrl+Z can stop it
bool shellNeedsMore(const char* text);  // is the text only the beginning of something?
bool shellReadLine(char* line, uint32_t cap);
void shellNotify();                 // report finished background jobs
void shellSuspend();                // Ctrl+Z in the current task
void shellCrashed();            // this task is being closed after a fault
void shellNeedsKeyboard();          // a background job stops here until `fg`
bool shellIsJob();
int shellStatus();
bool shellExitRequested();          // `exit` or `logout`; reading clears it
const char* shellGet(const char* name);     // "" if unset
void shellSet(const char* name, const char* value);
void shellPrompt(Buffer& prompt);
// Tab completion of line[0..cursor). Appends the text to insert; when nothing
// can be inserted, lists the candidates in options (newline separated).
void shellComplete(const char* line, uint32_t cursor, Buffer& insert, Buffer& options);
struct User;
int shellAs(const User& user, const char* command); // su: a session, or one command
int shellSudo(int argc, char** argv);
bool shellPop();                    // leave su or sudo -i; false at the login itself
int runScript(const char* path, int argc, char** argv);

#endif
