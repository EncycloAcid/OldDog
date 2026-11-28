// SPDX-License-Identifier: Apache-2.0
// Real pthreads on bionic: every guest thread runs on its own host thread,
// so these only pass if guest atomics, futexes and per-thread state are right.
#include "bionic.h"  // translator/guest/bionic.h

// 1. Lock-free counter: __sync_fetch_and_add compiles to an LDREX/STREX loop.
static volatile int atomic_counter;
static void* atomic_worker(void* arg) {
  (void)arg;
  for (int i = 0; i < 20000; ++i) __sync_fetch_and_add(&atomic_counter, 1);
  return 0;
}

// 2. Mutex-protected counter (bionic's mutex = atomics + futex).
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int locked_counter;
static void* mutex_worker(void* arg) {
  (void)arg;
  for (int i = 0; i < 10000; ++i) {
    pthread_mutex_lock(&lock);
    ++locked_counter;
    pthread_mutex_unlock(&lock);
  }
  return 0;
}

// 3. Producer/consumer queue with condition variables.
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qcond = PTHREAD_COND_INITIALIZER;
static int queue[16], qhead, qtail, done;
static void* consumer(void* arg) {
  int* sum = arg;
  for (;;) {
    pthread_mutex_lock(&qlock);
    while (qhead == qtail && !done) pthread_cond_wait(&qcond, &qlock);
    if (qhead == qtail && done) {
      pthread_mutex_unlock(&qlock);
      return 0;
    }
    *sum += queue[qhead++ % 16];
    pthread_cond_broadcast(&qcond);
    pthread_mutex_unlock(&qlock);
  }
}

// 4/5. Return values and thread-specific data.
static pthread_key_t key;
static void* tls_worker(void* arg) {
  int id = (int)(long)arg;
  pthread_setspecific(key, (void*)(long)(id * 100));
  usleep(1000 * (4 - id));  // interleave
  return (void*)(long)((int)(long)pthread_getspecific(key) == id * 100 ? id * 2 : -1);
}

// 6/7. Thread ids and a signal sent to one particular thread.
static volatile int handler_tid, target_tid, target_ready, stop_target;
static void on_usr1(int sig) {
  (void)sig;
  handler_tid = gettid();
}
static void* target(void* arg) {
  (void)arg;
  target_tid = gettid();
  target_ready = 1;
  while (!stop_target) sched_yield();
  return 0;
}

static void* sleeper(void* arg) {
  (void)arg;
  for (;;) usleep(100000);
}

int main(int argc, char** argv, char** envp) {
  (void)argc;
  (void)argv;
  (void)envp;
  pthread_t t[8];
  for (int i = 0; i < 8; ++i) pthread_create(&t[i], 0, atomic_worker, 0);
  for (int i = 0; i < 8; ++i) pthread_join(t[i], 0);
  printf("atomic counter: %d (expect 160000)\n", atomic_counter);

  for (int i = 0; i < 4; ++i) pthread_create(&t[i], 0, mutex_worker, 0);
  for (int i = 0; i < 4; ++i) pthread_join(t[i], 0);
  printf("mutex counter: %d (expect 40000)\n", locked_counter);

  int sums[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) pthread_create(&t[i], 0, consumer, &sums[i]);
  for (int v = 0; v < 100; ++v) {
    pthread_mutex_lock(&qlock);
    while (qtail - qhead == 16) pthread_cond_wait(&qcond, &qlock);
    queue[qtail++ % 16] = v;
    pthread_cond_broadcast(&qcond);
    pthread_mutex_unlock(&qlock);
  }
  pthread_mutex_lock(&qlock);
  done = 1;
  pthread_cond_broadcast(&qcond);
  pthread_mutex_unlock(&qlock);
  for (int i = 0; i < 3; ++i) pthread_join(t[i], 0);
  printf("queue total: %d (expect 4950)\n", sums[0] + sums[1] + sums[2]);

  pthread_key_create(&key, 0);
  for (int i = 0; i < 4; ++i) pthread_create(&t[i], 0, tls_worker, (void*)(long)i);
  printf("join results:");
  for (int i = 0; i < 4; ++i) {
    void* r;
    pthread_join(t[i], &r);
    printf(" %d", (int)(long)r);
  }
  printf("\n");

  signal(SIGUSR1, on_usr1);
  pthread_t tt;
  pthread_create(&tt, 0, target, 0);
  while (!target_ready) sched_yield();
  pthread_kill(tt, SIGUSR1);
  while (!handler_tid) sched_yield();
  stop_target = 1;
  pthread_join(tt, 0);
  printf("signal ran on the target thread: %s; main tid differs: %s\n", handler_tid == target_tid ? "yes" : "no",
         gettid() != target_tid ? "yes" : "no");

  pthread_t s;
  pthread_create(&s, 0, sleeper, 0);
  pthread_detach(s);
  printf("returning with a detached thread still running\n");
  return 0;  // exit_group must take the sleeper down with us
}
