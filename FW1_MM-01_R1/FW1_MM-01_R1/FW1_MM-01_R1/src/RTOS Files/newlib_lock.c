/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: newlib_lock.c
* Description	: Makes the newlib heap (malloc/free, used by frozen json_scanf
*				  and stdio) safe to use from several FreeRTOS tasks.
*				  newlib calls __malloc_lock/__malloc_unlock around every heap
*				  operation; the default versions do nothing.
*				  Ported from TFW1_BMS_SERVER_R1. On MM-01, json_scanf runs in the
*				  client task while the config-mode and SNTP tasks also use newlib.
*				  MM-01 change: no locking before the scheduler starts (see below).
*
* Notes			: Calls nest correctly: vTaskSuspendAll() is reference counted.
*				  Must not be called from an ISR (malloc is never used in ISRs).
*****************************************************************************/
#include <reent.h>
#include <sys/types.h>
#include "FreeRTOS.h"
#include "task.h"
#include "newlib_lock.h"

void __malloc_lock(struct _reent *r);
void __malloc_unlock(struct _reent *r);

/* MM-01: before vTaskStartScheduler() no other task can run, and calling
 * xTaskResumeAll() there would leave interrupts masked until the scheduler
 * starts (FreeRTOS critical-section nesting). So no locking until then.
 * Needs INCLUDE_xTaskGetSchedulerState 1 (FreeRTOSConfig.h). */
void __malloc_lock(struct _reent *r)
{
	(void)r;
	if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED)
	{
		vTaskSuspendAll();
	}
}

void __malloc_unlock(struct _reent *r)
{
	(void)r;
	if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED)
	{
		(void)xTaskResumeAll();
	}
}

#if MM_MEM_STATS
extern caddr_t _sbrk(int incr);

/* Current top of the newlib heap. newlib never returns memory to sbrk in this
 * build, so this is also the high-water mark. */
void *mm_sbrk_top(void)
{
	return (void *)_sbrk(0);
}
#endif
