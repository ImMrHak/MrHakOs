// Commands that run in a task of their own. Part of shell.cpp, which includes it.
// ---------------------------------------------------------------------------
// Jobs: commands that run in a task of their own
// ---------------------------------------------------------------------------
enum JobState : uint8_t { JOB_RUNNING, JOB_STOPPED, JOB_DONE };
struct Job {
    int id, status;
    JobState state;
    bool tell;              // it stopped by itself: say so at the next prompt
    bool quiet;             // started by a script or $(...)
    Task* task;             // null when done
    Task* owner;            // the shell that started it
    Task* waiter;           // the shell that waits for it in the foreground
    char* text;
    const Buffer* writes[2];
    Subshell state0;        // its starting state; vars etc. belong to the task
    Cred cred;
    Job* next;
};
static Job* g_jobs = nullptr;
static Job* g_job = nullptr;            // task-local: the one this task runs, if any
static Session* g_sessions = nullptr;
static const size_t SHELL_STACK = 384u << 10;

static Job* newJob(const char* text, uint32_t len) {
    Job* j = static_cast<Job*>(kmalloc(sizeof(Job)));
    char* t = static_cast<char*>(kmalloc(len + 1));
    if (!j || !t) { kfree(j); kfree(t); return nullptr; }
    memset(j, 0, sizeof(Job));
    memcpy(t, text, len);
    while (len && (t[len - 1] == ' ' || t[len - 1] == '\n')) len--;
    t[len] = '\0';
    j->text = t;
    j->owner = taskCurrent();
    j->cred = g_cred;
    j->quiet = g_depth > 0;
    for (Job* o = g_jobs; o; o = o->next) if (o->id >= j->id) j->id = o->id;
    j->id++;
    j->next = g_jobs;
    g_jobs = j;
    return j;
}
static void dropJob(Job* j) {
    for (Job** at = &g_jobs; *at; at = &(*at)->next) if (*at == j) { *at = j->next; break; }
    kfree(j->text);
    kfree(j);
}
static void finishJob(Job* j) {
    Task* me = taskCurrent();
    for (Job* o = g_jobs; o;) { // its own background jobs go on without it
        Job* n = o->next;
        if (o->owner == me) { o->owner = nullptr; if (o->state == JOB_DONE) dropJob(o); }
        o = n;
    }
    freePairs(g_vars); freePairs(g_aliases); freePairs(g_functions); freePairs(g_locals);
    kfree(g_ownArgs);
    g_fs.setCwd(nullptr);
    j->status = me->killed ? 143 : g_status;
    j->state = JOB_DONE;
    j->task = nullptr;
    j->writes[0] = j->writes[1] = nullptr;
    me->name = "sh";
    if (!j->owner) dropJob(j);
}
static void cleanStart(const Subshell& from) {
    static const Buffer NOTHING;
    g_vars = from.vars; g_aliases = from.aliases; g_functions = from.functions;
    g_locals = nullptr;
    g_top = nullptr;
    g_ownArgs = nullptr;
    g_fs.cwdNode = from.cwd;            // already counted
    g_stdin = g_job ? &NOTHING : nullptr;
    g_stdinAt = 0;
    g_flow = FLOW_NONE;
    g_exit = false;
    g_argc = 0;
}
// whole: the state of the shell itself, not of the subshell that is running.
static void snapshot(Subshell& s, bool whole = false) {
    const Subshell* t = whole ? g_top : nullptr;
    s.vars = clonePairs(t ? t->vars : g_vars); s.aliases = clonePairs(t ? t->aliases : g_aliases); s.functions = clonePairs(t ? t->functions : g_functions);
    s.cwd = t ? t->cwd : g_fs.cwd();
    s.cwd->users++;
}
static void discard(Subshell& s) { freePairs(s.vars); freePairs(s.aliases); freePairs(s.functions); s.cwd->users--; }

static void jobMain(void* arg) {
    Job* j = static_cast<Job*>(arg);
    g_job = j;
    cleanStart(j->state0);
    g_argv = j->state0.argv; g_argc = j->state0.argc;
    g_depth = 1;
    g_sessions = nullptr;
    g_status = 0;
    char** args = g_argv;
    int count = g_argc;
    shellRun(j->text);
    for (int i = 0; i < count; i++) kfree(args[i]);
    kfree(args);
    finishJob(j);
}
static void startJob(const char* code, uint32_t len) {
    Job* j = newJob(code, len);
    if (!j) { err("sh: out of memory\n"); g_status = 1; return; }
    snapshot(j->state0);
    Args a;
    for (int i = 0; i < g_argc; i++) a.add(g_argv[i]);
    j->state0.argv = a.v;
    j->state0.argc = a.n;
    j->writes[0] = g_stdout.buffer;
    j->writes[1] = g_stderr.buffer;
    j->task = taskStart(jobMain, j, j->text, SHELL_STACK);
    if (!j->task) { discard(j->state0); a.release(); dropJob(j); err("sh: cannot start a job: out of memory\n"); g_status = 1; return; }
    j->task->user = true;
    g_lastJob = j->task->id;
    if (g_depth == 0) err("[%d] %d\n", j->id, j->task->id);
    g_status = 0;
}

// Like the end of a pipe: wait until no job can write to the buffer any more.
static void waitWriters(const Buffer* b) {
    for (;;) {
        bool busy = false, stop = interruptRequested();
        for (Job* j = g_jobs; j; j = j->next) {
            if (j->writes[0] != b && j->writes[1] != b) continue;
            busy = true;
            if ((stop || j->state == JOB_STOPPED) && j->task) { j->task->killed = true; j->task->state = TASK_READY; j->state = JOB_RUNNING; }
        }
        if (!busy) return;
        cpuRelax();
    }
}

static void jobLine(const Job* j, bool pid) {
    char what[32];
    if (j->state == JOB_DONE) {
        if (j->status == 143) copyText(what, sizeof(what), "Terminated");
        else if (j->status) formatText(what, sizeof(what), "Exit %d", j->status);
        else copyText(what, sizeof(what), "Done");
    } else copyText(what, sizeof(what), j->state == JOB_STOPPED ? "Stopped" : "Running");
    out("[%d]  ", j->id);
    if (pid && j->task) out("%5d ", j->task->id);
    out("%-12s %s\n", what, j->text);
}
void shellNotify() {
    for (int id = 1; id; ) {
        Job* j = nullptr; // in the order they were started
        for (Job* o = g_jobs; o; o = o->next) if (o->owner == taskCurrent() && o->id >= id && (!j || o->id < j->id)) j = o;
        id = j ? j->id + 1 : 0;
        if (!j) break;
        if (j->state == JOB_DONE) { if (!j->quiet) jobLine(j, false); dropJob(j); }
        else if (j->tell) { j->tell = false; if (j->state == JOB_STOPPED) jobLine(j, false); }
    }
}

// %1, %%, a process number, or null for the newest one.
static Job* findJob(const char* command, const char* which) {
    uint32_t n = 0;
    bool job = which && which[0] == '%';
    if (which && !(job && (!which[1] || which[1] == '%' || which[1] == '+')) && !parseNumber(which + job, &n)) n = 0xFFFFFFFF;
    for (Job* j = g_jobs; j; j = j->next) {
        if (j->state == JOB_DONE && j->owner != taskCurrent()) continue;
        if (!n || (job ? static_cast<uint32_t>(j->id) == n : j->task && static_cast<uint32_t>(j->task->id) == n)) return j;
    }
    if (which) err("sh: %s: %s: no such job\n", command, which); else err("sh: %s: no current job\n", command);
    return nullptr;
}
static void resume(Job* j) {
    if (j->state != JOB_STOPPED) return;
    j->state = JOB_RUNNING;
    j->task->state = TASK_READY;
}
static int bringForward(Job* j) {
    Task* me = taskCurrent();
    if (me != console()->foreground) { err("sh: fg: no job control here\n"); return 1; }
    out("%s\n", j->text);
    j->owner = me;
    j->waiter = me;
    if (j->task) { console()->foreground = j->task; resume(j); }
    while (j->state == JOB_RUNNING) cpuRelax();
    console()->foreground = me;
    j->waiter = nullptr;
    if (j->state == JOB_STOPPED) { out("\n"); jobLine(j, false); return 148; }
    int status = j->status;
    dropJob(j);
    return status;
}

// ---- Ctrl+Z ----
// The shell runs commands itself. To stop one, its task becomes a job and a new
// task takes over as the shell, with a copy of the variables.
static const char* g_commandLine = nullptr; // task-local: what the shell is running
static void shellLoop();
static void newShell(void* arg) {
    Subshell* s = static_cast<Subshell*>(arg);
    Job* stopped = g_job;
    g_job = nullptr;
    cleanStart(*s);
    kfree(s);
    g_cred = g_shellCred;
    allowSuspend(false);
    g_stdout = Stream();
    g_stderr = Stream();
    g_depth = 0;
    g_status = 148;
    g_commandLine = nullptr;
    termWrite("\n", 1);
    jobLine(stopped, false);
    shellLoop();
}
void shellSuspend() {
    Task* me = taskCurrent();
    if (g_job) {
        if (!g_job->waiter) return;
        g_job->state = JOB_STOPPED;
        taskStopSelf();
        return;
    }
    if (!g_commandLine) return;
    Job* j = newJob(g_commandLine, static_cast<uint32_t>(strlen(g_commandLine)));
    Subshell* s = static_cast<Subshell*>(kmalloc(sizeof(Subshell)));
    if (!j || !s) { if (j) dropJob(j); kfree(s); return; }
    snapshot(*s, true);
    j->task = me;
    j->state = JOB_STOPPED;
    g_job = j;
    Task* t = taskStart(newShell, s, "sh", SHELL_STACK);
    if (!t) { discard(*s); kfree(s); dropJob(j); g_job = nullptr; return; }
    t->user = true;
    me->name = j->text;
    for (Job* o = g_jobs; o; o = o->next) if (o->owner == me) o->owner = t;
    console()->foreground = t;
    g_sessions = nullptr; // they went to the new shell
    taskStopSelf();
}
// The processor closed this task in the middle of a command (fault.cpp). Another
// one goes on as the shell, with the same variables, and nobody waits in vain.
static void nextShell(void*) {
    g_cred = g_shellCred;
    allowSuspend(false);
    g_stdout = Stream();
    g_stderr = Stream();
    g_depth = 0;
    g_status = 139;
    g_commandLine = nullptr;
    shellLoop();
}
void shellCrashed() {
    Task* me = taskCurrent();
    if (g_job) { g_job->status = 139; finishJob(g_job); return; }
    if (console()->foreground != me || me->keep) return; // no shell, or its command waits for it
    Task* t = taskStart(nextShell, nullptr, "sh", SHELL_STACK);
    if (!t) return;
    t->user = true;
    for (Job* o = g_jobs; o; o = o->next) if (o->owner == me) o->owner = t;
    console()->foreground = t;
}
// A background job wants the keyboard: it stops until `fg`.
void shellNeedsKeyboard() {
    if (!g_job || taskCurrent() == console()->foreground || taskCurrent()->killed) return;
    g_job->state = JOB_STOPPED;
    g_job->tell = true;
    taskStopSelf();
}

extern bool g_grepHit;
void shellLocals() {
    taskLocal(&g_top, sizeof(g_top)); taskLocal(&g_ownArgs, sizeof(g_ownArgs)); taskLocal(&g_shellCred, sizeof(g_shellCred)); taskLocal(&g_grepHit, sizeof(g_grepHit));
    taskLocal(&g_stdin, sizeof(g_stdin)); taskLocal(&g_stdinAt, sizeof(g_stdinAt));
    taskLocal(&g_stdout, sizeof(g_stdout)); taskLocal(&g_stderr, sizeof(g_stderr));
    taskLocal(&g_status, sizeof(g_status)); taskLocal(&g_exit, sizeof(g_exit));
    taskLocal(&g_depth, sizeof(g_depth)); taskLocal(&g_flow, sizeof(g_flow));
    taskLocal(&g_vars, sizeof(g_vars)); taskLocal(&g_aliases, sizeof(g_aliases));
    taskLocal(&g_functions, sizeof(g_functions)); taskLocal(&g_locals, sizeof(g_locals));
    taskLocal(&g_argc, sizeof(g_argc)); taskLocal(&g_argv, sizeof(g_argv));
    taskLocal(&g_job, sizeof(g_job)); taskLocal(&g_sessions, sizeof(g_sessions));
    taskLocal(&g_commandLine, sizeof(g_commandLine)); taskLocal(&g_lastJob, sizeof(g_lastJob));
    taskLocal(&g_cred, sizeof(g_cred)); taskLocal(&g_fence, sizeof(g_fence)); taskLocal(&g_fs.cwdNode, sizeof(g_fs.cwdNode));
}

// For the task manager. Null, or why not.
const char* shellEndTask(int id, bool really) {
    Task* t = taskFirst();
    while (t && t->id != id) t = t->next;
    if (!t || t->state == TASK_DONE) return "It has already ended.";
    for (Job* j = g_jobs; j; j = j->next) if (j->task == t) {
        if (j == g_job) return "That is the task manager itself. Q leaves it.";
        if (g_cred.uid && g_cred.uid != j->cred.uid) return "It belongs to another user.";
        if (really) { t->killed = true; resume(j); }
        return nullptr;
    }
    if (t == console()->foreground) return "That is the task manager itself. Q leaves it.";
    if (!t->user || !t->console || t->console->foreground != t) return "It belongs to the system.";
    if (really) t->console->closing = true;         // another tab: its shell ends, and the tab closes
    return nullptr;
}

static int jobCommand(int argc, char** argv) {
    const char* c = argv[0];
    if (strcmp(c, "jobs") == 0) {
        for (int id = 1; id < 1000; id++) for (Job* j = g_jobs; j; j = j->next) if (j->id == id && j != g_job && (j->owner == taskCurrent() || g_depth)) {
            jobLine(j, argc > 1);
            if (j->state == JOB_DONE) dropJob(j);
            break;
        }
        return 0;
    }
    if (strcmp(c, "wait") == 0) {
        int status = 0;
        for (int i = 1; i < argc || i == 1; i++) {
            Job* j = argc > 1 ? findJob(c, argv[i]) : nullptr;
            if (argc > 1 && !j) return 127;
            for (;;) {
                bool busy = false;
                for (Job* o = g_jobs; o; o = o->next) if (o->state == JOB_RUNNING && (j ? o == j : o->owner == taskCurrent())) busy = true;
                if (!busy) break;
                if (interruptRequested()) return 130;
                cpuRelax();
            }
            if (j) { status = j->status; if (j->state == JOB_DONE) dropJob(j); }
            else for (Job* o = g_jobs; o;) { Job* n = o->next; if (g_depth && o->owner == taskCurrent() && o->state == JOB_DONE) dropJob(o); o = n; }
        }
        return status;
    }
    if (strcmp(c, "kill") == 0) {
        const char* sig = "TERM";
        int i = 1, status = 0;
        if (i < argc && argv[i][0] == '-') sig = argv[i++] + 1;
        if (startsWith(sig, "SIG")) sig += 3;
        bool stop = strcmp(sig, "STOP") == 0 || strcmp(sig, "19") == 0, go = strcmp(sig, "CONT") == 0 || strcmp(sig, "18") == 0;
        bool end = false;
        static const char* const ENDING[] = {"TERM", "KILL", "INT", "HUP", "15", "9", "2", "1"};
        for (const char* s : ENDING) if (strcmp(sig, s) == 0) end = true;
        if (!stop && !go && !end) { err("sh: kill: %s: invalid signal\n", sig); return 1; }
        if (i >= argc) { err("usage: kill [-SIGNAL] PID|%%JOB...\n"); return 2; }
        for (; i < argc; i++) {
            uint32_t pid;
            bool system = false;
            if (parseNumber(argv[i], &pid) && linuxSignal(static_cast<int>(pid), stop ? 19 : go ? 18 : !strcmp(sig, "9") || !strcmp(sig, "KILL") ? 9 : 15)) continue;
            if (parseNumber(argv[i], &pid)) { bool found = false; for (Task* t = taskFirst(); t; t = t->next) if (static_cast<uint32_t>(t->id) == pid) { found = true; system = true; for (Job* j = g_jobs; j; j = j->next) if (j->task == t) system = false; } if (!found) { err("sh: kill: (%s) - No such process\n", argv[i]); status = 1; continue; } }
            if (system) { err("sh: kill: (%s) - Operation not permitted: it belongs to the system\n", argv[i]); status = 1; continue; }
            Job* j = findJob(c, argv[i]);
            if (!j || !j->task) { status = 1; continue; }
            if (g_cred.uid && g_cred.uid != j->cred.uid) { err("sh: kill: (%s) - Operation not permitted\n", argv[i]); status = 1; continue; }
            if (stop) {
                for (uint32_t start = timerMillis(); j->task && j->task->held && timerMillis() - start < 2000;) cpuRelax();
                if (j->task && !j->task->held && j->state == JOB_RUNNING && j != g_job) { j->task->state = TASK_STOPPED; j->state = JOB_STOPPED; }
            } else { if (end) j->task->killed = true; resume(j); }
        }
        return status;
    }
    Job* j = nullptr; // fg, bg
    if (argc > 1) j = findJob(c, argv[1]);
    else {
        for (Job* o = g_jobs; o && !j; o = o->next) if (o->state == JOB_STOPPED && o != g_job) j = o;
        if (!j) j = findJob(c, nullptr);
    }
    if (!j) return 1;
    if (c[0] == 'f') return bringForward(j);
    if (j->state == JOB_STOPPED) { out("[%d] %s &\n", j->id, j->text); resume(j); }
    return 0;
}
