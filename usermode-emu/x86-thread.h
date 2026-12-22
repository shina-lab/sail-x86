#pragma once

// Guest threads of the user-mode emulator.
//
// Every guest thread runs on its own host thread with its own x86::Model,
// and all of them run concurrently.  Guest memory is host memory, and each
// memory event of the model is one host access of the same size and
// atomicity (x86-externals.cpp), so plain guest loads and stores get the
// host's x86-TSO ordering for free.  A locked instruction (LOCK prefix or
// XCHG with memory) must read and write its operand with no other access
// in between; a thread executing one first stops every other thread at an
// instruction boundary (an "exclusive section", as in QEMU's
// start_exclusive).  A thread that is outside the model, e.g. blocked in a
// system call, does not hold up an exclusive section.

#include "sail_x86_model.h"
#include <atomic>
#include <sys/types.h>

struct GuestThread {
  x86::Model *model = nullptr;
  pid_t tid = 0;
  // CLONE_CHILD_CLEARTID: zeroed and futex-woken when the thread exits.
  u64 clear_child_tid = 0;
  // Whether the thread is inside x86::Model::zstep().
  std::atomic<bool> running{false};
  // Whether the thread holds the exclusive section.
  bool exclusive = false;
};

// Register the initial thread; call once before running it.
void guest_threads_init(x86::Model &model);

// Execute one instruction of the calling guest thread.
void guest_step(x86::Model &model);

// Called by the model for each memory event of a locked instruction.
// Enters the exclusive section on the instruction's first such event; a
// no-op when the process has a single thread.
void guest_locked_access();

// clone() with CLONE_THREAD; returns the new thread's id or -errno.
i64 guest_clone_thread(x86::Model &parent, u64 flags, u64 stack, u64 ptid,
                       u64 ctid, u64 tls);

// The number of guest threads that have not exited.
int guest_thread_count();

// exit(): terminate the calling guest thread.  The last thread to exit
// terminates the process with its code; otherwise this returns and the
// caller's run loop must stop running the thread (model.should_exit).
void guest_thread_exit(x86::Model &model, int code);

// Run the calling thread's model until it exits or faults; returns the
// process exit code for a fault and otherwise the thread's exit code.
int guest_run(x86::Model &model, bool debug);

// Copy the architectural state of a CPU to another model.  Both models
// must have been initialised (model_init and initialize_registers).
void clone_cpu_state(x86::Model &child, const x86::Model &parent);
