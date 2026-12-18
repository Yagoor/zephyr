/*
 * Copyright (c) 2026 The Zephyr Project Contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Counting semaphores for the runner: POSIX unnamed semaphores, which macOS does not
 * implement (sem_init() fails there), so Grand Central Dispatch's on macOS.
 */

#ifndef NSI_COMMON_SRC_INCL_NSI_SEM_H
#define NSI_COMMON_SRC_INCL_NSI_SEM_H

#include <errno.h>

#ifdef __APPLE__
#include <dispatch/dispatch.h>

/** A counting semaphore. */
typedef dispatch_semaphore_t nsi_sem_t;

/** Initialize @p s to @p value; 0 on success. */
static inline int nsi_sem_init(nsi_sem_t *s, unsigned int value)
{
	*s = dispatch_semaphore_create(value);
	return *s == NULL ? -1 : 0;
}

/** Wait on @p s; 0 once taken (never interrupted). */
static inline int nsi_sem_wait(nsi_sem_t *s)
{
	return dispatch_semaphore_wait(*s, DISPATCH_TIME_FOREVER) == 0 ? 0 : -1;
}

/** Post @p s; 0 on success. */
static inline int nsi_sem_post(nsi_sem_t *s)
{
	(void)dispatch_semaphore_signal(*s);
	return 0;
}
#else
#include <semaphore.h>

/** A counting semaphore. */
typedef sem_t nsi_sem_t;

/** Initialize @p s to @p value; 0 on success. */
static inline int nsi_sem_init(nsi_sem_t *s, unsigned int value)
{
	return sem_init(s, 0, value);
}

/** Wait on @p s; 0 once taken, -1 with errno set (EINTR included). */
static inline int nsi_sem_wait(nsi_sem_t *s)
{
	return sem_wait(s);
}

/** Post @p s; 0 on success. */
static inline int nsi_sem_post(nsi_sem_t *s)
{
	return sem_post(s);
}
#endif

#endif /* NSI_COMMON_SRC_INCL_NSI_SEM_H */
