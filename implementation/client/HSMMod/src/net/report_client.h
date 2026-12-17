// In-game bug reports: posts to the report relay (report_url) over HTTPS on a worker thread. WinHTTP is
// loaded from System32 on the first report, so the DLL imports nothing new and a player who never types /report
// never loads it. Payloads and the log redaction are in session/hsm_report.h.
#pragma once
#include "session/hsm_report.h"
#include <optional>
#include <string>

namespace hsm::report {
// One request's end: what it was for and how it came out (session/hsm_report.h JudgeReportAnswer). The session turns
// it into the one line the player sees (ReportOutcomeLine).
struct Result {
    ReportJob job = ReportJob::Report;
    ReportVerdict verdict;
    bool sent = false;   // the request body left this machine; a terminal answer may safely consume a crash signature
};

// url: https://host[:port][/base] (http only for 127.0.0.1, for testing). An empty or bad url turns reports off.
void Configure(bool enabled, const std::string& url);
bool Enabled();
bool Busy();   // one request at a time
// Each reads this instance's logs on the worker and sends them redacted with a fresh salt: gzipped, up to 16 MB of each
// of the last four sessions' logs; to a relay that refuses that, the 3 MB tails of HSMMod.log and HSMMod.prev.log
// plain. Then it queues the Result. false: off or busy. job: Report (/bug, the Report buttons) or Crash (the report at start).
bool Submit(const std::string& description, const ReportFacts& facts, ReportJob job = ReportJob::Report);
bool Attach(const std::string& id, const std::string& token, const ReportFacts& facts);
std::optional<Result> Poll();   // game thread
// "Windows 10.0.26100" or "Wine 9.0 (Windows 10.0.19045)".
std::string OsName();
}  // namespace hsm::report
