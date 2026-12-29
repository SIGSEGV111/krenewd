.DEFAULT_GOAL := all

STD_PROFILE := cxx-apps
STD_ENABLE_X86_64_V2 := 1
USE_EL1 := 1
CI_ENABLE := 1
WITH_GTEST := 1

# Code coverage (llvm source-based instrumentation) for the debug build; the
# coverage-report target below runs the debug tests and renders llvm-cov output.
WITH_COVERAGE ?= 1
COVERAGE_CXXFLAGS ?= -fprofile-instr-generate -fcoverage-mapping

CXX := clang++
CXX_STANDARD := gnu++20
RELEASE_CXXFLAGS := -Os -g -DNDEBUG -flto=auto
DEBUG_CXXFLAGS := -O0 -g3 -fno-omit-frame-pointer
ifeq ($(WITH_COVERAGE),1)
DEBUG_CXXFLAGS += $(COVERAGE_CXXFLAGS)
endif
PACKAGE_NAMES :=

BINDIR ?= /usr/bin
MANDIR ?= /usr/share/man
UNITDIR ?= /usr/lib/systemd/system
LIBEXECDIR ?= /usr/libexec/krenewd
NFSCONFDIR ?= /etc/nfs.conf.d

PROGRAM_IDS := MAIN
PROGRAM_MAIN_NAME := krenewd
PROGRAM_MAIN_SOURCES := krenewd.cpp krenewd_core.cpp
PROGRAM_MAIN_LDLIBS := -lsystemd -lkrb5
PROGRAM_MAIN_VERIFY_ARGS := --version
PROJECT_HEADERS := krenewd_core.hpp

TEST_IDS := MAIN
TEST_MAIN_NAME := krenewd-test
TEST_MAIN_SOURCES := krenewd_core.cpp $(wildcard test/*.cpp)
TEST_MAIN_USE_GTEST := 1
TEST_MAIN_LDLIBS := -lsystemd -lkrb5

RPM_OUT_DIR = $(OUT_DIR)/rpm
RPM_PACKAGE_IDS := MAIN
RPM_MAIN_NAME := krenewd
RPM_MAIN_SPEC := krenewd.spec
RPM_MAIN_DEFINES = el1_version=$(EL1_VERSION)
RPM_MAIN_SOURCE_FILES := \
	krenewd.cpp krenewd_core.cpp krenewd_core.hpp $(wildcard test/*.cpp test/*.hpp) \
	krenewd.pam krenewd@.service \
	krenewd-migrate-service-instances.sh krenewd-nfs.conf \
	krenewd.spec README.md

include submodules/std-make-lib/Makefile.common

# -----------------------------------------------------------------------------
# Code coverage (llvm source-based coverage over the krenewd sources)
# -----------------------------------------------------------------------------

# Private report paths for the coverage-report target below. Do not override
# std-make-lib's COVERAGE_DIR/COVERAGE_PROFDATA/COVERAGE_LCOV here: std-make-lib
# computes them at include time and its ci coverage-export step depends on the
# defaults (gen/$(ARCH)/coverage + gen/jenkins/coverage.lcov).
KRENEWD_COVERAGE_DIR := $(DEBUG_DIR)/coverage
KRENEWD_COVERAGE_PROFILE_DIR := $(KRENEWD_COVERAGE_DIR)/profiles
KRENEWD_COVERAGE_HTML_DIR := $(KRENEWD_COVERAGE_DIR)/html
KRENEWD_COVERAGE_DATA := $(KRENEWD_COVERAGE_DIR)/coverage.profdata
KRENEWD_COVERAGE_LCOV := $(KRENEWD_COVERAGE_DIR)/coverage.lcov
KRENEWD_COVERAGE_SOURCES := krenewd.cpp krenewd_core.cpp
LLVM_PROFDATA ?= llvm-profdata
LLVM_COV ?= llvm-cov

.PHONY: coverage coverage-report check-coverage-tools

coverage: coverage-report

check-coverage-tools:
	command -v "$(LLVM_PROFDATA)" >/dev/null
	command -v "$(LLVM_COV)" >/dev/null

coverage-report: check-coverage-tools build-tests-debug
	rm -rf -- "$(KRENEWD_COVERAGE_PROFILE_DIR)"
	mkdir -p -- "$(KRENEWD_COVERAGE_PROFILE_DIR)"
	$(RUN_ENV) LLVM_PROFILE_FILE="$(abspath $(KRENEWD_COVERAGE_PROFILE_DIR))/%m-%p.profraw" \
		"$(TEST_MAIN_DEBUG_FILE)" $(TEST_GTEST_FLAGS)
	$(LLVM_PROFDATA) merge -sparse "$(KRENEWD_COVERAGE_PROFILE_DIR)"/*.profraw -o "$(KRENEWD_COVERAGE_DATA)"
	$(LLVM_COV) report "$(TEST_MAIN_DEBUG_FILE)" \
		-instr-profile="$(KRENEWD_COVERAGE_DATA)" \
		--sources $(KRENEWD_COVERAGE_SOURCES)
	rm -rf -- "$(KRENEWD_COVERAGE_HTML_DIR)"
	$(LLVM_COV) show "$(TEST_MAIN_DEBUG_FILE)" \
		-instr-profile="$(KRENEWD_COVERAGE_DATA)" \
		-format=html \
		-output-dir="$(KRENEWD_COVERAGE_HTML_DIR)" \
		-show-line-counts-or-regions \
		-show-instantiations=false \
		--sources $(KRENEWD_COVERAGE_SOURCES)
	$(LLVM_COV) export "$(TEST_MAIN_DEBUG_FILE)" \
		-instr-profile="$(KRENEWD_COVERAGE_DATA)" \
		-format=lcov \
		--sources $(KRENEWD_COVERAGE_SOURCES) \
		> "$(KRENEWD_COVERAGE_LCOV)"
	@echo "Coverage report: file://$(abspath $(KRENEWD_COVERAGE_HTML_DIR))/index.html"
	@echo "LCOV report: $(abspath $(KRENEWD_COVERAGE_LCOV))"

ARCH_RPM_NAME := $(RPM_MAIN_ARCH_FILE)
SRC_RPM_NAME := $(RPM_MAIN_SRC_FILE)

.PHONY: doc install rpm-install clean-project

doc: krenewd.1

krenewd.1: README.md $(STD_PROJECT_MAKEFILES)
	go-md2man < README.md > krenewd.1

install: release krenewd.1 krenewd.pam krenewd@.service krenewd-migrate-service-instances.sh krenewd-nfs.conf
	mkdir -p "$(BINDIR)" "$(MANDIR)/man1" "$(UNITDIR)" "$(LIBEXECDIR)" "$(NFSCONFDIR)"
	install -m 755 "$(PROGRAM_MAIN_RELEASE_FILE)" "$(BINDIR)/krenewd"
	install -m 755 krenewd.pam "$(BINDIR)/"
	install -m 755 krenewd-migrate-service-instances.sh "$(LIBEXECDIR)/"
	install -m 644 krenewd@.service "$(UNITDIR)/"
	install -m 644 krenewd-nfs.conf "$(NFSCONFDIR)/krenewd.conf"
	install -m 644 krenewd.1 "$(MANDIR)/man1/"

rpm-install: rpm
	zypper in "./$(ARCH_RPM_NAME)"

clean: clean-project
clean-project:
	rm -f -- krenewd.1 *.rpm
