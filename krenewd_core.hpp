/*
	krenewd: A daemon for automatically refreshing Kerberos tickets.
	Copyright (C) 2024 Simon Brennecke
	This program is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.
	You should have received a copy of the GNU General Public License
	along with this program. If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once

#include <el1/el1.hpp>
#include <functional>
#include <sys/types.h>

namespace krenewd
{
	using namespace el1::io::types;
	using namespace el1::io::collection::list;
	using namespace el1::io::text::string;
	using namespace el1::io::text::encoding::utf8;
	using namespace el1::io::file;
	using namespace el1::error;
	using namespace el1::security::kerberos;
	using namespace el1::system::time;

	extern bool verbose;
	extern bool journal;
	// Identity of the monitored session/process, reported as journal fields.
	extern s64_t master_pid;
	extern TString session_id;
	extern TString principal;
	extern TString username;

	// Parsed command-line options.
	struct TOptions
	{
		bool show_version = false;
		bool destroy = false;
		bool foreground = true;
		bool no_passive = false;
		bool no_lock = false;
		bool no_block = false;
		bool trace = false;
		bool verbose = false;
		bool journal = false;
		bool suppress_initial_errors = false;
		s64_t master_pid = -1;
		s64_t interval_seconds = 10 * 60 / 3;
		s64_t renew_margin = 60;
		TString session_id;
		TString principal;
		TPath keytab;
		TPath lock_dir;
		TPath lock_file_override;
	};

	// Injectable view of the operating system. Production code installs
	// DefaultEnvironment(); unit tests install a fake to run the daemon logic
	// without touching the network, the session manager or child processes.
	struct TEnvironment
	{
		// Runs exe synchronously, capturing stdout/stderr; returns the exit code.
		std::function<int(const TPath& exe, const TList<TString>& args, TString* stdout, TString* stderr)> execute_with_status;
		// Returns false when the session cannot be queried; otherwise fills state ("online", "active", ...).
		std::function<bool(const TString& session_id, TString& state)> get_session_state;
		std::function<bool(pid_t pid)> is_process_alive;
		std::function<void(const TTime& duration)> sleep;
		std::function<TTime()> now;
		std::function<TString(const TPath& path)> read_text_file;
		std::function<bool(uid_t uid, TString& username, TPath& home_dir)> lookup_user;
		// Returns the "TYPE:residual" credential-cache identifier used in lock file names.
		std::function<TString()> ticket_cache_key;
		// Fills the ticket expiration/renew-until times; returns false when no ticket is present.
		std::function<bool(const TString& principal, TTime& expiration, TTime& renew_until)> get_ticket_times;
		std::function<pid_t()> fork_process;
		std::function<int()> setsid_call;
		std::function<pid_t()> getppid_fn;
		std::function<uid_t()> getuid_fn;
	};

	// The process-wide default environment, backed by the real OS calls.
	TEnvironment DefaultEnvironment();
	// Returns the active environment (the default unless overridden).
	TEnvironment& Env();
	// Installs a custom environment; pass nullptr to restore the default.
	void InstallEnvironment(TEnvironment* env);

	// Parses argv into TOptions (including environment-variable fallbacks).
	TOptions ParseOptions(int argc, char* argv[]);

	// Runs the daemon logic; returns the process exit code.
	int Run(TOptions& opts);

	// Full entry point: parses argv, performs platform setup (unless close_stdio
	// is false, e.g. in unit tests) and runs the daemon. Returns the exit code.
	int Main(int argc, char* argv[], const bool close_stdio = true);

	// djb2 string hash used in lock file names.
	usys_t HashDJB2(const TString& str);

	// Splits a "TYPE:residual" credential cache URL into the "TYPEResidual" key used for lock file names.
	TString TicketCacheKey(const TString& url, const bool is_dir_cache);
	// Returns TicketCacheKey() of the process-wide default ticket cache.
	TString DefaultTicketCacheKey();
	// Queries expiration/renew-until of the principal's ticket in the default cache; false when absent.
	bool GetTicketTimes(const TString& principal, TTime& expiration, TTime& renew_until);

	// Runs kinit -k -t <keytab> <principal>; returns true on success.
	bool AcquireNewTicket(const TString& principal, const TPath& keytab);
	// Runs kinit -R <principal>; returns true on success.
	bool RenewTicket(const TString& principal, const bool suppress_errors = false);

	bool IsSessionAlive(const TString& session_id);
	bool IsProcessAlive(const pid_t pid);
	bool IsAlive(const s64_t master_pid, const TString& session_id);

	// Tries to flock the lock file non-blocking; returns true when the lock was acquired.
	bool TryAcquireLock(TFile& lock_file);

	// Searches well-known locations for a keytab; returns an empty path when none exists.
	TPath FindKeytab(const TString& username, const TPath& home_dir);

	// Computes the singleton lock file path from the options and identity strings.
	TPath ComputeLockFilePath(const TOptions& opts, const TString& username, const TString& principal, const TString& ticket_cache_key);

	void LogMessage(TString msg);

	template<typename ... R>
	void LogMessage(const el1::io::text::format::TFormatString<std::type_identity_t<std::decay_t<const R>>...>& format, R const& ... r)
	{
		LogMessage(TString::Format(format, r ...));
	}

	void ShowVersion();
	// Closes stdin and redirects stdout to stderr (daemon mode only; not unit-testable).
	void CloseStdio();
}
