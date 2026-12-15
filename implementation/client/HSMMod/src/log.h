// Minimal thread-safe file logger: <game exe dir>/HSMMod.log
#pragma once
#include <cstdarg>

namespace hsm {
void LogInit();
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Like Log, but gives up instead of waiting if another thread holds the log (for the fault handler).
void LogTry(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void InstallCrashLog();   // crash_log.cpp
void NoteLastBlow(int attacker, int striker, int source, const char* component, const char* bone);   // crash_log.cpp: named if the game then crashes
// The latest vertex-paint queue census (Adapter::PaintQueueCensus), game thread, every few seconds in or out of a session:
// named on a crash (crash family E1, exe+0x4A872B7) with its age, so a report says whether the queue or its id counter was full.
void NoteLastPaintCensus(const char* line);
// Called every game tick (crash_log.cpp): once the game has run kFaultSurvivedMs past the last logged fault, logs
// "crash: the game still runs ..." (the engine's crash reporter may still end it) and re-arms the minidump.
void NoteGameCarriedOn();
// The mod-rules restart (Session::RestartGame): a new copy has started and this one quits. From here the fault handler writes no
// minidump and no "crash: fault" line (a teardown fault is not a crash), and the log gets its clean-exit line now (LogExit).
void NoteRestarting();
// DllMain, DLL_PROCESS_DETACH of a process exit: appends kCleanExitLine (shared/session/hsm_report.h) to HSMMod.log with
// kernel32 only; the C runtime's streams may be closed by then. A crash never gets here (TerminateProcess skips it).
void LogExit();
// Logs "<what>: the code addresses on this thread's stack" as module+offset (crash_log.cpp), for a call that is refused.
void LogCallStack(const char* what);
}  // namespace hsm

#define HSM_LOG(...) ::hsm::Log(__VA_ARGS__)
