#include <gtest/gtest.h>
#include "fake_env.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <fstream>

using namespace ::testing;
using namespace krenewd;
using namespace krenewd::test;

namespace
{
	// Exercises the LogMessage template (TString::Format) with a wide range of
	// specifier combinations, with journal logging both off and on.
	TEST(krenewd_logging, LogMessage_FormatSpecifiers)
	{
		journal = false;
		LogMessage(U"plain\n");
		LogMessage(U"int %d\n", 42);
		LogMessage(U"neg int %d\n", -7);
		LogMessage(U"hex %x\n", (usys_t)0xdeadbeef);
		LogMessage(U"string %s\n", U"hello");
		LogMessage(U"quoted %q\n", U"with \"quotes\" and \\ backslash");
		LogMessage(U"char %c\n", (char32_t)U'x');
		LogMessage(U"multi %d %s %q %x\n", 1, U"two", U"three", (usys_t)4);
		LogMessage(U"unicode %s\n", U"h\x00e4llo \x2603");
		LogMessage(U"empty %s|%q|%d\n", U"", U"", 0);
		LogMessage(U"percent %%\n");

		journal = true;
		LogMessage(U"journal on: %d %s\n", 42, U"answer");
		LogMessage(U"plain journal\n");
		journal = false;
	}

	class TVerboseTest : public ::testing::Test
	{
		protected:
			TFakeEnv fake;
			TPath tmp;

			void SetUp() override
			{
				tmp = MakeTempDir("verbose");
				fake.home_dir = tmp;
				fake.Install();
				verbose = true;
			}

			void TearDown() override
			{
				verbose = false;
				journal = false;
				InstallEnvironment(nullptr);
				RemoveTempDir(tmp);
			}
	};

	// verbose variants of the kinit wrappers, success and failure paths
	TEST_F(TVerboseTest, AcquireNewTicket_Verbose)
	{
		fake.exec_default_result = 0;
		EXPECT_TRUE(AcquireNewTicket(U"user@R", tmp + U"keytab"));
		fake.exec_default_result = 1;
		EXPECT_FALSE(AcquireNewTicket(U"user@R", tmp + U"keytab"));
	}

	TEST_F(TVerboseTest, RenewTicket_Verbose)
	{
		fake.exec_default_result = 0;
		EXPECT_TRUE(RenewTicket(U"user@R"));
		fake.exec_default_result = 1;
		EXPECT_FALSE(RenewTicket(U"user@R"));
		EXPECT_FALSE(RenewTicket(U"user@R", true)); // suppressed failure: no error output
	}

	TEST_F(TVerboseTest, TryAcquireLock_VerboseTakenAndFree)
	{
		const TPath lock_path = tmp + U"v.lock";
		TFile lock_file(lock_path, TAccess::RW, ECreateMode::NX);
		EXPECT_TRUE(TryAcquireLock(lock_file)); // verbose "OK"

		TFile lock_file2(lock_path, TAccess::RW, ECreateMode::NX);
		EXPECT_FALSE(TryAcquireLock(lock_file2)); // verbose "already taken"
	}

	// verbose Run with no keytab anywhere (covers the search/not-found log lines)
	// and the lock-taken no-passive exit message
	TEST_F(TVerboseTest, Run_VerboseNoKeytabNoPassiveLockTaken)
	{
		TOptions o;
		o.foreground = true;
		o.master_pid = 4242;
		o.principal = U"testuser@EXAMPLE.COM";
		o.keytab = TPath(); // empty home dir -> nothing found
		o.lock_file_override = tmp + U"v2.lock";
		o.no_passive = true;
		fake.alive_budget = 5;

		const int fd = open((tmp + U"v2.lock").ToString().MakeCStr().get(), O_CREAT|O_RDWR, 0600);
		ASSERT_GE(fd, 0);
		ASSERT_EQ(flock(fd, LOCK_EX|LOCK_NB), 0);

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_EQ(fake.ExecCallCount(), 0u);

		flock(fd, LOCK_UN);
		close(fd);
	}

	// verbose Run with keytab autodetected (covers the "using keytab" log line)
	TEST_F(TVerboseTest, Run_VerboseKeytabAutodetected)
	{
		{ std::ofstream f((tmp + U"krb5.keytab").ToString().MakeCStr().get()); f.put('x'); }
		TOptions o;
		o.foreground = true;
		o.master_pid = 4242;
		o.principal = U"testuser@EXAMPLE.COM";
		o.keytab = TPath();
		o.lock_file_override = tmp + U"v3.lock";
		fake.alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));
	}

	// session monitoring without verbose (covers the non-verbose session branch)
	TEST_F(TVerboseTest, Run_SessionMonitoringNonVerbose)
	{
		TOptions o;
		o.foreground = true;
		o.master_pid = -1;
		o.session_id = U"c3";
		o.principal = U"testuser@EXAMPLE.COM";
		o.keytab = tmp + U"keytab";
		{ std::ofstream f((tmp + U"keytab").ToString().MakeCStr().get()); f.put('x'); }
		o.lock_file_override = tmp + U"v4.lock";
		verbose = false;
		fake.session_alive_budget = 2;
		fake.exec_default_result = 0;

		EXPECT_EQ(krenewd::Run(o), 0);
		EXPECT_TRUE(fake.ExecCalled(U"/usr/bin/kinit"));
	}
}
