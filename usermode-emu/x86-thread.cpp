#include "x86-thread.h"
#include "x86-helpers.h"
#include "x86-syscall.h"
#include <cerrno>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <future>
#include <linux/futex.h>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <type_traits>
#include <unistd.h>
#include <vector>

namespace {

// Guards `threads` and the hand-over of the exclusive section.
std::mutex threads_mutex;
std::condition_variable exclusive_cv;
std::vector<GuestThread *> threads;
std::atomic<int> live_threads{0};
// Set while a thread holds, or is waiting for the others to leave the
// model for, the exclusive section.
std::atomic<bool> exclusive_pending{false};

thread_local GuestThread *self = nullptr;

// The model runs deep Sail call chains; give guest threads the stack size
// of a main thread.
constexpr size_t kHostStackSize = 64 << 20;

void step_begin(GuestThread *t) {
  for (;;) {
    t->running.store(true, std::memory_order_seq_cst);
    if (!exclusive_pending.load(std::memory_order_seq_cst))
      return;
    t->running.store(false, std::memory_order_seq_cst);
    std::unique_lock<std::mutex> lock(threads_mutex);
    exclusive_cv.wait(lock, [] { return !exclusive_pending.load(); });
  }
}

void end_exclusive(GuestThread *t) {
  std::lock_guard<std::mutex> lock(threads_mutex);
  t->exclusive = false;
  exclusive_pending.store(false, std::memory_order_seq_cst);
  exclusive_cv.notify_all();
}

} // namespace

void guest_threads_init(x86::Model &model) {
  auto *t = new GuestThread;
  t->model = &model;
  t->tid = gettid();
  std::lock_guard<std::mutex> lock(threads_mutex);
  threads.push_back(t);
  live_threads.store(1);
  self = t;
}

int guest_thread_count() { return live_threads.load(); }

void guest_step(x86::Model &model) {
  GuestThread *t = self;
  // A single thread cannot race with anything, and only it could create
  // another thread, which it does outside zstep().
  if (t == nullptr || live_threads.load(std::memory_order_relaxed) <= 1) {
    model.zstep(UNIT);
    return;
  }
  step_begin(t);
  model.zstep(UNIT);
  t->running.store(false, std::memory_order_release);
  if (t->exclusive)
    end_exclusive(t);
}

void guest_locked_access() {
  GuestThread *t = self;
  if (t == nullptr || t->exclusive || live_threads.load() <= 1)
    return;
  // Leave the model while waiting, so that another thread can take the
  // exclusive section first; this thread has not touched memory for the
  // locked instruction yet.
  t->running.store(false, std::memory_order_seq_cst);
  std::unique_lock<std::mutex> lock(threads_mutex);
  exclusive_cv.wait(lock, [] { return !exclusive_pending.load(); });
  exclusive_pending.store(true, std::memory_order_seq_cst);
  t->exclusive = true;
  // Holding the mutex keeps the thread list fixed; a thread that is not
  // running now sees exclusive_pending before it next enters the model.
  for (GuestThread *o : threads) {
    if (o == t)
      continue;
    while (o->running.load(std::memory_order_seq_cst))
      sched_yield();
  }
  t->running.store(true, std::memory_order_relaxed);
}

// =========================================================================
// Thread creation and exit
// =========================================================================

namespace {

struct ThreadStart {
  GuestThread *thread;
  const x86::Model *parent;
  u64 flags, stack, ptid, ctid, tls;
  std::promise<pid_t> tid;
};

void *thread_main(void *arg) {
  auto *start = static_cast<ThreadStart *>(arg);
  GuestThread *t = start->thread;
  self = t;
  t->tid = gettid();

  // The model's scratch state is per host thread, so initialise the model
  // here.  The parent is blocked in clone() until the tid is published.
  x86::Model &model = *t->model;
  model.model_init();
  model.zinitializze_registers(UNIT);
  clone_cpu_state(model, *start->parent);
  model.zGPR.data[0] = 0;  // clone() returns 0 in the child
  if (start->stack != 0)
    model.zGPR.data[4] = start->stack;
  if (start->flags & CLONE_SETTLS)
    model.zSegCache.data[x86::SEG_FS].zseg_base = start->tls;
  if (start->flags & CLONE_CHILD_SETTID)
    __atomic_store_n(reinterpret_cast<u32 *>(start->ctid), (u32)t->tid, __ATOMIC_SEQ_CST);
  if (start->flags & CLONE_PARENT_SETTID)
    __atomic_store_n(reinterpret_cast<u32 *>(start->ptid), (u32)t->tid, __ATOMIC_SEQ_CST);
  start->tid.set_value(t->tid);
  // `start` belongs to the parent from here on.

  int code = guest_run(model, false);
  if (live_threads.load() == 0)
    _exit(code);
  return nullptr;
}

} // namespace

i64 guest_clone_thread(x86::Model &parent, u64 flags, u64 stack, u64 ptid,
                       u64 ctid, u64 tls) {
  constexpr u64 required = CLONE_VM | CLONE_THREAD | CLONE_SIGHAND;
  if ((flags & required) != required)
    return -EINVAL;

  auto *t = new GuestThread;
  t->model = new x86::Model;
  if (flags & CLONE_CHILD_CLEARTID)
    t->clear_child_tid = ctid;

  ThreadStart start{t, &parent, flags, stack, ptid, ctid, tls, {}};
  std::future<pid_t> tid = start.tid.get_future();
  {
    std::lock_guard<std::mutex> lock(threads_mutex);
    threads.push_back(t);
    live_threads.fetch_add(1);
  }

  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, kHostStackSize);
  pthread_t host;
  int err = pthread_create(&host, &attr, thread_main, &start);
  pthread_attr_destroy(&attr);
  if (err != 0) {
    std::lock_guard<std::mutex> lock(threads_mutex);
    threads.pop_back();
    live_threads.fetch_sub(1);
    delete t->model;
    delete t;
    return -err;
  }
  return tid.get();
}

void guest_thread_exit(x86::Model &model, int code) {
  GuestThread *t = self;
  model.should_exit = true;
  model.exit_code = code;
  if (t == nullptr)
    return;
  if (t->clear_child_tid != 0) {
    __atomic_store_n(reinterpret_cast<u32 *>(t->clear_child_tid), 0u, __ATOMIC_SEQ_CST);
    syscall(SYS_futex, t->clear_child_tid, FUTEX_WAKE, 1, nullptr, nullptr, 0);
  }
  std::lock_guard<std::mutex> lock(threads_mutex);
  for (size_t i = 0; i < threads.size(); i++) {
    if (threads[i] == t) {
      threads.erase(threads.begin() + i);
      break;
    }
  }
  live_threads.fetch_sub(1);
}

// =========================================================================
// Run loop
// =========================================================================

int guest_run(x86::Model &model, bool debug) {
  u64 insn_count = 0;
  while (!model.should_exit) {
    if (debug) {
      fprintf(stderr, "[%lu] RIP=0x%lx RAX=0x%lx RCX=0x%lx RDX=0x%lx RSP=0x%lx\n",
              insn_count, model.zRIP,
              model.zGPR.data[0], model.zGPR.data[1],
              model.zGPR.data[2], model.zGPR.data[4]);
    }

    guest_step(model);

    if (model.zfault_pending) {
      i64 vec = model.zfault_vector;
      u32 err = model.zfault_error_code;
      fprintf(stderr, "sail-x86: fault #%ld (error code 0x%x) at RIP=0x%lx after %lu instructions\n",
              vec, err, model.zRIP, insn_count);
      if (debug) {
        fprintf(stderr, "  bytes:");
        u8 insn_bytes[16];
        memcpy(insn_bytes, (void *)model.zRIP, 16);
        for (int i = 0; i < 16; i++)
          fprintf(stderr, " %02x", insn_bytes[i]);
        fprintf(stderr, "\n");
      }
      // A fault kills the whole process.
      if (live_threads.load() > 1)
        _exit(128 + (int)vec);
      return 128 + (int)vec;
    } else if (model.zsystem_state == x86::zSysSyscall) {
      if (debug) {
        u64 nr = model.zGPR.data[0];
        fprintf(stderr, "[%lu] SYSCALL nr=%lu arg1=0x%lx arg2=0x%lx arg3=0x%lx\n",
                insn_count, nr, model.zGPR.data[7], model.zGPR.data[6], model.zGPR.data[2]);
      }
      emulate_syscall(model);
      model.zsystem_state = x86::zSysRunning;
    }
    insn_count++;
  }
  if (debug) {
    fprintf(stderr, "sail-x86: thread %d exited with code %d after %lu instructions\n",
            self ? self->tid : 0, model.exit_code, insn_count);
  }
  return model.exit_code;
}

// =========================================================================
// CPU state cloning
// =========================================================================

namespace {

// Copy one register value; vectors and bitvectors own heap storage, which
// the destination keeps.
template <typename V>
concept SailVector = requires(V v) { v.len; v.data; };

void copy_reg(lbits &dst, const lbits &src) { COPY(lbits)(&dst, src); }

void copy_reg(x86::zoptionzIbzK &dst, const x86::zoptionzIbzK &src) {
  if (dst.kind == x86::Kind_zSomezIbzK)
    KILL(lbits)(&dst.variants.zSomezIbzK);
  dst.kind = src.kind;
  if (src.kind == x86::Kind_zSomezIbzK) {
    CREATE(lbits)(&dst.variants.zSomezIbzK);
    COPY(lbits)(&dst.variants.zSomezIbzK, src.variants.zSomezIbzK);
  }
}

template <typename T>
  requires(!SailVector<T>)
void copy_reg(T &dst, const T &src) {
  static_assert(std::is_trivially_copyable_v<T>);
  dst = src;
}

// Sail vectors: { size_t len; T *data; }.
template <SailVector V>
void copy_reg(V &dst, const V &src) {
  if (dst.len != src.len) {
    fprintf(stderr, "clone_cpu_state: register vector length mismatch\n");
    abort();
  }
  for (size_t i = 0; i < src.len; i++)
    copy_reg(dst.data[i], src.data[i]);
}

} // namespace

void clone_cpu_state(x86::Model &child, const x86::Model &parent) {
  // sail_x86_registers.inc lists every register of the model.
#define X86_REGISTER(name) copy_reg(child.name, parent.name);
#include "sail_x86_registers.inc"
#undef X86_REGISTER
  child.mxcsr_state = parent.mxcsr_state;
  // The parent is in the middle of its clone() system call.
  child.zsystem_state = x86::zSysRunning;
}
