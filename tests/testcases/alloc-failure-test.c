/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2026, Awe Morris
 */

/*
 * Allocation failure regression test.
 *
 * Refuses the first allocation of an operation, then the second one, and so
 * on, until the operation succeeds.  Each failure must come back as an
 * ordinary error.
 */

#include <noct/noct.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Heap sizes that keep the repeated creation of a VM quick. */
#define NURSERY_SIZE	65536
#define GRADUATE_SIZE	16384
#define TENURE_SIZE	262144

/* More allocations than any tested operation makes. */
#define MAX_ALLOCS	100000

/*
 * Allocations that may still succeed, or -1 while none is refused.  Every
 * allocation after them fails, as it does when the memory has run out.
 */
static long allocs_left = -1;

/* Number of blocks that the library holds. */
static long live_blocks;

/* Set when an allocation was refused since start_refusing(). */
static bool refused;

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *p, size_t size);
void __real_free(void *p);

/* Forward declarations. */
static bool refuse_allocation(void);
static void start_refusing(long count);
static void stop_refusing(void);
static void set_config(NoctConfig *config);
static bool test_create_vm(void);

int
main(void)
{
	if (!test_create_vm())
		return 1;

	puts("Allocation failure tests passed.");
	return 0;
}

/*
 * Replaces malloc() in the library.
 */
void *
__wrap_malloc(
	size_t size)
{
	void *p;

	if (refuse_allocation())
		return NULL;

	p = __real_malloc(size);
	if (p != NULL)
		live_blocks++;

	return p;
}

/*
 * Replaces calloc() in the library.
 */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *p;

	if (refuse_allocation())
		return NULL;

	p = __real_calloc(count, size);
	if (p != NULL)
		live_blocks++;

	return p;
}

/*
 * Replaces realloc() in the library.
 */
void *
__wrap_realloc(
	void *old,
	size_t size)
{
	void *p;

	if (refuse_allocation())
		return NULL;

	p = __real_realloc(old, size);
	if (p != NULL && old == NULL)
		live_blocks++;

	return p;
}

/*
 * Replaces strdup() in the library.
 */
char *
__wrap_strdup(
	const char *s)
{
	char *p;
	size_t size;

	size = strlen(s) + 1;
	p = __wrap_malloc(size);
	if (p == NULL)
		return NULL;

	memcpy(p, s, size);

	return p;
}

/*
 * Replaces free() in the library.
 */
void
__wrap_free(
	void *p)
{
	if (p != NULL)
		live_blocks--;

	__real_free(p);
}

/* Decides whether the current allocation fails. */
static bool
refuse_allocation(void)
{
	if (allocs_left < 0)
		return false;

	if (allocs_left == 0) {
		refused = true;
		return true;
	}

	allocs_left--;

	return false;
}

/* Lets the given number of allocations succeed and refuses the rest. */
static void
start_refusing(
	long count)
{
	refused = false;
	allocs_left = count;
}

/* Lets every allocation succeed again. */
static void
stop_refusing(void)
{
	allocs_left = -1;
}

/* Fills a configuration with the heap sizes of this test. */
static void
set_config(
	NoctConfig *config)
{
	noct_set_default_config(config);
	config->gc_nursery_size = NURSERY_SIZE;
	config->gc_graduate_size = GRADUATE_SIZE;
	config->gc_tenure_size = TENURE_SIZE;
}

/* Checks that a VM that cannot be created leaves nothing behind. */
static bool
test_create_vm(void)
{
	NoctConfig config;
	NoctVM *vm;
	NoctEnv *env;
	long blocks;
	long i;
	bool ok;

	set_config(&config);

	/* Refuses one allocation less each time, until none is refused. */
	for (i = 0; i < MAX_ALLOCS; i++) {
		blocks = live_blocks;

		start_refusing(i);
		ok = noct_create_vm(&vm, &env, &config);
		stop_refusing();

		if (ok) {
			(void)noct_destroy_vm(vm);
			break;
		}

		if (vm != NULL || env != NULL) {
			fprintf(stderr, "failed VM was returned after %ld allocations\n", i);
			return false;
		}
		if (live_blocks != blocks) {
			fprintf(stderr, "failed VM kept memory after %ld allocations\n", i);
			return false;
		}
	}

	if (refused || i == 0 || i == MAX_ALLOCS) {
		fprintf(stderr, "VM creation did not report a refused allocation\n");
		return false;
	}

	return true;
}
