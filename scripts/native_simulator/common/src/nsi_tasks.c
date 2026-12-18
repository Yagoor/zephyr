/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @brief Run the set of special NSI tasks corresponding to the given level
 *
 * @param level One of NSITASK_*_LEVEL as defined in nsi_tasks.h
 */
#ifdef __APPLE__
#include <stdlib.h>

/** A registered task. */
struct nsi_task_reg {
	void (*fn)(void); /**< the task */
	int level;        /**< its NSITASK_*_LEVEL */
	int prio;         /**< its priority within the level */
};

/** The registered tasks, sorted by level, then priority. */
static struct nsi_task_reg *tasks;
/** How many are registered. */
static size_t tasks_n;

/**
 * Register a task (NSI_TASK() on Mach-O, from a constructor), after those of a lower or equal
 * level and priority: the order the linker script's SORT() of the task sections gives.
 */
void nsi_task_register(void (*fn)(void), int level, int prio)
{
	size_t i = tasks_n;

	tasks = realloc(tasks, (tasks_n + 1) * sizeof(*tasks));
	if (tasks == NULL) {
		abort();
	}
	while (i > 0 && (tasks[i - 1].level > level ||
			 (tasks[i - 1].level == level && tasks[i - 1].prio > prio))) {
		tasks[i] = tasks[i - 1];
		i--;
	}
	tasks[i] = (struct nsi_task_reg){fn, level, prio};
	tasks_n++;
}

void nsi_run_tasks(int level)
{
	for (size_t i = 0; i < tasks_n; i++) {
		if (tasks[i].level == level) {
			tasks[i].fn();
		}
	}
}
#else
void nsi_run_tasks(int level)
{
	extern void (*__nsi_PRE_BOOT_1_tasks_start[])(void);
	extern void (*__nsi_PRE_BOOT_2_tasks_start[])(void);
	extern void (*__nsi_HW_INIT_tasks_start[])(void);
	extern void (*__nsi_PRE_BOOT_3_tasks_start[])(void);
	extern void (*__nsi_FIRST_SLEEP_tasks_start[])(void);
	extern void (*__nsi_ON_EXIT_PRE_tasks_start[])(void);
	extern void (*__nsi_ON_EXIT_POST_tasks_start[])(void);
	extern void (*__nsi_tasks_end[])(void);

	static void (**nsi_pre_tasks[])(void) = {
		__nsi_PRE_BOOT_1_tasks_start,
		__nsi_PRE_BOOT_2_tasks_start,
		__nsi_HW_INIT_tasks_start,
		__nsi_PRE_BOOT_3_tasks_start,
		__nsi_FIRST_SLEEP_tasks_start,
		__nsi_ON_EXIT_PRE_tasks_start,
		__nsi_ON_EXIT_POST_tasks_start,
		__nsi_tasks_end
	};

	void (**fptr)(void);

	for (fptr = nsi_pre_tasks[level]; fptr < nsi_pre_tasks[level+1];
		fptr++) {
		if (*fptr) { /* LCOV_EXCL_BR_LINE */
			(*fptr)();
		}
	}
}
#endif
