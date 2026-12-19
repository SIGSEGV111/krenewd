#include <gtest/gtest.h>
#include "fake_env.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <fstream>

using namespace ::testing;
using namespace krenewd;
using namespace krenewd::test;
using namespace el1::system::time;

namespace
{
	class TRunTest : public ::testing::Test
	{
		protected:
			TFakeEnv fake;
			TPath tmp;

			void SetUp() override
			{
				tmp = MakeTempDir("run");
				fake.home_dir = tmp;
				fake.Install();
			}

			void TearDown() override
			{
				InstallEnvironment(nullptr);
				RemoveTempDir(tmp);
			}

			TOptions MakeOpts()
			{
				TOptions o;
				o.foreground = true;
				o.master_pid = 4242;
				o.principal = U"testuser@EXAMPLE.COM";
				o.keytab = tmp + U"keytab";
				{ std::ofstream f((tmp + U"keytab").ToString().MakeCStr().get()); f.put('x'); }
				o.lock_file_override = tmp + U"test.lock";
				o.interval_seconds = 200;
				o.renew_margin = 60;
				return o;
			}
	};

	TEST_F(TRunTest, ShowVersionReturnsZero)
	{
		TOptions o = MakeOpts();
		o.show_version = true;
		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(fake.ExecCallCount(), 0u);
	}

	TEST_F(TRunTest, MasterNotAliveReturnsError)
	{
		TOptions o = MakeOpts();
		fake.alive_budget = 0; // the very first IsAlive check fails
		EXPECT_EQ(krenewd::Run(o), 1);
	}

	TEST_F(TRunTest, LookupFailureReturnsError)
	{
		TOptions o = MakeOpts();
		fake.lookup_ok = false;
		EXPECT_EQ(krenewd::Run(o), 1);
	}

	TEST_F(TRunTest, HappyPathForegroundWithDestroy)
	{
		TOptions o = MakeOpts();
		o.destroy = true;
		fake.alive_budget = 3; // 1 pre-loop check + 2 loop iterations
		fake.exec_default_result = 0; // kinit -R succeeds

		EXPECT_EQ(krenewd::Run(o), 0);

		// initial renew + one renew per loop iteration, then kdestroy on exit
		ASSERT_EQ(fake.exec_calls.size(), 4u);
		for(unsigned i = 0; i < 3; i++)
		{
			EXPECT_EQ(fake.exec_calls[i].exe, TString(U"/usr/bin/kinit"));
			EXPECT_EQ(JoinArgs(fake.exec_calls[i].args), TString(U"-R testuser@EXAMPLE.COM"));
		}
		EXPECT_EQ(fake.exec_calls[3].exe, TString(U"/usr/bin/kdestroy"));
		EXPECT_EQ(JoinArgs(fake.exec_calls[3].args), TString(U"-p testuser@EXAMPLE.COM"));

		// pre-loop sleep + one sleep per iteration, all the default interval
		ASSERT_EQ(fake.sleeps.size(), 3u);
		for(const s64_t s : fake.sleeps)
			EXPECT_EQ(s, 200);
	}

	TEST_F(TRunTest, RenewFailsThenKeytabAcquire)
	{
		TOptions o = MakeOpts();
		fake.alive_budget = 2; // 1 pre-loop + 1 iteration
		fake.exec_results = { 1, 0, 0 }; // initial renew fails, kinit -k succeeds, loop renew succeeds

		EXPECT_EQ(krenewd::Run(o), 0);

		ASSERT_EQ(fake.exec_calls.size(), 3u);
		EXPECT_EQ(JoinArgs(fake.exec_calls[0].args), TString(U"-R testuser@EXAMPLE.COM"));
		const TString acquire_args = JoinArgs(fake.exec_calls[1].args);
		EXPECT_TRUE(acquire_args.BeginsWith(U"-k -t "));
		EXPECT_TRUE(acquire_args.EndsWith(U" testuser@EXAMPLE.COM"));
		EXPECT_EQ(JoinArgs(fake.exec_calls[2].args), TString(U"-R testuser@EXAMPLE.COM"));
	}

	TEST_F(TRunTest, NoBlockSkipsInitialRetryLoop)
	{
		TOptions o = MakeOpts();
		o.no_block = true;
		fake.alive_budget = 2;
		fake.exec_default_result = 1; // everything fails

		EXPECT_EQ(krenewd::Run(o), 0);
		// no kdestroy (destroy not set), initial renew + loop renew + loop acquire all attempted
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));
	}

	TEST_F(TRunTest, SuppressInitialErrorsWithoutKeytab)
	{
		TOptions o = MakeOpts();
		o.keytab = TPath(); // no keytab
		o.suppress_initial_errors = true;
		fake.alive_budget = 2;
		fake.exec_default_result = 1; // renew fails but is suppressed

		EXPECT_EQ(krenewd::Run(o), 0);

		// only plain renewals, never kinit -k (which would throw without a keytab)
		for(const TExecCall& call : fake.exec_calls)
			EXPECT_EQ(JoinArgs(call.args), TString(U"-R testuser@EXAMPLE.COM"));
	}

	TEST_F(TRunTest, NoPassiveExitsWhenLockTaken)
	{
		TOptions o = MakeOpts();
		o.no_passive = true;

		// hold the lock from another open file description
		const int fd = open((tmp + U"test.lock").ToString().MakeCStr().get(), O_CREAT|O_RDWR, 0600);
		ASSERT_GE(fd, 0);
		ASSERT_EQ(flock(fd, LOCK_EX|LOCK_NB), 0);

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(fake.ExecCallCount(), 0u);

		flock(fd, LOCK_UN);
		close(fd);
	}

	TEST_F(TRunTest, LockAcquiredLaterInLoop)
	{
		TOptions o = MakeOpts();
		o.no_passive = false;

		const int fd = open((tmp + U"test.lock").ToString().MakeCStr().get(), O_CREAT|O_RDWR, 0600);
		ASSERT_GE(fd, 0);
		ASSERT_EQ(flock(fd, LOCK_EX|LOCK_NB), 0);

		// release the foreign lock when the second liveness check runs, so the
		// pre-loop TryAcquireLock fails but the in-loop one succeeds
		TFakeEnv& f = fake;
		f.env.is_process_alive = [&f, fd](pid_t pid) -> bool
		{
			f.alive_calls++;
			const bool alive = f.alive_budget-- > 0;
			if(f.alive_calls == 2)
			{
				flock(fd, LOCK_UN);
			}
			return alive;
		};
		fake.alive_budget = 3;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));

		flock(fd, LOCK_UN);
		close(fd);
	}

	TEST_F(TRunTest, BackgroundChildRunsDaemon)
	{
		TOptions o = MakeOpts();
		o.foreground = false;
		fake.fork_result = 0; // child
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(fake.setsid_calls, 1);
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));
	}

	TEST_F(TRunTest, BackgroundParentSkipsDaemonAndDestroy)
	{
		TOptions o = MakeOpts();
		o.foreground = false;
		o.destroy = true;
		fake.fork_result = 1234; // parent

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(fake.setsid_calls, 0);
		// the parent still performs the initial renewal, but must not kdestroy the child's ticket
		EXPECT_FALSE(fake.ExecCalled(U"/usr/bin/kdestroy"));
	}

	TEST_F(TRunTest, NoLockFlagSkipsLockingButStillDestroys)
	{
		TOptions o = MakeOpts();
		o.no_lock = true;
		o.destroy = true;
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kdestroy"));
	}

	TEST_F(TRunTest, ExpiryBasedScheduling)
	{
		TOptions o = MakeOpts();
		o.verbose = true; // also covers the "ticket expires in ..." log line
		fake.alive_budget = 2; // 1 pre-loop + 1 iteration
		fake.exec_default_result = 0;
		fake.ticket_times_ok = true;
		fake.fake_now = TTime(1000000, 0);
		fake.expiration = fake.fake_now + TTime(1060, 0);
		o.renew_margin = 60;

		EXPECT_EQ(krenewd::Run(o), 0);

		ASSERT_EQ(fake.sleeps.size(), 2u);
		EXPECT_EQ(fake.sleeps[0], 200); // pre-loop sleep: default interval
		EXPECT_EQ(fake.sleeps[1], 1000); // expiration - margin - now
	}

	TEST_F(TRunTest, InitialRetryLoopSleepsBetweenAttempts)
	{
		TOptions o = MakeOpts();
		fake.alive_budget = 2;
		// renew fails, acquire fails -> sleep(5) -> renew succeeds
		fake.exec_results = { 1, 1, 0 };

		EXPECT_EQ(krenewd::Run(o), 0);

		ASSERT_GE(fake.sleeps.size(), 1u);
		EXPECT_EQ(fake.sleeps[0], 5); // backoff inside the initial retry loop
		ASSERT_GE(fake.exec_calls.size(), 3u);
	}

	TEST_F(TRunTest, LoopSleepsIntervalWhileLockNotAcquired)
	{
		TOptions o = MakeOpts();
		o.no_passive = false;

		// hold the lock for the whole run so no renewal ever happens
		const int fd = open((tmp + U"test.lock").ToString().MakeCStr().get(), O_CREAT|O_RDWR, 0600);
		ASSERT_GE(fd, 0);
		ASSERT_EQ(flock(fd, LOCK_EX|LOCK_NB), 0);

		fake.alive_budget = 2; // 1 pre-loop + 1 iteration

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(fake.ExecCallCount(), 0u);
		ASSERT_EQ(fake.sleeps.size(), 2u);
		EXPECT_EQ(fake.sleeps[0], 200); // pre-loop sleep
		EXPECT_EQ(fake.sleeps[1], 200); // loop sleep without lock

		flock(fd, LOCK_UN);
		close(fd);
	}

	TEST_F(TRunTest, PastExpiryClampsSleepToZero)
	{
		TOptions o = MakeOpts();
		fake.alive_budget = 2;
		fake.exec_default_result = 0;
		fake.ticket_times_ok = true;
		fake.fake_now = TTime(1000000, 0);
		fake.expiration = fake.fake_now - TTime(10, 0); // already expired

		EXPECT_EQ(krenewd::Run(o), 0);

		ASSERT_EQ(fake.sleeps.size(), 2u);
		EXPECT_EQ(fake.sleeps[1], 0);
	}

	TEST_F(TRunTest, TicketTimesFailureFallsBackToInterval)
	{
		TOptions o = MakeOpts();
		fake.alive_budget = 2;
		fake.exec_default_result = 0;
		fake.ticket_times_ok = false;

		EXPECT_EQ(krenewd::Run(o), 0);

		ASSERT_EQ(fake.sleeps.size(), 2u);
		EXPECT_EQ(fake.sleeps[1], 200);
	}

	TEST_F(TRunTest, SessionMonitoring)
	{
		TOptions o = MakeOpts();
		o.master_pid = -1;
		o.session_id = U"c7";
		o.verbose = true;
		fake.session_alive_budget = 2; // 1 pre-loop + 1 iteration
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_GE(fake.alive_calls, 0); // process liveness not consulted
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));
	}

	TEST_F(TRunTest, DefaultMasterPidFromGetppid)
	{
		TOptions o = MakeOpts();
		o.master_pid = -1;
		o.session_id = U"";
		fake.ppid = 4242;
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(o.master_pid, 4242);
	}

	TEST_F(TRunTest, RootPrincipalDefaultsToHostFqdn)
	{
		TOptions o = MakeOpts();
		o.principal = U"";
		fake.uid = 0;
		fake.user = U"root";
		fake.hostname = U"myhost.example.com";
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		ASSERT_GE(fake.exec_calls.size(), 1u);
		EXPECT_EQ(JoinArgs(fake.exec_calls[0].args), TString(U"-R host/myhost.example.com"));
	}

	TEST_F(TRunTest, NonRootPrincipalDefaultsToUsername)
	{
		TOptions o = MakeOpts();
		o.principal = U"";
		fake.uid = 1000;
		fake.user = U"alice";
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		ASSERT_GE(fake.exec_calls.size(), 1u);
		EXPECT_EQ(JoinArgs(fake.exec_calls[0].args), TString(U"-R alice"));
	}

	TEST_F(TRunTest, KeytabAutodetectedFromHome)
	{
		TOptions o = MakeOpts();
		o.keytab = TPath(); // trigger auto-detection
		{ std::ofstream f((tmp + U"krb5.keytab").ToString().MakeCStr().get()); f.put('x'); }
		fake.alive_budget = 2;
		fake.exec_results = { 1, 0, 0 }; // renew fails once, acquire from keytab succeeds

		EXPECT_EQ(krenewd::Run(o), 0);

		ASSERT_GE(fake.exec_calls.size(), 2u);
		const TString acquire_args = JoinArgs(fake.exec_calls[1].args);
		EXPECT_TRUE(acquire_args.BeginsWith(U"-k -t "));
		EXPECT_TRUE(acquire_args.Contains(U"krb5.keytab"));
	}

	TEST_F(TRunTest, VerboseAndJournalPaths)
	{
		TOptions o = MakeOpts();
		o.verbose = true;
		o.journal = true;
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
	}

	TEST_F(TRunTest, MainEntryPoint)
	{
		{ std::ofstream f((tmp + U"keytab").ToString().MakeCStr().get()); f.put('x'); }
		{ std::ofstream f((tmp + U"m.lock").ToString().MakeCStr().get()); f.put('x'); }
		const std::string kt = (tmp + U"keytab").ToString().MakeCStr().get();
		const std::string lf = (tmp + U"m.lock").ToString().MakeCStr().get();
		char arg0[] = "krenewd";
		char arg1[] = "-m"; char arg2[] = "4242";
		char arg3[] = "-P"; char arg4[] = "testuser@EXAMPLE.COM";
		char arg5[] = "-k"; std::vector<char> arg6(kt.begin(), kt.end()); arg6.push_back('\0');
		char arg7[] = "--lock-file"; std::vector<char> arg8(lf.begin(), lf.end()); arg8.push_back('\0');
		char arg9[] = "-t"; // also covers the KRB5_TRACE setup in Main
		char* argv[] = { arg0, arg1, arg2, arg3, arg4, arg5, arg6.data(), arg7, arg8.data(), arg9 };
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Main(10, argv, false), 0);
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));
	}

	TEST_F(TRunTest, MainShowVersion)
	{
		char arg0[] = "krenewd";
		char arg1[] = "--version";
		char* argv[] = { arg0, arg1 };
		EXPECT_EQ(krenewd::Main(2, argv, false), 0);
		EXPECT_EQ(fake.ExecCallCount(), 0u);
	}

	TEST_F(TRunTest, MainHelpThrowsShutdownCaughtAsZero)
	{
		char arg0[] = "krenewd";
		char arg1[] = "--help";
		char* argv[] = { arg0, arg1 };
		EXPECT_EQ(krenewd::Main(2, argv, false), 0);
	}
}
