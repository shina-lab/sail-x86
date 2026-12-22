// Guest threads and x86-TSO on the user-mode emulator.
//
//   concurrency-test threads    pthreads, joins, TLS, mutexes, condvars
//   concurrency-test atomics    LOCKed read-modify-writes from many threads
//   concurrency-test litmus     memory-ordering litmus tests
//
// Each litmus test runs many instances on fresh locations; the threads
// meet at a spinning barrier before every instance so that their accesses
// overlap.  An outcome x86-TSO forbids must never appear.  Outcomes TSO
// allows are counted and reported, but not required, as whether they show
// up depends on host timing.

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                                 \
  do {                                                                   \
    if (!(cond)) {                                                       \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
      printf(__VA_ARGS__);                                               \
      printf("\n");                                                      \
      failures++;                                                        \
    }                                                                    \
  } while (0)

// =========================================================================
// Basic threads
// =========================================================================

static __thread long tls_value = 7;

static void *tls_thread(void *arg) {
  long id = (long)arg;
  if (tls_value != 7)
    return (void *)-1;
  tls_value = id * 100;
  for (volatile int i = 0; i < 1000; i++)
    ;
  return (void *)(tls_value + 1);
}

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long mutex_counter;
static int turn;

static void *mutex_thread(void *arg) {
  for (int i = 0; i < 200; i++) {
    pthread_mutex_lock(&mutex);
    long v = mutex_counter;
    for (volatile int j = 0; j < 10; j++)
      ;
    mutex_counter = v + 1;
    pthread_mutex_unlock(&mutex);
  }
  return arg;
}

// Two threads take turns through a condition variable.
static void *pingpong_thread(void *arg) {
  int me = (int)(long)arg;
  for (int i = 0; i < 50; i++) {
    pthread_mutex_lock(&mutex);
    while (turn != me)
      pthread_cond_wait(&cond, &mutex);
    turn = 1 - me;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&mutex);
  }
  return NULL;
}

static void test_threads(void) {
  enum { N = 4 };
  pthread_t t[N];
  for (long i = 0; i < N; i++)
    CHECK(pthread_create(&t[i], NULL, tls_thread, (void *)(i + 1)) == 0, "create");
  for (long i = 0; i < N; i++) {
    void *ret;
    CHECK(pthread_join(t[i], &ret) == 0, "join");
    CHECK((long)ret == (i + 1) * 100 + 1, "thread %ld returned %ld", i, (long)ret);
  }
  CHECK(tls_value == 7, "main thread TLS changed to %ld", tls_value);

  for (long i = 0; i < N; i++)
    pthread_create(&t[i], NULL, mutex_thread, NULL);
  for (int i = 0; i < N; i++)
    pthread_join(t[i], NULL);
  CHECK(mutex_counter == N * 200, "mutex counter %ld", mutex_counter);

  pthread_create(&t[0], NULL, pingpong_thread, (void *)0L);
  pthread_create(&t[1], NULL, pingpong_thread, (void *)1L);
  pthread_join(t[0], NULL);
  pthread_join(t[1], NULL);
  CHECK(turn == 0, "ping-pong ended on turn %d", turn);
}

// =========================================================================
// Atomic read-modify-writes
// =========================================================================

enum { ATOMIC_THREADS = 4, ATOMIC_ITERS = 2000 };

static uint64_t inc_counter, xadd_counter, cas_counter, xchg_lock, plain_counter;
static uint8_t btsc_bits[ATOMIC_THREADS * ATOMIC_ITERS / 8];
// A counter straddling a cache line; a locked access to it is a split lock.
static struct {
  char pad[60];
  uint64_t value;
} __attribute__((packed, aligned(64))) split;

static void *atomic_thread(void *arg) {
  long id = (long)arg;
  for (int i = 0; i < ATOMIC_ITERS; i++) {
    asm volatile("lock incq %0" : "+m"(inc_counter) :: "memory");

    uint64_t one = 1;
    asm volatile("lock xaddq %0, %1" : "+r"(one), "+m"(xadd_counter) :: "memory");

    uint64_t old = __atomic_load_n(&cas_counter, __ATOMIC_RELAXED);
    for (;;) {
      uint64_t expected = old;
      uint8_t ok;
      asm volatile("lock cmpxchgq %3, %1; sete %2"
                   : "+a"(expected), "+m"(cas_counter), "=q"(ok)
                   : "r"(old + 1) : "memory", "cc");
      if (ok)
        break;
      old = expected;
    }

    // A spinlock: XCHG with memory is locked without a LOCK prefix, and
    // a plain store releases it.
    for (;;) {
      uint64_t v = 1;
      asm volatile("xchgq %0, %1" : "+r"(v), "+m"(xchg_lock) :: "memory");
      if (v == 0)
        break;
      asm volatile("pause");
    }
    uint64_t c;
    asm volatile("movq %1, %0" : "=r"(c) : "m"(plain_counter) : "memory");
    asm volatile("movq %1, %0" : "=m"(plain_counter) : "r"(c + 1) : "memory");
    asm volatile("movq $0, %0" : "=m"(xchg_lock) :: "memory");

    long bit = id * ATOMIC_ITERS + i;
    asm volatile("lock btsq %1, %0" : "+m"(*(uint64_t (*)[ATOMIC_THREADS * ATOMIC_ITERS / 64])btsc_bits)
                 : "r"(bit) : "memory", "cc");

    asm volatile("lock addq $1, %0" : "+m"(split.value) :: "memory");
  }
  return NULL;
}

static void test_atomics(void) {
  pthread_t t[ATOMIC_THREADS];
  for (long i = 0; i < ATOMIC_THREADS; i++)
    pthread_create(&t[i], NULL, atomic_thread, (void *)i);
  for (int i = 0; i < ATOMIC_THREADS; i++)
    pthread_join(t[i], NULL);
  uint64_t want = ATOMIC_THREADS * ATOMIC_ITERS;
  CHECK(inc_counter == want, "lock inc: %lu", inc_counter);
  CHECK(xadd_counter == want, "lock xadd: %lu", xadd_counter);
  CHECK(cas_counter == want, "lock cmpxchg: %lu", cas_counter);
  CHECK(plain_counter == want, "xchg spinlock: %lu", plain_counter);
  CHECK(split.value == want, "split lock add: %lu", split.value);
  for (size_t i = 0; i < sizeof(btsc_bits); i++)
    CHECK(btsc_bits[i] == 0xff, "lock bts: byte %zu is %#x", i, btsc_bits[i]);
}

// =========================================================================
// Litmus tests
// =========================================================================

enum { LITMUS_ITERS = 3000 };

// Fresh, separately cached locations for each instance.
struct loc {
  uint64_t v;
  char pad[56];
};
static struct loc X[LITMUS_ITERS], Y[LITMUS_ITERS];
static uint64_t R[4][LITMUS_ITERS];

static uint64_t arrived;
static int nthreads;

// All threads of a test arrive here before instance i.
static void barrier(int i) {
  uint64_t one = 1;
  asm volatile("lock xaddq %0, %1" : "+r"(one), "+m"(arrived) :: "memory");
  uint64_t target = (uint64_t)nthreads * (i + 1);
  while (__atomic_load_n(&arrived, __ATOMIC_ACQUIRE) < target)
    asm volatile("pause");
}

static inline void store(uint64_t *p, uint64_t v) {
  asm volatile("movq %1, %0" : "=m"(*p) : "r"(v) : "memory");
}
static inline uint64_t load(const uint64_t *p) {
  uint64_t v;
  asm volatile("movq %1, %0" : "=r"(v) : "m"(*p) : "memory");
  return v;
}
static inline void mfence(void) { asm volatile("mfence" ::: "memory"); }
static inline void xchg_store(uint64_t *p, uint64_t v) {
  asm volatile("xchgq %0, %1" : "+r"(v), "+m"(*p) :: "memory");
}

typedef void (*litmus_fn)(int thread, int i);

static void sb(int t, int i) {
  if (t == 0) { store(&X[i].v, 1); R[0][i] = load(&Y[i].v); }
  else        { store(&Y[i].v, 1); R[1][i] = load(&X[i].v); }
}
static void sb_mfence(int t, int i) {
  if (t == 0) { store(&X[i].v, 1); mfence(); R[0][i] = load(&Y[i].v); }
  else        { store(&Y[i].v, 1); mfence(); R[1][i] = load(&X[i].v); }
}
static void sb_xchg(int t, int i) {
  if (t == 0) { xchg_store(&X[i].v, 1); R[0][i] = load(&Y[i].v); }
  else        { xchg_store(&Y[i].v, 1); R[1][i] = load(&X[i].v); }
}
static void mp(int t, int i) {
  if (t == 0) { store(&X[i].v, 1); store(&Y[i].v, 1); }
  else        { R[0][i] = load(&Y[i].v); R[1][i] = load(&X[i].v); }
}
static void lb(int t, int i) {
  if (t == 0) { R[0][i] = load(&X[i].v); store(&Y[i].v, 1); }
  else        { R[1][i] = load(&Y[i].v); store(&X[i].v, 1); }
}
static void w22(int t, int i) {
  if (t == 0) { store(&X[i].v, 1); store(&Y[i].v, 2); }
  else        { store(&Y[i].v, 1); store(&X[i].v, 2); }
}
static void iriw(int t, int i) {
  switch (t) {
  case 0: store(&X[i].v, 1); break;
  case 1: store(&Y[i].v, 1); break;
  case 2: R[0][i] = load(&X[i].v); R[1][i] = load(&Y[i].v); break;
  case 3: R[2][i] = load(&Y[i].v); R[3][i] = load(&X[i].v); break;
  }
}

static litmus_fn current_test;

static void *litmus_thread(void *arg) {
  int t = (int)(long)arg;
  for (int i = 0; i < LITMUS_ITERS; i++) {
    barrier(i);
    current_test(t, i);
  }
  return NULL;
}

static void run_litmus(litmus_fn fn, int threads) {
  memset(X, 0, sizeof(X));
  memset(Y, 0, sizeof(Y));
  memset(R, 0, sizeof(R));
  arrived = 0;
  nthreads = threads;
  current_test = fn;
  pthread_t t[4];
  for (long i = 1; i < threads; i++)
    pthread_create(&t[i], NULL, litmus_thread, (void *)i);
  litmus_thread((void *)0L);
  for (int i = 1; i < threads; i++)
    pthread_join(t[i], NULL);
}

// Counts the instances whose results satisfy `cond`, in terms of r0..r3
// and the final x and y.
#define COUNT(cond)                                                      \
  ({                                                                     \
    int n_ = 0;                                                          \
    for (int i = 0; i < LITMUS_ITERS; i++) {                             \
      uint64_t r0 = R[0][i], r1 = R[1][i], r2 = R[2][i], r3 = R[3][i];   \
      uint64_t x = X[i].v, y = Y[i].v;                                   \
      (void)r0; (void)r1; (void)r2; (void)r3; (void)x; (void)y;          \
      n_ += (cond) ? 1 : 0;                                              \
    }                                                                    \
    n_;                                                                  \
  })

static void litmus_forbidden(const char *name, litmus_fn fn, int threads,
                             int forbidden, int allowed_relaxed) {
  (void)fn;
  (void)threads;
  printf("%-10s forbidden %d, relaxed %d of %d\n", name, forbidden,
         allowed_relaxed, LITMUS_ITERS);
  CHECK(forbidden == 0, "%s: forbidden outcome seen %d times", name, forbidden);
}

static void test_litmus(void) {
  // SB: both loads may read 0, the store sitting in a store buffer.
  run_litmus(sb, 2);
  litmus_forbidden("SB", sb, 2, 0, COUNT(r0 == 0 && r1 == 0));

  run_litmus(sb_mfence, 2);
  litmus_forbidden("SB+mfence", sb_mfence, 2, COUNT(r0 == 0 && r1 == 0), 0);

  run_litmus(sb_xchg, 2);
  litmus_forbidden("SB+xchg", sb_xchg, 2, COUNT(r0 == 0 && r1 == 0), 0);

  // MP: seeing the flag means seeing the data.
  run_litmus(mp, 2);
  litmus_forbidden("MP", mp, 2, COUNT(r0 == 1 && r1 == 0), 0);

  // LB: a load is never satisfied by a later store of another thread
  // that itself depends on nothing.
  run_litmus(lb, 2);
  litmus_forbidden("LB", lb, 2, COUNT(r0 == 1 && r1 == 1), 0);

  // 2+2W: stores are not reordered, so both locations cannot end with
  // the first store of each thread.
  run_litmus(w22, 2);
  litmus_forbidden("2+2W", w22, 2, COUNT(x == 1 && y == 1), 0);

  // IRIW: all threads agree on the order of stores.
  run_litmus(iriw, 4);
  litmus_forbidden("IRIW", iriw, 4,
                   COUNT(r0 == 1 && r1 == 0 && r2 == 1 && r3 == 0), 0);
}

int main(int argc, char **argv) {
  const char *what = argc > 1 ? argv[1] : "all";
  int all = strcmp(what, "all") == 0;
  if (all || strcmp(what, "threads") == 0)
    test_threads();
  if (all || strcmp(what, "atomics") == 0)
    test_atomics();
  if (all || strcmp(what, "litmus") == 0)
    test_litmus();
  if (failures != 0) {
    printf("%d failures\n", failures);
    return 1;
  }
  printf("PASS\n");
  return 0;
}
