#include "image/program/sandbox.hpp"

#include "base/fd.hpp"
#include "base/limits.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

namespace minnow::image {
namespace {

#ifndef __SANITIZE_ADDRESS__
// Enough to decode the largest picture allowed, with room to resize it.
constexpr rlim_t memory_limit = rlim_t{640} << 20;
constexpr rlim_t small_memory_limit = rlim_t{128} << 20;
#endif
// The largest pictures take almost two seconds on a fast computer.
constexpr rlim_t cpu_seconds = 6;
constexpr suseconds_t small_cpu_microseconds = 300'000;

// Everything the decoders need. Threads are for librsvg's filters.
constexpr std::array allowed_calls{
    __NR_read,
    __NR_pread64,
    __NR_readv,
    __NR_write,
    __NR_writev,
    __NR_pwrite64,
    __NR_close,
    __NR_lseek,
    __NR_fstat,
    __NR_newfstatat,
    __NR_statx,
    __NR_statfs,
    __NR_fstatfs,
    __NR_getdents64,
    __NR_faccessat,
    __NR_faccessat2,
    __NR_readlinkat,
    __NR_getcwd,
    __NR_fcntl,
    __NR_munmap,
    __NR_mremap,
    __NR_madvise,
    __NR_brk,
    __NR_futex,
    __NR_rt_sigaction,
    __NR_rt_sigprocmask,
    __NR_rt_sigreturn,
    __NR_sigaltstack,
    __NR_exit,
    __NR_exit_group,
    __NR_clock_gettime,
    __NR_clock_getres,
    __NR_gettimeofday,
    __NR_nanosleep,
    __NR_clock_nanosleep,
    __NR_getrandom,
    __NR_sched_yield,
    __NR_sched_getaffinity,
    __NR_getpid,
    __NR_gettid,
    __NR_getuid,
    __NR_geteuid,
    __NR_getgid,
    __NR_getegid,
    __NR_uname,
    __NR_sysinfo,
    __NR_set_robust_list,
    __NR_rseq,
    __NR_restart_syscall,
#ifdef __NR_access
    __NR_access,
#endif
#ifdef __NR_readlink
    __NR_readlink,
#endif
#ifdef __NR_stat
    __NR_stat,
    __NR_lstat,
#endif
#ifdef __NR_time
    __NR_time,
#endif
};

#if defined(__x86_64__)
constexpr unsigned architecture = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr unsigned architecture = AUDIT_ARCH_AARCH64;
#elif defined(__riscv) && __riscv_xlen == 64
constexpr unsigned architecture = AUDIT_ARCH_RISCV64;
#else
constexpr unsigned architecture = 0;
#endif

constexpr unsigned refuse(int error) {
    return SECCOMP_RET_ERRNO | static_cast<unsigned>(error);
}

void restrict_calls(bool may_open) {
    if (architecture == 0) {
        return;
    }
    std::vector<sock_filter> program;
    const auto load = [&program](std::size_t offset) {
        program.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<unsigned>(offset)));
    };
    const auto answer = [&program](unsigned value) {
        program.push_back(BPF_STMT(BPF_RET | BPF_K, value));
    };
    const auto call = [&program](long number, std::uint8_t skip) {
        program.push_back(
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(number), 0, skip));
    };
    // Looks at one argument: the call is allowed if the bits are set, or not set.
    const auto depends = [&](long number, std::size_t argument, unsigned bits, bool wanted) {
        call(number, 4);
        // The lower half comes first on every architecture above.
        load(offsetof(seccomp_data, args) + argument * sizeof(__u64));
        program.push_back(BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, bits, 0, 1));
        answer(wanted ? SECCOMP_RET_ALLOW : refuse(EPERM));
        answer(wanted ? refuse(EPERM) : SECCOMP_RET_ALLOW);
    };

    load(offsetof(seccomp_data, arch));
    program.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, architecture, 1, 0));
    answer(SECCOMP_RET_KILL_PROCESS);
    load(offsetof(seccomp_data, nr));
    for (const long number : allowed_calls) {
        call(number, 1);
        answer(SECCOMP_RET_ALLOW);
    }
    if (may_open) {
        call(__NR_openat, 1);
        answer(SECCOMP_RET_ALLOW);
#ifdef __NR_open
        call(__NR_open, 1);
        answer(SECCOMP_RET_ALLOW);
#endif
    }
    depends(__NR_mmap, 2, PROT_EXEC, false);
    depends(__NR_mprotect, 2, PROT_EXEC, false);
    // Threads, but no processes. glibc falls back to this from clone3, whose
    // arguments cannot be checked.
    depends(__NR_clone, 0, CLONE_THREAD, true);
    // As if this kernel did not know the call. Libraries are ready for that.
    answer(refuse(ENOSYS));

    const sock_fprog filter{.len = static_cast<unsigned short>(program.size()),
                            .filter = program.data()};
    syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, 0, &filter);
}

void limit(__rlimit_resource resource, rlim_t soft, rlim_t hard) {
    const rlimit value{.rlim_cur = soft, .rlim_max = hard};
    setrlimit(resource, &value);
}

} // namespace

bool restrict_files(const std::vector<Access> &allowed) {
    const long version =
        syscall(__NR_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (version < 1) {
        return false;
    }
    constexpr __u64 read = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR;
    __u64 write = LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                  LANDLOCK_ACCESS_FS_MAKE_REG;
    if (version >= 3) {
        write |= LANDLOCK_ACCESS_FS_TRUNCATE;
    }
    landlock_ruleset_attr rules{};
    rules.handled_access_fs =
        read | write | LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_REMOVE_DIR |
        LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_SOCK |
        LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM;
    const Fd ruleset(static_cast<int>(
        syscall(__NR_landlock_create_ruleset, &rules, sizeof(rules.handled_access_fs), 0)));
    if (!ruleset) {
        return false;
    }
    for (const auto &[path, may_write] : allowed) {
        const Fd folder(open(path.c_str(), O_PATH | O_CLOEXEC));
        if (folder) {
            const landlock_path_beneath_attr rule{.allowed_access = may_write ? read | write : read,
                                                  .parent_fd = folder.get()};
            syscall(__NR_landlock_add_rule, ruleset.get(), LANDLOCK_RULE_PATH_BENEATH, &rule, 0);
        }
    }
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
           syscall(__NR_landlock_restrict_self, ruleset.get(), 0) == 0;
}

void confine_decoder(Share share) {
    // It must not outlive minnow-image, nor leave a copy of the file in a crash report.
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    prctl(PR_SET_DUMPABLE, 0);
    close_range(3, ~0U, 0);
    limit(RLIMIT_CPU, cpu_seconds, cpu_seconds + 1);
    limit(RLIMIT_FSIZE, limits::image_bytes, limits::image_bytes);
    limit(RLIMIT_CORE, 0, 0);
    limit(RLIMIT_NOFILE, 64, 64);
#ifndef __SANITIZE_ADDRESS__
    // The address sanitizer reserves far more than this for itself.
    const rlim_t memory = share == Share::small ? small_memory_limit : memory_limit;
    limit(RLIMIT_DATA, memory, memory);
#endif
    if (share == Share::small) {
        // The limit above only knows whole seconds.
        const itimerval timer{.it_interval = {},
                              .it_value = {.tv_sec = 0, .tv_usec = small_cpu_microseconds}};
        setitimer(ITIMER_PROF, &timer, nullptr);
    }
    // Drawings may contain text, so fonts have to stay readable.
    std::vector<Access> fonts{{"/etc/fonts"},
                              {"/usr/share/fonts"},
                              {"/usr/share/fontconfig"},
                              {"/usr/local/share/fonts"},
                              {"/var/cache/fontconfig"}};
    if (const char *home = std::getenv("HOME"); home != nullptr && *home == '/') {
        for (const auto *folder :
             {"/.fonts", "/.local/share/fonts", "/.config/fontconfig", "/.cache/fontconfig"}) {
            fonts.push_back({std::string(home) + folder});
        }
    }
    const bool may_open = restrict_files(fonts);
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    restrict_calls(may_open);
}

} // namespace minnow::image
