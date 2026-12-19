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

#include "krenewd_core.hpp"

#include <systemd/sd-login.h>
#include <systemd/sd-journal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <signal.h>
#include <pwd.h>

using namespace el1::io::text::terminal;
using namespace el1::io::text::format;
using namespace el1::system::cmdline;
using namespace el1::system::task;

namespace krenewd
{
	bool verbose = false;
	bool journal = false;
	s64_t master_pid = -1;
	TString session_id;
	TString principal;
	TString username;

	/**********************************************/
	/* Environment */

	TEnvironment DefaultEnvironment()
	{
		TEnvironment env;
		env.execute_with_status = [](const TPath& exe, const TList<TString>& args, TString* stdout, TString* stderr)
		{
			return TProcess::ExecuteWithStatus(exe, args, nullptr, stdout, stderr);
		};
		env.get_session_state = [](const TString& sid, TString& state)
		{
			char* s = nullptr;
			if(sd_session_get_state(sid.MakeCStr().get(), &s) < 0)
				return false;
			state = s;
			free(s);
			return true;
		};
		env.is_process_alive = [](const pid_t pid)
		{
			return kill(pid, 0) == 0;
		};
		env.sleep = [](const TTime& duration)
		{
			TFiber::Sleep(duration);
		};
		env.now = []()
		{
			return TTime::Now();
		};
		env.read_text_file = [](const TPath& path)
		{
			return TFile::ReadText(path);
		};
		env.lookup_user = [](const uid_t uid, TString& name, TPath& home_dir)
		{
			const struct passwd* const pw = getpwuid(uid);
			if(pw == nullptr)
				return false;
			name = pw->pw_name;
			home_dir = pw->pw_dir;
			return true;
		};
		env.ticket_cache_key = []()
		{
			return DefaultTicketCacheKey();
		};
		env.get_ticket_times = [](const TString& princ, TTime& expiration, TTime& renew_until)
		{
			return GetTicketTimes(princ, expiration, renew_until);
		};
		env.fork_process = []()
		{
			return fork();
		};
		env.setsid_call = []()
		{
			return setsid();
		};
		env.getppid_fn = []()
		{
			return getppid();
		};
		env.getuid_fn = []()
		{
			return getuid();
		};
		return env;
	}

	static TEnvironment* g_env_override = nullptr;

	TEnvironment& Env()
	{
		static TEnvironment default_env = DefaultEnvironment();
		return g_env_override != nullptr ? *g_env_override : default_env;
	}

	void InstallEnvironment(TEnvironment* const env)
	{
		g_env_override = env;
	}

	/**********************************************/

	TOptions ParseOptions(int argc, char* argv[])
	{
		TOptions o;
		s64_t i = 10 * 60 / 3;

		char* _session_id = nullptr;
		if(sd_pid_get_session(getpid(), &_session_id) >= 0)
		{
			o.session_id = _session_id;
			free(_session_id);
		}

		ParseCmdlineArguments(argc, argv,
			TFlagArgument(&o.show_version, 'V', U"version", U"", U"Show copyright and version information and exit."),
			TStringArgument(&o.session_id, 's', U"session-id", U"XDG_SESSION_ID", true, false, U"Specify the login session ID to monitor. Default is the current session. (XDG_SESSION_ID)"),
			TIntegerArgument(&o.master_pid, 'm', U"master", U"KRENEWD_MASTER", true, false, U"Specify the process ID to monitor. A value of '0' disables the monitoring. If no process & session IDs are specified, then the default is to monitor the parent process. This setting, if specified, overrules 'session-id'."),
			TIntegerArgument(&i, 'i', U"interval", U"KRENEWD_INTERVAL", true, false, U"Set the time interval (in seconds) between ticket renewals. (KRENEWD_INTERVAL)"),
			TFlagArgument(&o.destroy, 'd', U"destroy", U"KRENEWD_DESTROY", U"Destroy the ticket on exit, but only if the lock was acquired during the session (or 'no-lock' was specified). (KRENEWD_DESTROY)"),
			TFlagArgument(&o.no_passive, 'p', U"no-passive", U"KRENEWD_NOPASSIVE", U"Exit immediately if the lock cannot be acquired. (KRENEWD_NOPASSIVE)"),
			TFlagArgument(&o.foreground, 'f', U"foreground", U"KRENEWD_FOREGROUND", U"Run in the foreground; do not fork into the background. (KRENEWD_FOREGROUND)"),
			TFlagArgument(&o.verbose, 'v', U"verbose", U"KRENEWD_VERBOSE", U"Enable verbose output. (KRENEWD_VERBOSE)"),
			TFlagArgument(&o.trace, 't', U"trace", U"KRENEWD_TRACE", U"Enable trace output from kinit for debugging. (KRENEWD_TRACE)"),
			TFlagArgument(&o.no_lock, 'l', U"no-lock", U"KRENEWD_NOLOCK", U"Ignore the singleton lock, allowing multiple instances to run simultaneously. (KRENEWD_NOLOCK)"),
			TFlagArgument(&o.no_block, 'b', U"no-block", U"KRENEWD_NOBLOCK", U"Proceed without blocking if the initial ticket acquisition fails. (KRENEWD_NOBLOCK)"),
			TFlagArgument(&o.suppress_initial_errors, 'S', U"suppress-initial-errors", U"KRENEWD_SUPPRESS_INITIAL_ERRORS", U"Suppress initial ticket errors when no keytab is found. Intended for login shells where the user may not have a keytab. (KRENEWD_SUPPRESS_INITIAL_ERRORS)"),
			TIntegerArgument(&o.renew_margin, 0U, U"renew-margin", U"KRENEWD_RENEW_MARGIN", true, false, U"Set the time margin (in seconds) before ticket expiry at which the next renewal is scheduled. Default is 60 seconds. (KRENEWD_RENEW_MARGIN)"),
			TPathArgument(&o.keytab, 'k', U"keytab", U"KRENEWD_KEYTAB", true, false, U"Specify the keytab file to use for authentication. If not specified, the keytab will be auto-detected. (KRENEWD_KEYTAB)"),
			TPathArgument(&o.lock_dir, 0U, U"lock-dir", U"KRENEWD_LOCKDIR", true, false, U"Specify the directory in which the singleton lock file is created. Ignored when lock-file is set. Default is /tmp. (KRENEWD_LOCKDIR)"),
			TPathArgument(&o.lock_file_override, 0U, U"lock-file", U"KRENEWD_LOCKFILE", true, false, U"Specify the exact singleton lock-file path. This takes precedence over lock-dir. (KRENEWD_LOCKFILE)"),
			TFlagArgument(&o.journal, 'J', U"journal", U"KRENEWD_JOURNAL", U"When specified krenewd will also send all log messages to systemd-journal *in addition* to logging to stderr' (KRENEWD_JOURNAL)"),
			TStringArgument(&o.principal, 'P', U"principal", U"KRENEWD_PRINCIPAL", true, false, U"Specify the ticket principal name. Default is the linux user account name. For the root user host/fqdn@domain is used instead. (KRENEWD_PRINCIPAL)")
		);

		o.interval_seconds = i;
		return o;
	}

	/**********************************************/

	usys_t HashDJB2(const TString& str)
	{
		usys_t hash = 5381;
		for(auto c : str.chars)
			hash = ((hash << 5) + hash) + c; // hash * 33 + c
		return hash;
	}

	TString TicketCacheKey(const TString& url, const bool is_dir_cache)
	{
		// split the "TYPE:residual" URL into type string and residual name
		const usys_t pos = url.Find(U':');
		EL_ERROR(pos == NEG1, TException, U"malformed credential cache URL");
		TString cache_type = url;
		cache_type.Cut(0, url.Length() - pos);	// keep only the type prefix
		TString cache_name = url;
		cache_name.Cut(pos + 1, 0);				// keep only the residual name

		if(is_dir_cache)
		{
			// DIR cache names include the primary cache entry as last path component; strip it to identify the cache directory
			TPath p = cache_name;
			p.Truncate(1);
			cache_name = p.ToString();
		}

		return cache_type + cache_name;
	}

	TString DefaultTicketCacheKey()
	{
		TKerberosTicketCache& cache = TKerberosContext::DefaultTicketCache();
		return TicketCacheKey(cache.URL(), cache.Type() == EKerberosCacheType::DIR);
	}

	bool GetTicketTimes(const TString& principal, TTime& expiration, TTime& renew_until)
	{
		try
		{
			TKerberosTicketCache& cache = TKerberosContext::DefaultTicketCache();
			const TKerberosPrincipal princ(cache.context, EPrincipalType::UNKNOWN, principal);
			if(!cache.Contains(princ))
				return false;
			const TKerberosCredentials creds = cache.Retrieve(princ);
			expiration = creds.ValidUntil();
			renew_until = creds.RenewUntil();
			return true;
		}
		catch(const IException&)
		{
			return false;
		}
	}

	/**********************************************/

	void LogMessage(TString msg)
	{
		if(journal)
		{
			auto cstr_msg = msg.MakeCStr();
			auto cstr_session_id = session_id.MakeCStr();
			auto cstr_principal = principal.MakeCStr();
			auto cstr_username = username.MakeCStr();

			sd_journal_send(
				"MESSAGE=%s", cstr_msg.get(),
				"PRIORITY=%i", LOG_INFO,
				"PID=%d", getpid(),
				"PPID=%d", getppid(),
				"SESSION=%s", cstr_session_id.get(),
				"MASTER_PID=%d", (unsigned)master_pid,
				"PRINCIPAL=%s", cstr_principal.get(),
				"USER=%s", cstr_username.get(),
				NULL
			);
		}

		term << msg;
	}

	bool AcquireNewTicket(const TString& principal, const TPath& keytab)
	{
		EL_ERROR(keytab.IsEmpty(), TException, U"no keytab specified/found - cannot acquire new ticket");
		if(verbose) LogMessage(U"requesting new ticket from KDC ... ");
		TString stdout, stderr;
		const bool status = Env().execute_with_status(U"/usr/bin/kinit", { U"-k", U"-t", keytab.ToString(), principal }, &stdout, &stderr) == 0;
		if(verbose) LogMessage(status ? U"OK\n" : U"FAILED\n");
		if(verbose || !status) LogMessage(U"stdout:\n%s\nstderr:\n%s\n", stdout, stderr);
		return status;
	}

	bool RenewTicket(const TString& principal, const bool suppress_errors)
	{
		if(verbose) LogMessage(U"renewing ticket ... ");
		TString stdout, stderr;
		const bool status = Env().execute_with_status(U"/usr/bin/kinit", { U"-R", principal }, &stdout, &stderr) == 0;
		if(verbose) LogMessage(status ? U"OK\n" : U"FAILED\n");
		if((verbose || !status) && !suppress_errors)
			LogMessage(U"stdout:\n%s\nstderr:\n%s\n", stdout, stderr);
		return status;
	}

	bool IsSessionAlive(const TString& sid)
	{
		TString state;
		if(!Env().get_session_state(sid, state))
			return false;
		return state == U"online" || state == U"active";
	}

	bool IsProcessAlive(const pid_t pid)
	{
		return Env().is_process_alive(pid);
	}

	bool IsAlive(const s64_t master_pid, const TString& session_id)
	{
		if(session_id.Length() > 0)
			return IsSessionAlive(session_id);

		if(master_pid > 0)
			return IsProcessAlive((pid_t)master_pid);

		return true;
	}

	bool TryAcquireLock(TFile& lock_file)
	{
		if(verbose) LogMessage(U"trying to acquire lock ... ");
		if(flock(lock_file.Handle(), LOCK_EX|LOCK_NB) == -1)
		{
			if(errno == EWOULDBLOCK)
			{
				if(verbose) LogMessage(U"already taken\n");
				return false;
			}
			EL_THROW(TSyscallException, errno);
		}
		else
		{
			if(verbose) LogMessage(U"OK\n");
			return true;
		}
	}

	TPath FindKeytab(const TString& user, const TPath& home_dir)
	{
		TPath p;

		if( (p = TString::Format(U"/etc/%s.keytab", user)).Exists() )
			return p;

		if( (p = home_dir + U".krenewd/krb5.keytab").Exists() )
			return p;

		if( (p = home_dir + TString::Format(U"%s.keytab", user)).Exists() )
			return p;

		if( (p = home_dir + U"krb5.keytab").Exists() )
			return p;

		if( (p = home_dir + U".krb5.keytab").Exists() )
			return p;

		if( user == U"root" && (p = U"/etc/krb5.keytab").Exists() )
			return p;

		return TPath();
	}

	TPath ComputeLockFilePath(const TOptions& opts, const TString& user, const TString& princ, const TString& ticket_cache_key)
	{
		if(!opts.lock_file_override.IsEmpty())
			return opts.lock_file_override;

		TPath lock_dir = opts.lock_dir;
		if(lock_dir.IsEmpty())
			lock_dir = U"/tmp";

		TString username_safe = user;
		TString principal_safe = princ;
		principal_safe.Replace(TStringView(U"/"), TStringView(U"_"));
		username_safe.Replace(TStringView(U"/"), TStringView(U"_"));

		const TString lock_file_name = TString::Format(U"krenewd-%s-%s-%x.lock", username_safe, principal_safe, HashDJB2(ticket_cache_key));
		return lock_dir + lock_file_name;
	}

	void ShowVersion()
	{
		std::cerr<<
			"krenewd (Kerberos ticket refresh daemon) - " VERSION "\n"
			"Copyright (C) 2024 Simon Brennecke\n"
			"This program is free software: you can redistribute it and/or modify it under the terms of\n"
			"the GNU General Public License as published by the Free Software Foundation, either version 3\n"
			"of the License, or (at your option) any later version.\n"
			"This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;\n"
			"without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the\n"
			"GNU General Public License for more details.\n"
			"You should have received a copy of the GNU General Public License along with this program.\n"
			"If not, see <https://www.gnu.org/licenses/>.\n";
	}

	void CloseStdio()
	{
		// close stdin and stdout

		close(0);
		EL_SYSERR(dup2(2, 1));

		el1::io::text::terminal::stdin.handle.Close();
		el1::io::text::terminal::stdout.handle = el1::io::text::terminal::stderr.handle;
	}

	/**********************************************/

	int Run(TOptions& o)
	{
		TEnvironment& env = Env();
		bool lock_acquired = false;
		bool owns_ticket_cache = true;
		int exit_code = 0;
		TString princ = o.principal;

		verbose = o.verbose;
		journal = o.journal;

		try
		{
			if(o.show_version)
			{
				ShowVersion();
				return 0;
			}

			const TTime renew_interval(o.interval_seconds, 0);

			if(o.master_pid == -1 && o.session_id.Length() == 0)
				o.master_pid = (s64_t)env.getppid_fn();

			master_pid = o.master_pid;
			session_id = o.session_id;

			if(o.master_pid > 0)
			{
				LogMessage(U"monitoring process %d\n", o.master_pid);
				o.session_id = U"";
				session_id = U"";
			}

			if(o.session_id.Length() > 0 && verbose) LogMessage(U"monitoring session %q\n", o.session_id.MakeCStr().get());

			EL_ERROR(!IsAlive(o.master_pid, o.session_id), TException, U"master process or session is not alive");

			const uid_t uid = env.getuid_fn();
			TString user;
			TPath home_dir;
			EL_ERROR(!env.lookup_user(uid, user, home_dir), TException, TString::Format(U"unable to lookup username for current user with UID=%d in password database", uid));
			username = user;
			if(verbose) LogMessage(U"running as user %q (%d)\n", username, uid);

			const TString fqdn = env.read_text_file(U"/etc/hostname");
			if(princ.Length() == 0)
				princ = uid == 0 ? TString::Format(U"host/%s", fqdn) : user;
			principal = princ;
			LogMessage(U"using principal %q\n", principal);

			const TString ticket_cache_name = env.ticket_cache_key();
			if(verbose)
				LogMessage(U"detected ticket-cache: %s\n", ticket_cache_name);

			TPath keytab = o.keytab;
			if(keytab.IsEmpty())
			{
				if(verbose) LogMessage(U"no keytab file specified => searching ...\n");
				keytab = FindKeytab(user, home_dir);
				if(verbose && keytab.IsEmpty()) LogMessage(U"no keytab file found\n");
			}

			if(verbose && !keytab.IsEmpty()) LogMessage(U"using keytab %q\n", (const char*)keytab);

			const TPath lock_file_path = ComputeLockFilePath(o, user, princ, ticket_cache_name);
			if(verbose) LogMessage(U"using lock-file: %q\n", lock_file_path.ToString());
			TFile lock_file(lock_file_path, TAccess::RW, ECreateMode::NX);
			lock_acquired = o.no_lock || TryAcquireLock(lock_file);

			if(o.no_passive && !lock_acquired)
			{
				if(verbose) LogMessage(U"lock already taken and passive mode disabled => exiting\n");
				return 0;
			}

			const bool suppress_errors = o.suppress_initial_errors && keytab.IsEmpty();

			if(lock_acquired)
			{
				if(suppress_errors)
				{
					// No keytab found and initial errors are suppressed (login shell context).
					// Try to renew an existing ticket once, but don't acquire a new ticket
					// (since there's no keytab) and don't block or print errors.
					RenewTicket(princ, true);
				}
				else
				{
					while( !(RenewTicket(princ) || AcquireNewTicket(princ, keytab)) && !o.no_block )
						env.sleep(TTime(5, 0));
				}
			}

			bool run_daemon = o.foreground;
			if(!o.foreground)
			{
				const pid_t child_pid = env.fork_process();
				if(child_pid == 0)
				{
					env.setsid_call();
					run_daemon = true;
				}
				else
				{
					// The child owns the lock and the credential cache from here on.
					// The parent must not destroy the ticket while reporting startup success.
					owns_ticket_cache = false;
				}
			}

			if(run_daemon)
			{
				if(verbose) LogMessage(U"entering normal operation\n");
				env.sleep(renew_interval);
				while(IsAlive(o.master_pid, o.session_id))
				{
					if(!lock_acquired)
						lock_acquired = TryAcquireLock(lock_file);

					if(lock_acquired)
					{
						bool success = RenewTicket(princ, suppress_errors);
						if(!success && !keytab.IsEmpty())
							success = AcquireNewTicket(princ, keytab);

						// Schedule the next renewal based on the ticket's expiration time.
						TTime next_renewal = env.now() + renew_interval; // default fallback
						if(success)
						{
							TTime expiration, renew_until;
							if(env.get_ticket_times(princ, expiration, renew_until))
							{
								next_renewal = expiration - TTime(o.renew_margin, 0);
								if(verbose)
									LogMessage(U"ticket expires in %d seconds; next renewal scheduled\n",
										(expiration - env.now()).ConvertToI(EUnit::SECONDS));
							}
						}

						TTime now = env.now();
						TTime sleep_time = next_renewal - now;
						if(sleep_time < TTime(0))
							sleep_time = TTime(0);
						env.sleep(sleep_time);
					}
					else
					{
						env.sleep(renew_interval);
					}
				}

				if(verbose) LogMessage(U"master process terminated => exiting\n");
			}
		}
		catch(const IException& e)
		{
			e.Print("TOP LEVEL");
			exit_code = 1;
		}

		if(owns_ticket_cache && (lock_acquired || o.no_lock) && o.destroy)
			env.execute_with_status(U"/usr/bin/kdestroy", { U"-p", princ }, nullptr, nullptr);

		return exit_code;
	}

	/**********************************************/

	int Main(int argc, char* argv[], const bool close_stdio)
	{
		try
		{
			TOptions opts = ParseOptions(argc, argv);

			if(close_stdio)
			{
				chdir("/");
				CloseStdio();
				mlockall(MCL_CURRENT|MCL_FUTURE);
				EL_SYSERR(umask(0077));
			}

			if(opts.trace)
				EnvironmentVariables().Set(U"KRB5_TRACE", U"/dev/stderr");

			return Run(opts);
		}
		catch(const shutdown_t&)
		{
			return 0;
		}
	}
}
