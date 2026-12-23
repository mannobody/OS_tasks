#include "mythread.h"
#include "assert.h"
#include <stdint.h>

/* Shared helpers ------------------------------------------------------ */

static void *
worker_noop(void *arg)
{
	(void)arg;
	return NULL;
}

/*
 * Self-describing worker: stores its own handle where the main thread
 * can see it, then parks. Lets a test check that an already-detached
 * thread still runs to completion and its resources come back.
 */
struct park {
	volatile int parked;
	volatile int go;
};

static void *
worker_park(void *arg)
{
	struct park *p = (struct park *)arg;

	__atomic_store_n(&p->parked, 1, __ATOMIC_SEQ_CST);
	while (!__atomic_load_n(&p->go, __ATOMIC_SEQ_CST))
		; /* spin until released */

	return (void *)(intptr_t)7;
}

/*
 * [D1] Detaching a live thread succeeds. The test waits for the worker to
 * report that it has started, then signals it to finish.
 */
int
test_detach_running(void)
{
	struct park p = { .parked = 0, .go = 0 };
	mythread_t t;

	ASSERT_SUCCESS(mythread_create(&t, NULL, worker_park, &p));
	ASSERT_SUCCESS(mythread_detach(t));

	/* the detached thread must still be alive and scheduled */
	while (!__atomic_load_n(&p.parked, __ATOMIC_SEQ_CST))
		;

	__atomic_store_n(&p.go, 1, __ATOMIC_SEQ_CST);
	return TEST_SUCCESS;
}

/*
 * [D2, D7] Detach is called on a short-lived thread that may already have
 * exited. Creating and joining a new thread must succeed regardless of the
 * detach result.
 */
int
test_detach_after_exit(void)
{
	mythread_t t;

	ASSERT_SUCCESS(mythread_create(&t, NULL, worker_noop, NULL));
	/* no join here — the thread is gone, its exit status is pending */

	/* detach may return 0 or an error, both are acceptable [D2] */
	(void)mythread_detach(t);

	/* whatever the outcome, the library must not be poisoned [D7] */
	mythread_t t2;
	ASSERT_SUCCESS(mythread_create(&t2, NULL, worker_noop, NULL));
	ASSERT_SUCCESS(mythread_join(t2, NULL));

	return TEST_SUCCESS;
}

/*
 * [D3] The first detach succeeds. In strict mode, a second detach with the
 * same handle must return an error.
 */
int
test_detach_double(void)
{
	mythread_t t;

	ASSERT_SUCCESS(mythread_create(&t, NULL, worker_noop, NULL));
	ASSERT_SUCCESS(mythread_detach(t));

#ifdef MYTHREAD_STRICT_ERRORS
	ASSERT_FAILURE(mythread_detach(t));
#endif
	return TEST_SUCCESS;
}

/*
 * [D4] In strict mode, detaching a thread that has already been joined must
 * return an error.
 */
int
test_detach_after_join(void)
{
	mythread_t t;

	ASSERT_SUCCESS(mythread_create(&t, NULL, worker_noop, NULL));
	ASSERT_SUCCESS(mythread_join(t, NULL));

#ifdef MYTHREAD_STRICT_ERRORS
	ASSERT_FAILURE(mythread_detach(t));
#endif
	return TEST_SUCCESS;
}

/*
 * [D5, D10] In strict mode, detach with a zero handle must return an error.
 */
int
test_detach_invalid(void)
{
	/* Not even run in weak mode: glibc's pthread crashes on it, and a
	 * thin pthread wrapper would be unfairly penalized. */
#if defined(MYTHREAD_STRICT_ERRORS)
	mythread_t zero = (mythread_t)0;
	int rc = mythread_detach(zero);
	ASSERT_FAILURE(rc);
#endif
	return TEST_SUCCESS;
}

/*
 * [D9] All 16 threads are detached successfully and reach a common barrier.
 * The main thread then releases them to finish.
 */
int
test_detach_many(void)
{
#define N 16
	static struct park p[N];
	static mythread_t t[N];

	for (int i = 0; i < N; ++i) {
		p[i].parked = 0;
		p[i].go = 0;
		ASSERT_SUCCESS(mythread_create(&t[i], NULL, worker_park, &p[i]));
		ASSERT_SUCCESS(mythread_detach(t[i]));
	}

	/* all detached workers must still run concurrently */
	for (int i = 0; i < N; ++i)
		while (!__atomic_load_n(&p[i].parked, __ATOMIC_SEQ_CST))
			;

	for (int i = 0; i < N; ++i)
		__atomic_store_n(&p[i].go, 1, __ATOMIC_SEQ_CST);

#undef N
	return TEST_SUCCESS;
}

static void *
worker_instant(void *arg)
{
	(void)arg;
	return NULL;
}

/*
 * [D8] In 64 rounds, detach may race with the worker's return. After each
 * round, creating and joining a probe thread must succeed regardless of the
 * detach result.
 */
int
test_detach_race(void)
{
	for (int round = 0; round < 64; ++round) {
		mythread_t t;
		ASSERT_SUCCESS(mythread_create(&t, NULL, worker_instant, NULL));
		(void)mythread_detach(t);

		/* library must remain usable after each round [D8] */
		mythread_t probe;
		ASSERT_SUCCESS(mythread_create(&probe, NULL, worker_noop, NULL));
		ASSERT_SUCCESS(mythread_join(probe, NULL));
	}
	return TEST_SUCCESS;
}
