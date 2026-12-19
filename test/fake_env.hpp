#pragma once

#include "../krenewd_core.hpp"

#include <deque>
#include <vector>
#include <filesystem>
#include <unistd.h>

namespace krenewd::test
{
	struct TExecCall
	{
		TString exe;
		TList<TString> args;
	};

	// A fully scripted TEnvironment plus the state the fake closures capture.
	struct TFakeEnv
	{
		TEnvironment env;

		std::vector<TExecCall> exec_calls;
		std::deque<int> exec_results;	// consumed in order; when empty, exec_default_result is used
		int exec_default_result = 0;

		bool session_query_ok = true;
		TString session_state = U"online";
		int session_alive_budget = 100;	// number of successful session queries before the session is reported dead

		int alive_budget = 100;				// number of "alive" answers from is_process_alive
		int alive_calls = 0;

		std::vector<s64_t> sleeps;			// recorded sleep durations in seconds
		TTime fake_now = TTime(1000000, 0);

		TString hostname = U"testhost";
		bool lookup_ok = true;
		uid_t uid = 1000;
		TString user = U"testuser";
		TPath home_dir;

		TString cache_key = U"FILE:/tmp/krb5cc_test";
		bool ticket_times_ok = false;
		TTime expiration = TTime(0, 0);
		TTime renew_until = TTime(0, 0);

		pid_t fork_result = -1;				// returned by fork_process when >= 0
		int setsid_calls = 0;
		pid_t ppid = 4242;

		TFakeEnv()
		{
			env.execute_with_status = [this](const TPath& exe, const TList<TString>& args, TString* stdout, TString* stderr) -> int
			{
				exec_calls.push_back({ exe.ToString(), args });
				if(stdout != nullptr) *stdout = U"fake-stdout";
				if(stderr != nullptr) *stderr = U"fake-stderr";
				int result = exec_default_result;
				if(!exec_results.empty())
				{
					result = exec_results.front();
					exec_results.pop_front();
				}
				return result;
			};
			env.get_session_state = [this](const TString& sid, TString& state) -> bool
			{
				if(!session_query_ok || session_alive_budget-- <= 0)
					return false;
				state = session_state;
				return true;
			};
			env.is_process_alive = [this](pid_t pid) -> bool
			{
				alive_calls++;
				return alive_budget-- > 0;
			};
			env.sleep = [this](const TTime& duration)
			{
				sleeps.push_back(duration.ConvertToI(EUnit::SECONDS));
			};
			env.now = [this]() -> TTime
			{
				return fake_now;
			};
			env.read_text_file = [this](const TPath& path) -> TString
			{
				return hostname;
			};
			env.lookup_user = [this](uid_t looked_up_uid, TString& name, TPath& home) -> bool
			{
				if(!lookup_ok)
					return false;
				name = user;
				home = home_dir;
				return true;
			};
			env.ticket_cache_key = [this]() -> TString
			{
				return cache_key;
			};
			env.get_ticket_times = [this](const TString& princ, TTime& exp, TTime& renew) -> bool
			{
				exp = expiration;
				renew = renew_until;
				return ticket_times_ok;
			};
			env.fork_process = [this]() -> pid_t
			{
				return fork_result;
			};
			env.setsid_call = [this]() -> int
			{
				setsid_calls++;
				return 0;
			};
			env.getppid_fn = [this]() -> pid_t
			{
				return ppid;
			};
			env.getuid_fn = [this]() -> uid_t
			{
				return uid;
			};
		}

		// Installs this fake as the active environment.
		void Install()
		{
			InstallEnvironment(&env);
		}

		bool ExecCalled(const TString& exe) const
		{
			for(const TExecCall& call : exec_calls)
				if(call.exe == exe)
					return true;
			return false;
		}

		unsigned ExecCallCount() const
		{
			return (unsigned)exec_calls.size();
		}
	};

	inline TString JoinArgs(const TList<TString>& args)
	{
		TString joined;
		for(const TString& a : args)
		{
			if(joined.Length() > 0)
				joined += U' ';
			joined += a;
		}
		return joined;
	}

	inline TPath MakeTempDir(const std::string& name)
	{
		const std::filesystem::path dir = std::filesystem::temp_directory_path() /
			("krenewd-test-" + std::to_string((long long)getpid()) + "-" + name);
		std::filesystem::create_directories(dir);
		return TPath(TString(dir.string().c_str()));
	}

	inline void RemoveTempDir(const TPath& dir)
	{
		std::error_code ec;
		std::filesystem::remove_all(std::filesystem::path(dir.ToString().MakeCStr().get()), ec);
	}
}
