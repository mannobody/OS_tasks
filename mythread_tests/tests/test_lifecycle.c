#include "mythread.h"
#include "assert.h"
#include "runner.h"   /* test_return_main */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>   /* exit */
#include <unistd.h>   /* usleep */

/* Cross-function lifecycle tests (L11..L15).
 *
 * The single-function suites (test_create/join/detach/exit.c) already
 * cover L1..L10 — every two-step path and both invalid orders. What
 * they cannot see is how the WHOLE process behaves around threads:
 * main exiting / returning while detached threads are still running,
 * and long-run resource hygiene (waves, handle reuse). These are the
 * areas where a 1.6 (kernel threads) and 1.7 (userspace pools) library
 * differ dramatically, so every test here names the exact contract it
 * enforces.
 *
 * L11 main_exit_detached   process semantics on mythread_exit
 * L12 main_return_detached process semantics on return from main
 * L13 join_chain           A creates B; main joins A; A joins B
 * L14 waves                repeated create/join bursts, no leak
 * L15 handle_reuse         recycled handle must behave as a fresh one
 */

/* Shared helpers ------------------------------------------------------ */

static void *
worker_noop(void *arg)
{
	(void)arg;
	return NULL;
}

static void *
worker_echo(void *arg)
{
	return arg;
}

struct gate {
	volatile int open;
};

static void *
worker_park(void *arg)
{
	struct gate *g = (struct gate *)arg;

	while (!__atomic_load_n(&g->open, __ATOMIC_SEQ_CST))
		; /* parked until released */

	return (void *)(intptr_t)0x11;
}

/*
 * Detached immortal: raises "up", then spins forever, heartbeating so
 * an observer can prove it is still alive. L11/L12 need threads that
 * outlive main.
 */
struct alive {
	volatile int up;
	volatile unsigned heartbeat;
};

static void *
worker_immortal(void *arg)
{
	struct alive *a = (struct alive *)arg;

	__atomic_store_n(&a->up, 1, __ATOMIC_SEQ_CST);
	while (1) {
		__atomic_fetch_add(&a->heartbeat, 1, __ATOMIC_SEQ_CST);
		for (volatile int i = 0; i < 1000; ++i)
			;
	}
	return NULL;   /* unreachable */
}

/* Tests --------------------------------------------------------------- */

struct l11ctx {
	struct alive *a;
	int n;
	volatile int main_gone;
};

static void *
worker_l11_watcher(void *arg)
{
	struct l11ctx *c = (struct l11ctx *)arg;

	while (!__atomic_load_n(&c->main_gone, __ATOMIC_SEQ_CST))
		;

	/* main has exited; per POSIX the detached threads must still be
	 * alive and running. Heartbeats must advance. */
	unsigned before[4];
	for (int i = 0; i < 4; ++i)
		before[i] = __atomic_load_n(&c->a[i].heartbeat,
		                            __ATOMIC_SEQ_CST);

	usleep(100 * 1000);

	for (int i = 0; i < 4; ++i) {
		unsigned now = __atomic_load_n(&c->a[i].heartbeat,
		                               __ATOMIC_SEQ_CST);
		if (now == before[i])
			exit(7);   /* detached thread froze after main exit */
	}

	/* process survived main's exit with detached threads running —
	 * report success through the runner's marker */
	exit(42);
}

/*
 * [L11] The main thread calls mythread_exit while four detached workers are
 * running. If the process continues, an observer checks that all four
 * workers still make progress and exits with status 42. If the process ends
 * immediately, the runner accepts status 0 or 42.
 */
int
test_main_exit_detached(void)
{
	static struct alive a[4];
	static mythread_t t[4];
	static struct l11ctx ctx;
	static mythread_t watcher;

	ctx.a = a;
	ctx.main_gone = 0;

	ASSERT_SUCCESS(mythread_create(&watcher, NULL, worker_l11_watcher,
	                               &ctx));

	for (int i = 0; i < 4; ++i) {
		a[i].up = 0;
		a[i].heartbeat = 0;
		ASSERT_SUCCESS(mythread_create(&t[i], NULL, worker_immortal,
		                               &a[i]));
		ASSERT_SUCCESS(mythread_detach(t[i]));
	}
	for (int i = 0; i < 4; ++i)
		while (!__atomic_load_n(&a[i].up, __ATOMIC_SEQ_CST))
			;

	__atomic_store_n(&ctx.main_gone, 1, __ATOMIC_SEQ_CST);
	mythread_exit((void *)(intptr_t)42);

	/* unreachable: either the watcher or the implementation itself
	 * ends the process; falling here means mythread_exit returned */
	return TEST_FAILURE;
}

/*
 * [L12] With a detached worker running, test_return_main calls exit(42) to
 * simulate returning from main. The runner checks that the process ends.
 */
int
test_main_return_detached(void)
{
	static struct alive a;
	static mythread_t t;

	a.up = 0;
	a.heartbeat = 0;
	ASSERT_SUCCESS(mythread_create(&t, NULL, worker_immortal, &a));
	ASSERT_SUCCESS(mythread_detach(t));
	while (!__atomic_load_n(&a.up, __ATOMIC_SEQ_CST))
		;

	/* Emulated return from main: full process exit(42), detached
	 * immortal be damned — exactly what a return from main does. */
	test_return_main(42);
	return TEST_FAILURE;   /* unreachable */
}

struct chain {
	mythread_t b;
};

static void *
worker_a(void *arg)
{
	struct chain *c = (struct chain *)arg;

	if (mythread_create(&c->b, NULL, worker_echo,
	                    (void *)(intptr_t)0xB0) != 0)
		return (void *)(intptr_t)-1;

	void *ret = NULL;
	if (mythread_join(c->b, &ret) != 0)
		return (void *)(intptr_t)-2;

	return ret;   /* pass B's result up to main */
}

/*
 * [L13] Thread A creates and joins B while the main thread waits for A. B's
 * result, 0xB0, must pass through both joins.
 */
int
test_join_chain(void)
{
	struct chain ch = { .b = 0 };
	mythread_t a;

	ASSERT_SUCCESS(mythread_create(&a, NULL, worker_a, &ch));

	void *ret = NULL;
	ASSERT_SUCCESS(mythread_join(a, &ret));
	ASSERT_EQ((intptr_t)ret, (intptr_t)0xB0);
	ASSERT_TRUE(ch.b != 0);
	return TEST_SUCCESS;
}

/*
 * [L14] Creates and joins batches of eight threads over 25 rounds. Every
 * join must yield 0x11. A final probe checks that create and join still
 * work.
 */
int
test_lifecycle_waves(void)
{
#define WAVES 25
#define WIDTH 8
	static struct gate g[WIDTH];
	static mythread_t t[WIDTH];

	for (int wave = 0; wave < WAVES; ++wave) {
		for (int i = 0; i < WIDTH; ++i) {
			g[i].open = 0;
			ASSERT_SUCCESS(mythread_create(&t[i], NULL,
			                               worker_park, &g[i]));
		}
		for (int i = 0; i < WIDTH; ++i)
			__atomic_store_n(&g[i].open, 1, __ATOMIC_SEQ_CST);
		for (int i = 0; i < WIDTH; ++i) {
			void *ret = NULL;
			ASSERT_SUCCESS(mythread_join(t[i], &ret));
			ASSERT_EQ((intptr_t)ret, (intptr_t)0x11);
		}
	}

	/* still fully functional after 200 thread lifecycles */
	mythread_t probe;
	ASSERT_SUCCESS(mythread_create(&probe, NULL, worker_noop, NULL));
	ASSERT_SUCCESS(mythread_join(probe, NULL));
#undef WAVES
#undef WIDTH
	return TEST_SUCCESS;
}

/*
 * [L15] After 64 create/join cycles, a newly issued handle must still be
 * joinable and yield the expected NULL result under either handle reuse
 * policy.
 */
int
test_handle_reuse(void)
{
#define BURN 64

	for (int i = 0; i < BURN; ++i) {
		mythread_t t;
		ASSERT_SUCCESS(mythread_create(&t, NULL, worker_noop, NULL));
		ASSERT_SUCCESS(mythread_join(t, NULL));
	}

	/* whatever policy the library has, a fresh thread must be a fresh,
	 * cleanly joinable thread */
	mythread_t t;
	ASSERT_SUCCESS(mythread_create(&t, NULL, worker_echo, NULL));

	void *ret = (void *)(intptr_t)0x51;   /* poisoned sentinel */
	ASSERT_SUCCESS(mythread_join(t, &ret));
	ASSERT_NULL(ret);
#undef BURN
	return TEST_SUCCESS;
}
