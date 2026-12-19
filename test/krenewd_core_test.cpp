#include <gtest/gtest.h>
#include "fake_env.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <stdlib.h>
#include <fstream>

using namespace ::testing;
using namespace krenewd;
using namespace krenewd::test;
using namespace el1::system::time;

namespace
{
	TEST(krenewd_core, HashDJB2)
	{
		EXPECT_EQ(HashDJB2(U""), 5381u);
		EXPECT_EQ(HashDJB2(U"a"), 5381u * 33u + (usys_t)'a');
		// independent reference implementation
		usys_t expected = 5381;
		for(const char* p = "krenewd"; *p != '\0'; p++)
			expected = ((expected << 5) + expected) + (usys_t)(unsigned char)*p;
		EXPECT_EQ(HashDJB2(U"krenewd"), expected);
	}

	// the key is the type prefix concatenated with the residual (colon dropped), used only for lock file names
	TEST(krenewd_core, TicketCacheKey_File)
	{
		EXPECT_EQ(TicketCacheKey(U"FILE:/tmp/krb5cc_1000", false), TString(U"FILE/tmp/krb5cc_1000"));
	}

	TEST(krenewd_core, TicketCacheKey_Memory)
	{
		EXPECT_EQ(TicketCacheKey(U"MEMORY:session", false), TString(U"MEMORYsession"));
	}

	TEST(krenewd_core, TicketCacheKey_Keyring)
	{
		EXPECT_EQ(TicketCacheKey(U"KEYRING:persistent:1000", false), TString(U"KEYRINGpersistent:1000"));
	}

	TEST(krenewd_core, TicketCacheKey_DirStripsPrimaryCache)
	{
		EXPECT_EQ(TicketCacheKey(U"DIR:/var/krb5/user_creds/primary", true), TString(U"DIR/var/krb5/user_creds"));
	}

	TEST(krenewd_core, TicketCacheKey_MalformedThrows)
	{
		EXPECT_THROW(TicketCacheKey(U"no-colon-here", false), IException);
	}

	TEST(krenewd_core, DefaultTicketCacheKey_Real)
	{
		// resolves the process default cache without needing a KDC
		setenv("KRB5CCNAME", "FILE:/tmp/krb5cc_krenewd_test", 1);
		const TString key = DefaultTicketCacheKey();
		unsetenv("KRB5CCNAME");
		EXPECT_EQ(key, TString(U"FILE/tmp/krb5cc_krenewd_test"));
	}

	TEST(krenewd_core, GetTicketTimes_NoTicketReturnsFalse)
	{
		setenv("KRB5CCNAME", "FILE:/tmp/krb5cc_krenewd_test", 1);
		TTime expiration, renew_until;
		const bool result = GetTicketTimes(U"definitely-not-present@EXAMPLE.COM", expiration, renew_until);
		unsetenv("KRB5CCNAME");
		EXPECT_FALSE(result);
	}

	TEST(krenewd_core, GetTicketTimes_MalformedPrincipalReturnsFalse)
	{
		setenv("KRB5CCNAME", "FILE:/tmp/krb5cc_krenewd_test", 1);
		TTime expiration, renew_until;
		// krb5_parse_name fails on this, exercising the exception handler
		const bool result = GetTicketTimes(U"bad@@@principal@@@", expiration, renew_until);
		unsetenv("KRB5CCNAME");
		EXPECT_FALSE(result);
	}

	TEST(krenewd_core, FindKeytab_None)
	{
		const TPath home = MakeTempDir("fk-none");
		EXPECT_TRUE(FindKeytab(U"someuser", home).IsEmpty());
		RemoveTempDir(home);
	}

	TEST(krenewd_core, FindKeytab_HomeLocations)
	{
		const TPath home = MakeTempDir("fk-home");
		const std::string h = home.ToString().MakeCStr().get();

		// .krenewd/krb5.keytab has the highest precedence among home locations
		std::filesystem::create_directories(h + "/.krenewd");
		std::ofstream(h + "/.krenewd/krb5.keytab").put('x');
		std::ofstream(h + "/krb5.keytab").put('x');
		EXPECT_EQ(FindKeytab(U"someuser", home), TPath(TString((h + "/.krenewd/krb5.keytab").c_str())));

		std::filesystem::remove(h + "/.krenewd/krb5.keytab");
		std::ofstream(h + "/someuser.keytab").put('x');
		EXPECT_EQ(FindKeytab(U"someuser", home), TPath(TString((h + "/someuser.keytab").c_str())));

		std::filesystem::remove(h + "/someuser.keytab");
		EXPECT_EQ(FindKeytab(U"someuser", home), TPath(TString((h + "/krb5.keytab").c_str())));

		std::filesystem::remove(h + "/krb5.keytab");
		std::ofstream(h + "/.krb5.keytab").put('x');
		EXPECT_EQ(FindKeytab(U"someuser", home), TPath(TString((h + "/.krb5.keytab").c_str())));

		RemoveTempDir(home);
	}

	TEST(krenewd_core, FindKeytab_EtcLocations)
	{
		if(getuid() != 0)
			GTEST_SKIP() << "requires root to create files in /etc";

		// /etc/<user>.keytab beats all home locations
		const TPath home = MakeTempDir("fk-etc");
		const std::string h = home.ToString().MakeCStr().get();
		std::ofstream(h + "/krb5.keytab").put('x');
		std::ofstream("/etc/krenewdtest.keytab").put('x');
		EXPECT_EQ(FindKeytab(U"krenewdtest", home).ToString(), TString(U"/etc/krenewdtest.keytab"));
		std::filesystem::remove("/etc/krenewdtest.keytab");

		// root falls back to /etc/krb5.keytab only when no earlier location matches
		std::filesystem::remove(h + "/krb5.keytab");
		std::ofstream("/etc/krb5.keytab").put('x');
		EXPECT_EQ(FindKeytab(U"root", home).ToString(), TString(U"/etc/krb5.keytab"));
		std::filesystem::remove("/etc/krb5.keytab");

		// non-root user without /etc/<user>.keytab gets an empty result
		EXPECT_TRUE(FindKeytab(U"someuser", home).IsEmpty());

		RemoveTempDir(home);
	}

	TEST(krenewd_core, TryAcquireLock)
	{
		const TPath dir = MakeTempDir("lock");
		const TPath lock_path = dir + U"test.lock";

		TFile lock_file(lock_path, TAccess::RW, ECreateMode::NX);
		EXPECT_TRUE(TryAcquireLock(lock_file));

		// a second open file description cannot take the same flock
		TFile lock_file2(lock_path, TAccess::RW, ECreateMode::NX);
		EXPECT_FALSE(TryAcquireLock(lock_file2));

		// after closing, the lock can be taken again
		lock_file.Close();
		TFile lock_file3(lock_path, TAccess::RW, ECreateMode::NX);
		EXPECT_TRUE(TryAcquireLock(lock_file3));

		// flock on a closed handle fails with EBADF, which is rethrown
		lock_file3.Close();
		EXPECT_THROW(TryAcquireLock(lock_file3), TSyscallException);

		RemoveTempDir(dir);
	}

	TEST(krenewd_core, IsSessionAlive)
	{
		TFakeEnv fake;
		fake.Install();

		fake.session_query_ok = true; fake.session_state = U"online";
		EXPECT_TRUE(IsSessionAlive(U"c1"));
		fake.session_state = U"active";
		EXPECT_TRUE(IsSessionAlive(U"c1"));
		fake.session_state = U"closing";
		EXPECT_FALSE(IsSessionAlive(U"c1"));
		fake.session_query_ok = false;
		EXPECT_FALSE(IsSessionAlive(U"c1"));

		InstallEnvironment(nullptr);
	}

	TEST(krenewd_core, IsProcessAlive)
	{
		TFakeEnv fake;
		fake.Install();
		fake.alive_budget = 1;
		EXPECT_TRUE(IsProcessAlive(4242));
		EXPECT_FALSE(IsProcessAlive(4242));
		InstallEnvironment(nullptr);
	}

	TEST(krenewd_core, IsAlive)
	{
		TFakeEnv fake;
		fake.Install();

		// session id set -> session liveness decides
		fake.session_state = U"online";
		EXPECT_TRUE(IsAlive(-1, U"c1"));
		fake.session_state = U"closing";
		EXPECT_FALSE(IsAlive(-1, U"c1"));

		// no session, master pid set -> process liveness decides
		fake.alive_budget = 1;
		EXPECT_TRUE(IsAlive(4242, U""));
		EXPECT_FALSE(IsAlive(4242, U""));

		// neither set -> always alive
		EXPECT_TRUE(IsAlive(0, U""));
		EXPECT_TRUE(IsAlive(-1, U""));

		InstallEnvironment(nullptr);
	}

	TEST(krenewd_core, AcquireNewTicket)
	{
		TFakeEnv fake;
		fake.Install();

		fake.exec_default_result = 0;
		EXPECT_TRUE(AcquireNewTicket(U"user@R", U"/tmp/keytab"));
		EXPECT_EQ(fake.exec_calls.size(), 1u);
		EXPECT_EQ(fake.exec_calls[0].exe, TString(U"/usr/bin/kinit"));
		EXPECT_EQ(JoinArgs(fake.exec_calls[0].args), TString(U"-k -t /tmp/keytab user@R"));

		fake.exec_default_result = 1;
		EXPECT_FALSE(AcquireNewTicket(U"user@R", U"/tmp/keytab"));

		EXPECT_THROW(AcquireNewTicket(U"user@R", TPath()), IException);

		InstallEnvironment(nullptr);
	}

	TEST(krenewd_core, RenewTicket)
	{
		TFakeEnv fake;
		fake.Install();

		fake.exec_default_result = 0;
		EXPECT_TRUE(RenewTicket(U"user@R"));
		EXPECT_EQ(JoinArgs(fake.exec_calls[0].args), TString(U"-R user@R"));

		fake.exec_default_result = 1;
		EXPECT_FALSE(RenewTicket(U"user@R"));
		EXPECT_FALSE(RenewTicket(U"user@R", true)); // suppressed variant, same result

		InstallEnvironment(nullptr);
	}

	TEST(krenewd_core, ComputeLockFilePath_Override)
	{
		TOptions o;
		o.lock_file_override = U"/run/custom.lock";
		EXPECT_EQ(ComputeLockFilePath(o, U"user", U"princ@R", U"FILE:x"), TPath(U"/run/custom.lock"));
	}

	TEST(krenewd_core, ComputeLockFilePath_DefaultDir)
	{
		TOptions o;
		const TPath p = ComputeLockFilePath(o, U"user", U"princ@R", U"FILE:/tmp/krb5cc_0");
		const TString expected = TString::Format(U"/tmp/krenewd-user-princ@R-%x.lock", HashDJB2(U"FILE:/tmp/krb5cc_0"));
		EXPECT_EQ(p, TPath(expected));
	}

	TEST(krenewd_core, ComputeLockFilePath_CustomDirAndSanitization)
	{
		TOptions o;
		o.lock_dir = U"/var/lock";
		const TPath p = ComputeLockFilePath(o, U"host/x", U"host/fqdn@R", U"MEMORY:c");
		const TString expected = TString::Format(U"/var/lock/krenewd-host_x-host_fqdn@R-%x.lock", HashDJB2(U"MEMORY:c"));
		EXPECT_EQ(p, TPath(expected));
	}

	TEST(krenewd_core, LogMessage_PlainAndJournal)
	{
		journal = false;
		LogMessage(U"plain test message\n");
		journal = true;
		LogMessage(U"journal test message\n");
		LogMessage(U"formatted %d %s\n", 42, U"answer");
		journal = false;
	}

	TEST(krenewd_core, ParseOptions_Defaults)
	{
		// the process environment is snapshotted by el1; clear relevant keys from the live map
		auto& env_map = el1::system::task::EnvironmentVariables();
		for(const char* key : { "XDG_SESSION_ID", "KRENEWD_MASTER", "KRENEWD_INTERVAL", "KRENEWD_PRINCIPAL",
			"KRENEWD_KEYTAB", "KRENEWD_LOCKDIR", "KRENEWD_LOCKFILE", "KRENEWD_RENEW_MARGIN" })
			env_map.Remove(TString(key));

		char arg0[] = "krenewd";
		char* argv[] = { arg0 };
		const TOptions o = ParseOptions(1, argv);

		EXPECT_FALSE(o.show_version);
		EXPECT_FALSE(o.destroy);
		EXPECT_FALSE(o.foreground); // TFlagArgument resets flags to false unless given
		EXPECT_FALSE(o.no_passive);
		EXPECT_FALSE(o.no_lock);
		EXPECT_FALSE(o.no_block);
		EXPECT_FALSE(o.verbose);
		EXPECT_FALSE(o.trace);
		EXPECT_FALSE(o.suppress_initial_errors);
		EXPECT_EQ(o.master_pid, -1);
		EXPECT_EQ(o.interval_seconds, 10 * 60 / 3);
		EXPECT_EQ(o.renew_margin, 60);
		EXPECT_EQ(o.principal.Length(), 0u);
		EXPECT_TRUE(o.keytab.IsEmpty());
		EXPECT_TRUE(o.lock_dir.IsEmpty());
		EXPECT_TRUE(o.lock_file_override.IsEmpty());
	}

	TEST(krenewd_core, ParseOptions_AllFlags)
	{
		// TPathArgument validates existence, so point at real paths
		const TPath tmp = MakeTempDir("parse");
		{ std::ofstream f((tmp + U"x.lock").ToString().MakeCStr().get()); f.put('x'); }

		char arg0[] = "krenewd";
		char arg1[] = "-V"; char arg2[] = "-s"; char arg3[] = "c9";
		char arg4[] = "-m"; char arg5[] = "1234";
		char arg6[] = "-i"; char arg7[] = "30";
		char arg8[] = "-d"; char arg9[] = "-p"; char arg10[] = "-f";
		char arg11[] = "-v"; char arg12[] = "-t"; char arg13[] = "-l"; char arg14[] = "-b"; char arg15[] = "-S";
		char arg16[] = "--renew-margin"; char arg17[] = "5";
		char arg18[] = "-k"; char arg19[] = "/etc/hostname";
		char arg20[] = "--lock-dir"; char arg21[] = "/tmp";
		char arg22[] = "--lock-file";
		char arg23[256]; snprintf(arg23, sizeof(arg23), "%s", (tmp + U"x.lock").ToString().MakeCStr().get());
		char arg24[] = "-J";
		char arg25[] = "-P"; char arg26[] = "svc/host@R";
		char* argv[] = { arg0, arg1, arg2, arg3, arg4, arg5, arg6, arg7, arg8, arg9, arg10,
			arg11, arg12, arg13, arg14, arg15, arg16, arg17, arg18, arg19, arg20, arg21,
			arg22, arg23, arg24, arg25, arg26 };
		const TOptions o = ParseOptions(27, argv);

		EXPECT_TRUE(o.show_version);
		EXPECT_EQ(o.session_id, TString(U"c9"));
		EXPECT_EQ(o.master_pid, 1234);
		EXPECT_EQ(o.interval_seconds, 30);
		EXPECT_TRUE(o.destroy);
		EXPECT_TRUE(o.no_passive);
		EXPECT_TRUE(o.foreground);
		EXPECT_TRUE(o.verbose);
		EXPECT_TRUE(o.trace);
		EXPECT_TRUE(o.no_lock);
		EXPECT_TRUE(o.no_block);
		EXPECT_TRUE(o.suppress_initial_errors);
		EXPECT_EQ(o.renew_margin, 5);
		EXPECT_EQ(o.keytab, TPath(U"/etc/hostname"));
		EXPECT_EQ(o.lock_dir, TPath(U"/tmp"));
		EXPECT_EQ(o.lock_file_override, tmp + U"x.lock");
		EXPECT_TRUE(o.journal);
		EXPECT_EQ(o.principal, TString(U"svc/host@R"));

		RemoveTempDir(tmp);
	}

	TEST(krenewd_core, ParseOptions_EnvironmentFallback)
	{
		// el1 snapshots the process environment into a mutable map; use that
		auto& env_map = el1::system::task::EnvironmentVariables();
		env_map.Set(U"KRENEWD_INTERVAL", U"42");
		env_map.Set(U"KRENEWD_PRINCIPAL", U"envprinc@R");
		char arg0[] = "krenewd";
		char* argv[] = { arg0 };
		const TOptions o = ParseOptions(1, argv);
		EXPECT_EQ(o.interval_seconds, 42);
		EXPECT_EQ(o.principal, TString(U"envprinc@R"));
		env_map.Remove(U"KRENEWD_INTERVAL");
		env_map.Remove(U"KRENEWD_PRINCIPAL");
	}

	TEST(krenewd_core, DefaultEnvironment_Smoke)
	{
		InstallEnvironment(nullptr); // default environment
		TEnvironment& env = Env();

		TString out, err;
		EXPECT_EQ(env.execute_with_status(U"/bin/true", {}, &out, &err), 0);
		EXPECT_EQ(env.execute_with_status(U"/bin/false", {}, &out, &err), 1);

		TString state;
		EXPECT_FALSE(env.get_session_state(U"no-such-session-xyz", state));

		EXPECT_TRUE(env.is_process_alive(getpid()));
		EXPECT_FALSE(env.is_process_alive(0x7fffffff));

		TString name; TPath home;
		EXPECT_TRUE(env.lookup_user(getuid(), name, home));
		EXPECT_GT(name.Length(), 0u);
		EXPECT_FALSE(env.lookup_user(0x7fffffff, name, home)); // no such uid

		const TPath tmp = MakeTempDir("env-read");
		{ std::ofstream f(tmp.ToString().MakeCStr().get() + std::string("/f.txt")); f << "hello"; }
		EXPECT_EQ(env.read_text_file(tmp + U"f.txt"), TString(U"hello"));
		RemoveTempDir(tmp);

		EXPECT_NEAR(env.now().ConvertToI(EUnit::SECONDS), TTime::Now().ConvertToI(EUnit::SECONDS), 5);
		env.sleep(TTime(0, 0));

		EXPECT_EQ(env.getppid_fn(), getppid());
		EXPECT_EQ(env.getuid_fn(), getuid());

		// real kerberos-backed hooks (no KDC needed for these paths)
		setenv("KRB5CCNAME", "FILE:/tmp/krb5cc_krenewd_test", 1);
		EXPECT_EQ(env.ticket_cache_key(), TString(U"FILE/tmp/krb5cc_krenewd_test"));
		TTime exp, renew;
		EXPECT_FALSE(env.get_ticket_times(U"definitely-not-present@EXAMPLE.COM", exp, renew));
		unsetenv("KRB5CCNAME");
	}
}
