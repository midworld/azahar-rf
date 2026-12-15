// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include "core/arm/nce/nce_host.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <linux/futex.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace Core::NCE {

namespace {

std::uint64_t NowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

void FutexWake(std::uint32_t* address) {
    syscall(SYS_futex, address, FUTEX_WAKE, 0x7fffffff, nullptr, nullptr, 0);
}

void FutexWait(std::uint32_t* address, std::uint32_t expected, std::uint64_t timeout_ns) {
    timespec ts;
    ts.tv_sec = static_cast<time_t>(timeout_ns / 1'000'000'000ull);
    ts.tv_nsec = static_cast<long>(timeout_ns % 1'000'000'000ull);
    syscall(SYS_futex, address, FUTEX_WAIT, expected, &ts, nullptr, 0);
}

/// Rests until the word may have changed: read so that the processor's exclusive monitor watches
/// its line, a wait for an event ends when another processor writes there, or at the latest at the
/// next tick of the kernel's event stream (100 us on arm64). Returns at once if it differs from
/// `seen` already.
inline void RestWhile(std::uint32_t* word, std::uint32_t seen) {
#if defined(__aarch64__)
    std::uint32_t value;
    asm volatile("ldaxr %w0, [%1]" : "=r"(value) : "r"(word) : "memory");
    if (value == seen) {
        asm volatile("wfe" ::: "memory");
    }
    asm volatile("clrex" ::: "memory");
#else
    (void)word;
    (void)seen;
#endif
}

/// Ends the wait for an event of every processor that is in one
inline void SendEvent() {
#if defined(__aarch64__)
    asm volatile("sev" ::: "memory");
#endif
}

/// The generic timer, which the runner reads too. (Read as it comes, without waiting for the
/// instructions before it: what is timed with it is far longer than that leaves open, and the
/// wait costs more than the read.)
inline std::uint64_t Counter() {
#if defined(__aarch64__)
    std::uint64_t value;
    asm volatile("mrs %0, cntvct_el0" : "=r"(value));
    return value;
#else
    return NowNs();
#endif
}

static_assert(sizeof(NceCore) == NCE_CORE_SIZE);
static_assert(offsetof(NceCore, regs) == NCE_CORE_REGS);
static_assert(offsetof(NceCore, vfp) == NCE_CORE_VFP);
static_assert(offsetof(NceControl, hand) == 64);
static_assert(offsetof(NceHandover, clock) == 64);
static_assert(offsetof(NceHandover, status) == 128);
static_assert(offsetof(NceHandover, thread_id) == 192);
static_assert(sizeof(NceHandover) == 256);
static_assert(offsetof(NceControl, cores) % 64 == 0);
static_assert(sizeof(NceWatch) == 128);

template <typename T>
T Load(const T& value) {
    return __atomic_load_n(&value, __ATOMIC_SEQ_CST);
}

template <typename T>
void StoreSeq(T& target, T value) {
    __atomic_store_n(&target, value, __ATOMIC_SEQ_CST);
}

} // Anonymous namespace

std::unique_ptr<Host> Host::Start(const Options& options, std::string& error) {
    if (options.num_cores == 0 || options.num_cores > NCE_MAX_CORES) {
        error = "unsupported number of cores";
        return nullptr;
    }
    if (access(options.runner_path.c_str(), X_OK) != 0) {
        error = "no runner at " + options.runner_path + " (" + std::strerror(errno) + ")";
        return nullptr;
    }
    const int control_fd = static_cast<int>(syscall(SYS_memfd_create, "azahar-nce", 0));
    if (control_fd < 0) {
        error = std::string("no shared memory: ") + std::strerror(errno);
        return nullptr;
    }
    if (ftruncate(control_fd, NCE_CONTROL_SIZE) != 0) {
        error = std::string("no shared memory: ") + std::strerror(errno);
        close(control_fd);
        return nullptr;
    }
    void* const memory =
        mmap(nullptr, NCE_CONTROL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, control_fd, 0);
    if (memory == MAP_FAILED) {
        error = std::string("no shared memory: ") + std::strerror(errno);
        close(control_fd);
        return nullptr;
    }
    std::unique_ptr<Host> host{new Host()};
    host->control = static_cast<NceControl*>(memory);
    NceControl& control = *host->control;
    std::memset(&control, 0, sizeof(control));
    control.magic = NCE_MAGIC;
    control.version = NCE_VERSION;
    control.runner_state = NCE_RUNNER_STARTING;
    control.num_cores = options.num_cores;
    control.backing_size = static_cast<std::uint32_t>(options.backing_size);
    control.cpu_mask = options.cpu_mask;
    control.thread_nice = options.thread_nice;
    control.watch.guard_offset = static_cast<std::uint32_t>(options.guard_offset);
    control.watch.guard_pages = static_cast<std::uint32_t>(options.guard_pages);
    control.watch.edge_offset = static_cast<std::uint32_t>(options.edge_offset);
    control.watch.fcram_page = static_cast<std::uint32_t>(options.fcram_offset / NCE_PAGE_SIZE);
    control.watch.fcram_pages = static_cast<std::uint32_t>(options.fcram_size / NCE_PAGE_SIZE);
    control.watch.vram_page = static_cast<std::uint32_t>(options.vram_offset / NCE_PAGE_SIZE);
    control.watch.vram_pages = static_cast<std::uint32_t>(options.vram_size / NCE_PAGE_SIZE);
    control.watch.linear_address = options.linear_address;
    control.watch.linear_pages = options.linear_size / NCE_PAGE_SIZE;
    control.watch.new_linear_address = options.new_linear_address;
    control.watch.new_linear_pages = options.new_linear_size / NCE_PAGE_SIZE;
    control.watch.vram_address = options.vram_address;
    host->spin_ns = std::uint64_t{options.spin_us} * 1000;

    // Out of the way of the numbers the runner is to find them at, and closed here on exec
    const int control_high = fcntl(control_fd, F_DUPFD_CLOEXEC, 100);
    const int backing_high = fcntl(options.backing_fd, F_DUPFD_CLOEXEC, 100);
    close(control_fd);
    if (control_high < 0 || backing_high < 0) {
        error = std::string("no descriptors: ") + std::strerror(errno);
        if (control_high >= 0) {
            close(control_high);
        }
        if (backing_high >= 0) {
            close(backing_high);
        }
        return nullptr;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, control_high, NCE_FD_CONTROL);
    posix_spawn_file_actions_adddup2(&actions, backing_high, NCE_FD_BACKING);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    // The emulator's handlers do not come along; the signals that cannot be caught, and those
    // the C library keeps for itself, cannot be set back and would make the start fail
    sigset_t none, caught;
    sigemptyset(&none);
    sigemptyset(&caught);
    for (int sig = 1; sig < 32; sig++) {
        if (sig != SIGKILL && sig != SIGSTOP) {
            sigaddset(&caught, sig);
        }
    }
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setsigdefault(&attributes, &caught);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    char name[] = "azahar-nce";
    char* argv[] = {name, nullptr};
    char* envp[] = {nullptr};
    pid_t pid = -1;
    const int spawned = posix_spawn(&pid, options.runner_path.c_str(), &actions, &attributes,
                                    argv, envp);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    close(control_high);
    close(backing_high);
    if (spawned != 0) {
        error = std::string("the runner did not start: ") + std::strerror(spawned);
        return nullptr;
    }
    host->pid = pid;

    // Until it says it is ready, gives up, or ends
    const std::uint64_t until = NowNs() + 3'000'000'000ull;
    while (Load(control.runner_state) == NCE_RUNNER_STARTING) {
        if (!host->Alive() || NowNs() > until) {
            break;
        }
        FutexWait(&control.runner_state, NCE_RUNNER_STARTING, 20'000'000);
    }
    if (Load(control.runner_state) != NCE_RUNNER_READY) {
        error = "the runner did not get ready";
        const std::string message = host->Message();
        if (!message.empty()) {
            error += ": " + message;
        } else if (host->dead) {
            const int st = host->exit_status;
            if (WIFSIGNALED(st)) {
                error += " (killed by signal " + std::to_string(WTERMSIG(st)) + ")";
            } else if (WIFEXITED(st)) {
                error += " (it ended with " + std::to_string(WEXITSTATUS(st)) + ")";
            } else {
                error += " (it ended)";
            }
        }
        return nullptr;
    }
#if defined(__aarch64__)
    const double frequency = static_cast<double>(control.counter_frequency);
#else
    const double frequency = 1e9;
#endif
    if (frequency <= 0.0) {
        error = "the host's timer has no frequency";
        return nullptr;
    }
    host->timer_ns_per_count = 1e9 / frequency;
    // (twice: the first brings the lines and the code in)
    host->Calibrate();
    host->first_calibration = true;
    host->Calibrate();
    // (The runner reads them at each wait; until now it slept at once. A rest's wait for an
    // event ends after 100 us at the latest, with the kernel's next one.)
    control.watch_us = options.watch_us;
    StoreSeq(control.rest_rounds, options.rest_rounds);
    return host;
}

std::uint64_t Host::TimerNow() {
    return Counter();
}

bool Host::RunnerAsleep() const {
    return Load(control->hand.runner_waiting) != 0;
}

double Host::RunnerSpeed() const {
    // Steps a tick of the generic timer, times 256, of a loop of one cycle a step
    return static_cast<double>(__atomic_load_n(&control->hand.speed_q8, __ATOMIC_RELAXED)) /
           256.0 * static_cast<double>(control->counter_frequency) / 1e9;
}

void Host::NoteThreadHandle(std::uint64_t owner, std::uint32_t handle, std::uint32_t id) {
    // (Only between runs: the runner reads them while a program runs)
    if (owner != handles_owner) {
        std::memset(control->thread_handles, 0, sizeof(control->thread_handles));
        handles_owner = owner;
        handles_next = 0;
    }
    if (handle == 0 || id == 0) {
        return;
    }
    for (auto& entry : control->thread_handles) {
        if (entry[0] == handle) {
            entry[1] = id;
            return;
        }
    }
    auto& entry = control->thread_handles[handles_next++ % NCE_THREAD_HANDLES];
    entry[0] = handle;
    entry[1] = id;
}

Host::~Host() {
    if (control == nullptr) {
        return;
    }
    {
        std::scoped_lock lock{process_mutex};
        StopRunnerLocked();
    }
    munmap(control, NCE_CONTROL_SIZE);
}

bool Host::ReapLocked(bool wait) {
    if (pid <= 0) {
        return true;
    }
    int status = 0;
    pid_t result;
    do {
        result = waitpid(pid, &status, wait ? 0 : WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result == 0) {
        return false;
    }
    if (result < 0 && errno != ECHILD) {
        // Do not signal an unverified PID or treat the guest registers as final.
        dead.store(true, std::memory_order_release);
        return true;
    }
    exit_status = status;
    pid = -1;
    dead.store(true, std::memory_order_release);
    return true;
}

void Host::StopRunnerLocked() {
    if (pid <= 0) {
        return;
    }
    // Check child ownership after opening the stable handle. Older kernels rely on
    // this host being the sole reaper and holding process_mutex through waitpid.
#if defined(CITRA_LINUX_NCE) && defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
    const int fd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (fd >= 0) {
        if (ReapLocked(false)) {
            close(fd);
            return;
        }
        const long sent = syscall(SYS_pidfd_send_signal, fd, SIGKILL, nullptr, 0);
        close(fd);
        if (sent == 0) {
            ReapLocked(true);
            return;
        }
    }
#endif
    if (!ReapLocked(false)) {
        kill(pid, SIGKILL);
        ReapLocked(true);
    }
}

void Host::EndRunnerForTest() {
    std::scoped_lock lock{process_mutex};
    if (pid > 0) {
        kill(pid, SIGKILL);
    }
}

std::string Host::Message() const {
    const char* const text = control->message;
    return std::string(text, strnlen(text, sizeof(control->message)));
}

bool Host::ContinueWaiting() {
#ifdef CITRA_LINUX_NCE
    // Only reached after the existing no-progress wait. The GUI never dereferences
    // a session or signals a PID, and a slow runner may run indefinitely otherwise.
    if (StopRequested()) {
        std::scoped_lock lock{process_mutex};
        StopRunnerLocked();
        return false;
    }
#endif
    return Alive();
}

bool Host::Alive() {
    std::scoped_lock lock{process_mutex};
    if (dead || Load(control->runner_state) == NCE_RUNNER_FAILED) {
        // Even a runner reporting failure may still have a thread in guest code.
        StopRunnerLocked();
        return false;
    }
    return !ReapLocked(false);
}

#ifdef CITRA_LINUX_NCE
bool Host::GuestStateLost(std::uint32_t command) {
    std::scoped_lock lock{process_mutex};
    // Only trust these counters after the child can no longer enter or publish a stop.
    if (pid > 0) {
        return true;
    }
    std::uint32_t resumes = 0;
    for (std::uint32_t index = 0; index < control->num_cores; ++index) {
        resumes += Load(control->cores[index].resumes);
    }
    // The runner increments one core's counter just before entering the guest for a command.
    // If only the previous commands got that far, the current command left the guest intact.
    return resumes != command - 1u;
}
#endif

void Host::Queue(const NceOp& op) {
    std::scoped_lock lock{ops_mutex};
    if (dead) {
        return;
    }
    pending.push_back(op);
    has_pending.store(true, std::memory_order_release);
    // The program may be running: it sees the change now, as the emulator's own code would
    if (running_core.load(std::memory_order_acquire) != NO_CORE ||
        pending.size() >= NCE_MAX_OPS) {
        FlushLocked();
    }
}

void Host::Map(std::uint32_t address, std::uint64_t backing_offset, std::uint32_t length,
               bool writable) {
    count_maps.fetch_add(1, std::memory_order_relaxed);
    count_pages.fetch_add(length / NCE_PAGE_SIZE, std::memory_order_relaxed);
    Queue(NceOp{NCE_OP_MAP, address, length, static_cast<std::uint32_t>(backing_offset),
                writable ? NCE_OP_FLAG_WRITABLE : 0u});
}

void Host::Unmap(std::uint32_t address, std::uint32_t length) {
    count_unmaps.fetch_add(1, std::memory_order_relaxed);
    count_pages.fetch_add(length / NCE_PAGE_SIZE, std::memory_order_relaxed);
    Queue(NceOp{NCE_OP_UNMAP, address, length, 0, 0});
}

Host::Usage Host::GetUsage() const {
    Usage usage;
    usage.faults = control->hand.usage_faults;
    usage.user_ms = control->hand.usage_user_ms;
    usage.kernel_ms = control->hand.usage_kernel_ms;
    usage.switches = control->hand.usage_switches;
    usage.rests = control->hand.rests_done;
    usage.sleeps = control->hand.sleeps_done;
    usage.store_sites = control->watch.sites;
    usage.store_sites_dropped = control->watch.sites_dropped;
    usage.stores_plain = control->watch.plain;
    usage.stores_beside = control->watch.stores_beside;
    usage.loads_beside = control->watch.loads_beside;
    usage.stores_handed = control->watch.handed;
    usage.maps = count_maps.load(std::memory_order_relaxed);
    usage.unmaps = count_unmaps.load(std::memory_order_relaxed);
    usage.pages = count_pages.load(std::memory_order_relaxed);
    usage.flushes = count_flushes.load(std::memory_order_relaxed);
    usage.flush_time = count_flush_time.load(std::memory_order_relaxed);
    return usage;
}

void Host::Invalidate(std::uint32_t address, std::uint32_t length) {
    Queue(NceOp{NCE_OP_INVALIDATE, address, length, 0, 0});
}

void Host::Replace(std::uint32_t address, std::uint32_t was, std::uint32_t word) {
    Queue(NceOp{NCE_OP_REPLACE, address, was, word, 0});
}

void Host::CatchFpscrWrite(std::uint32_t address, std::uint32_t was) {
    Queue(NceOp{NCE_OP_REPLACE, address, was, 0, NCE_OP_FLAG_FPSCR_WRITE});
}

void Host::Reset() {
    std::scoped_lock lock{ops_mutex};
    if (dead) {
        return;
    }
    pending.clear();
    pending.push_back(NceOp{NCE_OP_RESET, 0, 0, 0, 0});
    has_pending.store(true, std::memory_order_release);
    if (running_core.load(std::memory_order_acquire) != NO_CORE) {
        FlushLocked();
    }
}

bool Host::Flush() {
    // (Before every run: nothing kept is the usual case, and needs no lock to see)
    if (!has_pending.load(std::memory_order_acquire)) {
        return !dead;
    }
    std::scoped_lock lock{ops_mutex};
    return FlushLocked();
}

bool Host::FlushLocked() {
    if (pending.empty()) {
        return !dead;
    }
    const auto finish = [this](bool ok) {
        pending.clear();
        has_pending.store(false, std::memory_order_release);
        return ok;
    };
    if (!Alive()) {
        return finish(false);
    }
    const std::uint32_t failed_before = control->ops_failed;
    const std::uint64_t flush_start = Counter();
    count_flushes.fetch_add(1, std::memory_order_relaxed);
    // (the wait below uses the system's clock: a flush is rare and takes far longer than that)
    std::size_t done = 0;
    while (done < pending.size()) {
        const std::size_t count = std::min<std::size_t>(NCE_MAX_OPS, pending.size() - done);
        std::memcpy(control->ops, pending.data() + done, count * sizeof(NceOp));
        control->ops_count = static_cast<std::uint32_t>(count);
        const std::uint32_t request = control->ops_request + 1;
        StoreSeq(control->ops_request, request);
        FutexWake(&control->ops_request);
        const std::uint64_t spin_until = NowNs() + spin_ns;
        while (Load(control->ops_done) != request) {
            if (NowNs() < spin_until) {
                RestWhile(&control->ops_done, request - 1);
                continue;
            }
            FutexWait(&control->ops_done, request - 1, 20'000'000);
            if (Load(control->ops_done) != request && !ContinueWaiting()) {
                return finish(false);
            }
        }
#ifdef CITRA_LINUX_NCE
        if (control->ops_failed != failed_before) {
            // Queue and Reset can flush without a caller to handle a failure. Retire the
            // whole mirror before releasing the batch, even for an older runner that
            // acknowledges a failed request and continues serving commands.
            std::scoped_lock lock{process_mutex};
            StopRunnerLocked();
            return finish(false);
        }
#endif
        done += count;
    }
    count_flush_time.fetch_add(Counter() - flush_start, std::memory_order_relaxed);
    return finish(control->ops_failed == failed_before);
}

void Host::SendPreempt(std::uint32_t command) {
    std::scoped_lock lock{process_mutex};
    if (pid <= 0 || dead) {
        return;
    }
    NceHandover& hand = control->hand;
    StoreSeq(hand.preempt_command, command);
    syscall(SYS_tgkill, pid, static_cast<pid_t>(hand.thread_id), SIGUSR2);
}

void Host::Nap(std::uint32_t us) {
    // Awake again this long before this thread is, to be at rest when the next command comes;
    // and not worth it for less than that again
    constexpr std::uint32_t AHEAD_US = 400;
    if (dead || us < 3 * AHEAD_US) {
        return;
    }
    control->nap_us = us - AHEAD_US;
    StoreSeq(control->nap_seq, control->nap_seq + 1);
    napping = true;
    SendEvent();
}

void Host::Preempt(std::uint32_t index) {
    if (running_core.load(std::memory_order_acquire) != index || dead) {
        return;
    }
    // (Should that core's run have just ended and another's begun, that one ends early: no harm)
    SendPreempt(Load(control->hand.command));
}

namespace {

/// The watch of a run: round after round, each looking whether the runner has set the status to
/// `command` and writing the clock on. Returns the rounds made in all (from `spins` on) when it
/// has, or when there are `until` of them. One function for every watch, never inlined: the
/// rounds are the clock, and the ones that are timed to learn their length (Host::Calibrate) are
/// to be the very same instructions.
[[gnu::noinline]] std::uint64_t Watch(NceHandover& hand, std::uint32_t command,
                                      std::uint64_t base, std::uint64_t spins,
                                      std::uint64_t until) {
    while (spins < until) {
        if (__atomic_load_n(&hand.status, __ATOMIC_ACQUIRE) == command) {
            break;
        }
        spins++;
        __atomic_store_n(&hand.clock, base + spins, __ATOMIC_RELAXED);
#if defined(__aarch64__)
        asm volatile("yield" ::: "memory");
#endif
    }
    return spins;
}

} // Anonymous namespace

Stop Host::Run(std::uint32_t index, std::uint64_t budget_ns, const Answers& answers) {
    Stop stop;
    if (dead) {
        stop.dead = true;
#ifdef CITRA_LINUX_NCE
        stop.guest_state_lost = lost_guest_state;
#endif
        return stop;
    }
    NceHandover& hand = control->hand;
    const NceCore& core = control->cores[index];
    const std::uint32_t command = hand.command + 1;
    if (napping) [[unlikely]] {
        // (a nap not begun by now is not to begin: this thread is back)
        napping = false;
        control->nap_us = 0;
    }
    if (++runs_since_calibration >= CALIBRATE_EVERY) [[unlikely]] {
        Calibrate();
    }
    // (All of this is on the line the command is on: one line goes to the runner for a run)
    hand.current_thread_id = answers.current_thread_id;
    hand.thread_handles_usable = answers.thread_handles_usable ? 1u : 0u;
    hand.tick_base = answers.tick_base;
    hand.ticks_per_count_q16 = static_cast<std::uint32_t>(answers.ticks_per_count * 65536.0);
    hand.ticks_per_cycle_q16 = static_cast<std::uint32_t>(answers.ticks_per_cycle * 65536.0);
    hand.stop_overhead_counts = answers.stop_overhead_counts;
    // The watch rounds are the clock both sides time a run by. Read the host timer
    // only once every 64 runs to calibrate them.
    const std::uint64_t base = clock;
    hand.command_at = base;
    __atomic_store_n(&hand.clock, base, __ATOMIC_RELAXED);
    hand.core = index;
    const bool timed = (++runs & 63u) == 0;
#ifdef CITRA_LINUX_NCE
    // Exclude automatic flushes only until the command is published. The mapping
    // thread must remain able to update the mirror while the guest runs.
    std::uint64_t timed_from;
    {
        std::scoped_lock lock{ops_mutex};
        if (dead || (!pending.empty() && !FlushLocked())) [[unlikely]] {
            stop.dead = true;
            return stop;
        }
        running_core.store(index, std::memory_order_release);
        timed_from = timed ? Counter() : 0;
        StoreSeq(hand.command, command);
    }
#else
    running_core.store(index, std::memory_order_seq_cst);
    if (has_pending.load(std::memory_order_seq_cst)) [[unlikely]] {
        Flush();
    }
    const std::uint64_t timed_from = timed ? Counter() : 0;
    StoreSeq(hand.command, command);
#endif
    // The runner may be at rest, waiting for an event (wait_command in runner.c): one is sent
    SendEvent();
    if (Load(hand.runner_waiting)) {
        FutexWake(&hand.command);
    }
    const auto rounds = [this](std::uint64_t ns) {
        return static_cast<std::uint64_t>(static_cast<double>(ns) * counts_per_ns) + 1;
    };
    // When the run is told to end; and again every 30 us from then on while the stop does not
    // come, since the signal is lost where it meets the runner answering a call itself (runner.c,
    // on_signal). Whether the runner is still there is looked at every 20 ms of that.
    std::uint64_t next_signal = rounds(budget_ns);
    const std::uint64_t again = rounds(30'000);
    std::uint64_t next_alive = next_signal + rounds(20'000'000);
    std::uint64_t spins = 0;
    for (;;) {
        spins = Watch(hand, command, base, spins, next_signal);
        if (__atomic_load_n(&hand.status, __ATOMIC_ACQUIRE) == command) {
            break;
        }
        SendPreempt(command);
        next_signal = spins + again;
        if (spins >= next_alive) {
            next_alive = spins + rounds(20'000'000);
            if (!ContinueWaiting()) {
#ifdef CITRA_LINUX_NCE
                // The runner could have published its stop after Watch's last status read.
                stop.dead = Load(hand.status) != command;
                lost_guest_state = stop.dead && GuestStateLost(command);
                stop.guest_state_lost = lost_guest_state;
#else
                stop.dead = true;
#endif
                break;
            }
        }
    }
    if (timed && spins >= CALIBRATION_ROUNDS) {
        KeepRoundTime(Counter() - timed_from, spins, 0.25);
    }
    clock = base + spins;
    running_core.store(NO_CORE, std::memory_order_release);
    stop.elapsed_counts = spins;
    if (!stop.dead) {
        // (on the line the status came on)
        stop.reason = hand.stop_reason;
        stop.arg = hand.stop_arg;
        stop.arg2 = hand.stop_arg2;
        stop.via_stub = hand.stopped_in_stub != 0;
        stop.fpscr = hand.stop_fpscr;
        // The program's time: from the runner's read of the clock before it ran to now
        const std::uint64_t entered = hand.entered_at;
        stop.guest_counts = entered >= base && entered < clock ? clock - entered : 0;
        // (on a line the runner only writes when it answers a call itself)
        stop.answered_cycles = core.answered_cycles;
    }
    return stop;
}

void Host::KeepRoundTime(std::uint64_t timer_counts, std::uint64_t rounds_made, double weight) {
    // (what a read of the timer took itself is not the rounds' time)
    if (rounds_made == 0 || timer_counts <= timer_read_counts) {
        return;
    }
    const double ns = static_cast<double>(timer_counts - timer_read_counts) * timer_ns_per_count /
                      static_cast<double>(rounds_made);
    if (ns < 0.2 || ns > 200.0) {
        return;
    }
    // Moved part of the way: the processor's clock changes, and a measure something fell into
    // (an interrupt, a line taken by the other processor) says too much
    ns_per_count = first_calibration ? ns : ns_per_count * (1.0 - weight) + ns * weight;
    counts_per_ns = 1.0 / ns_per_count;
    first_calibration = false;
    runs_since_calibration = 0;
}

void Host::Calibrate() {
    // The watch with nothing to see (no command is out), between two reads of the timer: the
    // clock moves on by its rounds, which no run minds. The read before them says what a read
    // costs now.
    NceHandover& hand = control->hand;
    const std::uint32_t never = hand.status + 1;
    const std::uint64_t t0 = Counter();
    const std::uint64_t t1 = Counter();
    const std::uint64_t spins = Watch(hand, never, clock, 0, CALIBRATION_ROUNDS);
    const std::uint64_t t2 = Counter();
    clock += spins;
    timer_read_counts = t1 - t0;
    runs_since_calibration = 0;
    KeepRoundTime(t2 - t1, spins, 0.5);
}

} // namespace Core::NCE
