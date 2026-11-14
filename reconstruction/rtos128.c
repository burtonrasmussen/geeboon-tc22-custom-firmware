/* Stock TC22 v1.28 runtime recovery, first independently verified primitives.
 * Reference SHA-256 and exact instruction ranges: reference/v128.json.
 * These routines intentionally preserve unusual stock behavior. In particular,
 * BASEPRI is written with 0x0b, and critical-exit underflows when called at zero.
 * Neither behavior is a recommendation for a newly designed RTOS port.
 * No opaque stock instructions are linked into this C implementation.
 */
#include "rtos128.h"

#define WORD(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define RTOS_BASE 0x2000387cU
#define CRITICAL_NESTING WORD(0x20001718U)
#define SUSPENDED WORD(RTOS_BASE + 0xd4U)
#define YIELD_PENDING WORD(RTOS_BASE + 0xc4U)

/* 0x08032d98..0x08032db2, exclusive end. */
void r128_list_init(volatile r128_list *list)
{
    r128_item *end = (r128_item *)&list->end;
    list->end.value = UINT32_MAX;
    list->index = end;
    list->end.next = end;
    list->end.prev = end;
    list->count = 0U;
}

/* 0x08032db2..0x08032db8: leaves all other fields untouched. */
void r128_item_init(volatile r128_item *item)
{
    item->container = 0;
}

/* 0x08032db8..0x08032dd4: insert BEFORE the current index. */
void r128_list_insert_end(volatile r128_list *list, volatile r128_item *item)
{
    volatile r128_item *index = list->index;
    item->next = (r128_item *)index;
    item->prev = index->prev;
    ((volatile r128_item *)index->prev)->next = (r128_item *)item;
    index->prev = (r128_item *)item;
    item->container = (void *)list;
    list->count++;
}

/* 0x08032dd4..0x08032e2c: equal keys retain insertion order. */
void r128_list_insert(volatile r128_list *list, volatile r128_item *item)
{
    volatile r128_item *cursor;
    uint32_t value = item->value;
    if (value == UINT32_MAX) {
        cursor = list->end.prev;
    } else {
        cursor = (r128_item *)&list->end;
        while (((volatile r128_item *)cursor->next)->value <= value) {
            cursor = cursor->next;
        }
    }
    item->next = cursor->next;
    ((volatile r128_item *)item->next)->prev = (r128_item *)item;
    item->prev = (r128_item *)cursor;
    cursor->next = (r128_item *)item;
    item->container = (void *)list;
    list->count++;
}

/* 0x08032e2c..0x08032e52. */
uint32_t r128_list_remove(volatile r128_item *item)
{
    volatile r128_list *list = item->container;
    ((volatile r128_item *)item->next)->prev = item->prev;
    ((volatile r128_item *)item->prev)->next = item->next;
    if (list->index == item) {
        list->index = item->prev;
    }
    item->container = 0;
    list->count--;
    return list->count;
}

/* 0x080308a6..0x080308be. */
void r128_enter_critical(void)
{
    uint32_t mask = 0x0bU;
    __asm volatile ("msr basepri, %0\ndsb\nisb" :: "r"(mask) : "memory");
    CRITICAL_NESTING++;
}

/* 0x080308be..0x080308ce. Stock does not guard against underflow. */
void r128_exit_critical(void)
{
    uint32_t nesting = CRITICAL_NESTING - 1U;
    CRITICAL_NESTING = nesting;
    if (nesting == 0U) {
        __asm volatile ("msr basepri, %0" :: "r"(nesting) : "memory");
    }
}

/* 0x08030908..0x0803091a. Order matters: stop, clear, reload, start. */
void r128_setup_tick(void)
{
    WORD(0xe000e010U) = 0U;
    WORD(0xe000e018U) = 0U;
    WORD(0xe000e014U) = 119999U;
    WORD(0xe000e010U) = 7U;
}

/* 0x08030ce4..0x08030cf4. */
void r128_suspend_all(void)
{
    SUSPENDED++;
}

/* 0x08030eb4..0x08030efa. Five ready lists start at RTOS_BASE+0x2c.
 * This selects the highest occupied priority and advances that list's index.
 * A nonzero ready bitmap is an RTOS invariant (the idle task stays ready). */
void r128_switch_context(void)
{
    if (SUSPENDED != 0U) {
        YIELD_PENDING = 1U;
        return;
    }
    YIELD_PENDING = 0U;
    uint32_t bitmap = WORD(RTOS_BASE + 0xb8U);
    /* ARM CLZ defines CLZ(0)=32; avoid C builtin undefined behavior at zero. */
    uint32_t leading;
    __asm ("clz %0, %1" : "=r"(leading) : "r"(bitmap));
    uint32_t address = RTOS_BASE + 0x298U - leading * 20U;
    volatile r128_list *list = (r128_list *)(uintptr_t)address;
    list->index = ((volatile r128_item *)list->index)->next;
    if (list->index == (r128_item *)&list->end) {
        list->index = ((volatile r128_item *)list->index)->next;
    }
    WORD(RTOS_BASE + 0x28U) = (uint32_t)((volatile r128_item *)list->index)->owner;
}

/* 0x0803086c..0x0803087c. Kept as code so the stacked LR relocates normally. */
__attribute__((noreturn)) void r128_task_exit_error(void)
{
    uint32_t mask = 0x0bU;
    __asm volatile ("msr basepri, %0\ndsb\nisb" :: "r"(mask) : "memory");
    for (;;) {
        __asm volatile ("" ::: "memory");
    }
}

/* 0x0803084c..0x0803086c. Only four frame words are initialized by stock;
 * preserve the untouched stack slots rather than filling them with zero. */
uint32_t *r128_init_stack(uint32_t *top, uint32_t entry, uint32_t arg)
{
    top[-2] = entry & ~1U;
    top[-1] = 0x01000000U;
    top[-3] = (uint32_t)r128_task_exit_error;
    top[-8] = arg;
    return top - 16;
}

/* Fixed SRAM layout recovered from the loads/stores in 0x08030a6c..0x08030f5a. */
#define KERNEL(off) WORD(RTOS_BASE + (off))
#define LIST_AT(addr) ((volatile r128_list *)(uintptr_t)(addr))
#define CURRENT_TCB KERNEL(0x28U)
#define READY_BITS KERNEL(0xb8U)
#define TICK KERNEL(0xb4U)
#define NEXT_UNBLOCK KERNEL(0xd0U)

static void pend_switch(void)
{
    WORD(0xe000ed04U) = 0x10000000U;
    __asm volatile ("dsb\nisb" ::: "memory");
}

static void ready_task(uint32_t tcb)
{
    uint32_t priority = WORD(tcb + 0x2cU);
    READY_BITS |= 1U << priority;
    r128_list_insert_end(LIST_AT(RTOS_BASE + 0x2cU + priority * 20U),
                         (r128_item *)(uintptr_t)(tcb + 4U));
}

static void reset_next_unblock(void)
{
    volatile r128_list *delayed = LIST_AT(KERNEL(0x90U));
    if (delayed->count == 0U) {
        NEXT_UNBLOCK = UINT32_MAX;
    } else {
        uint32_t tcb = (uint32_t)((volatile r128_item *)delayed->end.next)->owner;
        NEXT_UNBLOCK = WORD(tcb + 4U);
    }
}

/* 0x08030dc6..0x08030eb4. Tick rollover swaps the two delayed lists. */
uint32_t r128_increment_tick(void)
{
    uint32_t switch_needed = 0U;
    if (SUSPENDED == 0U) {
        uint32_t now = TICK + 1U;
        TICK = now;
        if (now == 0U) {
            uint32_t old_delayed = KERNEL(0x90U);
            KERNEL(0x90U) = KERNEL(0x94U);
            KERNEL(0x94U) = old_delayed;
            KERNEL(0xc8U)++;
            reset_next_unblock();
        }
        if (now >= NEXT_UNBLOCK) {
            for (;;) {
                volatile r128_list *delayed = LIST_AT(KERNEL(0x90U));
                if (delayed->count == 0U) {
                    NEXT_UNBLOCK = UINT32_MAX;
                    break;
                }
                uint32_t tcb = (uint32_t)((volatile r128_item *)delayed->end.next)->owner;
                uint32_t wake = WORD(tcb + 4U);
                if (now < wake) {
                    NEXT_UNBLOCK = wake;
                    break;
                }
                r128_list_remove((r128_item *)(uintptr_t)(tcb + 4U));
                if (WORD(tcb + 0x28U) != 0U) {
                    r128_list_remove((r128_item *)(uintptr_t)(tcb + 0x18U));
                }
                ready_task(tcb);
                if (WORD(tcb + 0x2cU) >= WORD(CURRENT_TCB + 0x2cU)) {
                    switch_needed = 1U;
                }
            }
        }
        uint32_t priority = WORD(CURRENT_TCB + 0x2cU);
        if (LIST_AT(RTOS_BASE + 0x2cU + priority * 20U)->count >= 2U) {
            switch_needed = 1U;
        }
    } else {
        KERNEL(0xc0U)++;
    }
    if (YIELD_PENDING != 0U) {
        switch_needed = 1U;
    }
    return switch_needed;
}

/* 0x08030cf8..0x08030dc6. Includes pending-ready events and pended ticks. */
uint32_t r128_resume_all(void)
{
    r128_enter_critical();
    SUSPENDED--;
    uint32_t yielded = 0U;
    if (SUSPENDED == 0U && KERNEL(0xb0U) != 0U) {
        uint32_t moved = 0U;
        while (LIST_AT(RTOS_BASE)->count != 0U) {
            uint32_t tcb = (uint32_t)((volatile r128_item *)LIST_AT(RTOS_BASE)->end.next)->owner;
            r128_list_remove((r128_item *)(uintptr_t)(tcb + 0x18U));
            r128_list_remove((r128_item *)(uintptr_t)(tcb + 4U));
            ready_task(tcb);
            if (WORD(tcb + 0x2cU) >= WORD(CURRENT_TCB + 0x2cU)) {
                YIELD_PENDING = 1U;
            }
            moved = tcb;
        }
        if (moved != 0U) {
            reset_next_unblock();
        }
        uint32_t pending_ticks = KERNEL(0xc0U);
        if (pending_ticks != 0U) {
            do {
                if (r128_increment_tick() != 0U) {
                    YIELD_PENDING = 1U;
                }
            } while (--pending_ticks != 0U);
            KERNEL(0xc0U) = 0U;
        }
        if (YIELD_PENDING != 0U) {
            yielded = 1U;
            pend_switch();
        }
    }
    r128_exit_critical();
    return yielded;
}

/* 0x08030c14..0x08030c90. Zero delay yields without touching lists. */
void r128_delay(uint32_t ticks)
{
    if (ticks != 0U) {
        SUSPENDED++;
        uint32_t now = TICK;
        if (r128_list_remove((r128_item *)(uintptr_t)(CURRENT_TCB + 4U)) == 0U) {
            READY_BITS &= ~(1U << WORD(CURRENT_TCB + 0x2cU));
        }
        uint32_t wake = ticks + now;
        WORD(CURRENT_TCB + 4U) = wake;
        if (wake < now) {
            r128_list_insert(LIST_AT(KERNEL(0x94U)),
                              (r128_item *)(uintptr_t)(CURRENT_TCB + 4U));
        } else {
            r128_list_insert(LIST_AT(KERNEL(0x90U)),
                              (r128_item *)(uintptr_t)(CURRENT_TCB + 4U));
            if (wake < NEXT_UNBLOCK) {
                NEXT_UNBLOCK = wake;
            }
        }
        if (r128_resume_all() != 0U) {
            return;
        }
    }
    pend_switch();
}

/* Heap control at 0x20001e24; 0x1800 bytes start at control+0x18.
 * A block has two uint32_t words: next-free pointer, size/allocated bit. */
#define HEAP_BASE 0x20001e24U
#define HEAP(off) WORD(HEAP_BASE + (off))

/* 0x08032d2e..0x08032d92. Coalesces adjacent free blocks by address. */
static void heap_insert(uint32_t block)
{
    uint32_t previous = HEAP_BASE;
    while (WORD(previous) < block) {
        previous = WORD(previous);
    }
    if (previous + WORD(previous + 4U) == block) {
        WORD(previous + 4U) += WORD(block + 4U);
        block = previous;
    }
    uint32_t next = WORD(previous);
    if (block + WORD(block + 4U) == next) {
        if (next != HEAP(8U)) {
            WORD(block + 4U) += WORD(next + 4U);
            next = WORD(next);
        }
    }
    WORD(block) = next;
    if (previous != block) {
        WORD(previous) = block;
    }
}

/* 0x08032be4..0x08032ce8. Heap initialization is inlined into allocation. */
void *r128_malloc(uint32_t size)
{
    r128_suspend_all();
    uint32_t result = 0U;
    if (HEAP(8U) == 0U) {
        uint32_t first = (HEAP_BASE + 0x18U + 7U) & ~7U;
        uint32_t end = (HEAP_BASE + 0x18U + 0x1800U - 8U) & ~7U;
        HEAP(0U) = first;
        HEAP(4U) = 0U;
        HEAP(8U) = end;
        WORD(end + 4U) = 0U;
        WORD(end) = 0U;
        WORD(first + 4U) = end - first;
        WORD(first) = end;
        HEAP(0x10U) = WORD(first + 4U);
        HEAP(0xcU) = WORD(first + 4U);
        HEAP(0x14U) = 0x80000000U;
    }
    if ((size & HEAP(0x14U)) == 0U && size != 0U) {
        size += 8U;
        if ((size & 7U) != 0U) {
            size += 8U - (size & 7U);
        }
        if (size != 0U && size <= HEAP(0xcU)) {
            uint32_t block = HEAP(0U);
            uint32_t previous = HEAP_BASE;
            while (WORD(block + 4U) < size && WORD(block) != 0U) {
                previous = block;
                block = WORD(block);
            }
            if (block != HEAP(8U)) {
                result = WORD(previous) + 8U;
                WORD(previous) = WORD(block);
                if (WORD(block + 4U) - size > 16U) {
                    WORD(block + size + 4U) = WORD(block + 4U) - size;
                    WORD(block + 4U) = size;
                    heap_insert(block + size);
                }
                HEAP(0xcU) -= WORD(block + 4U);
                if (HEAP(0xcU) < HEAP(0x10U)) {
                    HEAP(0x10U) = HEAP(0xcU);
                }
                WORD(block + 4U) |= HEAP(0x14U);
                WORD(block) = 0U;
            }
        }
    }
    r128_resume_all();
    return (void *)(uintptr_t)result;
}

/* 0x08032ce8..0x08032d2e. Invalid/nonallocated blocks are ignored as in stock. */
void r128_free(void *pointer)
{
    uint32_t address = (uint32_t)pointer;
    if (address != 0U && (WORD(address - 4U) & HEAP(0x14U)) != 0U &&
        WORD(address - 8U) == 0U) {
        WORD(address - 4U) &= ~HEAP(0x14U);
        r128_suspend_all();
        HEAP(0xcU) += WORD(address - 4U);
        heap_insert(address - 8U);
        r128_resume_all();
    }
}

/* 0x08030a6c..0x08030c14. Priority clamps to four; TCB allocation is 0x4c. */
int32_t r128_create_task(uint32_t entry, const char *name, uint16_t words,
                         uint32_t arg, uint32_t priority, void **handle)
{
    uint32_t stack = (uint32_t)r128_malloc((uint32_t)words * 4U);
    if (stack == 0U) {
        return -1;
    }
    uint32_t tcb = (uint32_t)r128_malloc(0x4cU);
    if (tcb == 0U) {
        r128_free((void *)(uintptr_t)stack);
        return -1;
    }
    WORD(tcb + 0x30U) = stack;
    uint32_t top = (stack + (uint32_t)words * 4U - 4U) & ~7U;
    for (uint32_t i = 0U; i < 16U; i++) {
        *(volatile uint8_t *)(uintptr_t)(tcb + 0x34U + i) = (uint8_t)name[i];
        if (name[i] == '\0') {
            break;
        }
    }
    *(volatile uint8_t *)(uintptr_t)(tcb + 0x43U) = 0U;
    if (priority > 4U) {
        priority = 4U;
    }
    WORD(tcb + 0x2cU) = priority;
    r128_item_init((r128_item *)(uintptr_t)(tcb + 4U));
    r128_item_init((r128_item *)(uintptr_t)(tcb + 0x18U));
    WORD(tcb + 0x10U) = tcb;
    WORD(tcb + 0x18U) = 5U - priority;
    WORD(tcb + 0x24U) = tcb;
    WORD(tcb + 0x44U) = 0U;
    *(volatile uint8_t *)(uintptr_t)(tcb + 0x48U) = 0U;
    WORD(tcb) = (uint32_t)r128_init_stack((uint32_t *)(uintptr_t)top, entry, arg);
    if (handle != 0) {
        *handle = (void *)(uintptr_t)tcb;
    }
    r128_enter_critical();
    KERNEL(0xb0U)++;
    if (CURRENT_TCB == 0U) {
        CURRENT_TCB = tcb;
        if (KERNEL(0xb0U) == 1U) {
            for (uint32_t i = 0U; i < 5U; i++) {
                r128_list_init(LIST_AT(RTOS_BASE + 0x2cU + i * 20U));
            }
            r128_list_init(LIST_AT(RTOS_BASE + 0xd8U));
            r128_list_init(LIST_AT(RTOS_BASE + 0xecU));
            r128_list_init(LIST_AT(RTOS_BASE));
            r128_list_init(LIST_AT(RTOS_BASE + 0x14U));
            r128_list_init(LIST_AT(RTOS_BASE + 0x9cU));
            KERNEL(0x90U) = RTOS_BASE + 0xd8U;
            KERNEL(0x94U) = RTOS_BASE + 0xecU;
        }
    } else if (KERNEL(0xbcU) == 0U && priority >= WORD(CURRENT_TCB + 0x2cU)) {
        CURRENT_TCB = tcb;
    }
    KERNEL(0xccU)++;
    ready_task(tcb);
    r128_exit_critical();
    if (KERNEL(0xbcU) != 0U && WORD(CURRENT_TCB + 0x2cU) < priority) {
        pend_switch();
    }
    return 1;
}

/* 0x080308ce..0x080308f8: do not call enter/exit critical here; this port
 * writes BASEPRI directly without changing the critical nesting counter. */
void r128_port_tick(void)
{
    uint32_t mask = 0x0bU;
    __asm volatile ("msr basepri, %0\ndsb\nisb" :: "r"(mask) : "memory");
    if (r128_increment_tick() != 0U) {
        WORD(0xe000ed04U) = 0x10000000U;
    }
    mask = 0U;
    __asm volatile ("msr basepri, %0" :: "r"(mask) : "memory");
}

/* 0x08037a04..0x08037a16, including UI_TickInc at 0x080364a2. */
void r128_systick_vector(void)
{
    WORD(0x20003accU)++;
    r128_port_tick();
}

/* 0x0803087c..0x080308a6. */
uint32_t r128_port_start_scheduler(void)
{
    WORD(0xe000ed20U) |= 0x00ff0000U;
    WORD(0xe000ed20U) |= 0xff000000U;
    r128_setup_tick();
    CRITICAL_NESTING = 0U;
    r128_start_first_task();
    return 0U;
}

/* 0x08030c90..0x08030ce4. The already selected highest-priority task starts;
 * creating priority-zero idle does not replace it. No explicit task-0 shortcut. */
void r128_start_scheduler(void)
{
    if (r128_create_task((uint32_t)r128_idle_task, "IDLE", 128U, 0U, 0U,
                          (void **)(uintptr_t)(RTOS_BASE + 0x100U)) == 1) {
        uint32_t mask = 0x0bU;
        __asm volatile ("msr basepri, %0\ndsb\nisb" :: "r"(mask) : "memory");
        NEXT_UNBLOCK = UINT32_MAX;
        KERNEL(0xbcU) = 1U;
        TICK = 0U;
        r128_port_start_scheduler();
    }
}

/* 0x08030efc..0x08030f5a. Stock idle spins and frees terminated tasks;
 * it does not WFI. Deletion APIs are not present in the audited call map. */
void r128_idle_task(void *arg)
{
    (void)arg;
    for (;;) {
        while (KERNEL(0x98U) != 0U) {
            r128_enter_critical();
            volatile r128_list *terminated = LIST_AT(RTOS_BASE + 0x14U);
            uint32_t tcb = (uint32_t)((volatile r128_item *)terminated->end.next)->owner;
            r128_list_remove((r128_item *)(uintptr_t)(tcb + 4U));
            KERNEL(0xb0U)--;
            KERNEL(0x98U)--;
            r128_exit_critical();
            r128_free((void *)(uintptr_t)WORD(tcb + 0x30U));
            r128_free((void *)(uintptr_t)tcb);
        }
        if (LIST_AT(RTOS_BASE + 0x2cU)->count >= 2U) {
            pend_switch();
        }
    }
}

#ifdef TC22_RUNTIME_APPLICATION
/* Application names share the recovered implementation, without a second
 * scheduler or extra call frames in interrupt paths. */
void OS_EnterCritical(void) __attribute__((alias("r128_enter_critical")));
void OS_ExitCritical(void) __attribute__((alias("r128_exit_critical")));
void vTaskSuspendAll(void) __attribute__((alias("r128_suspend_all")));
void vTaskSwitchContext(void) __attribute__((alias("r128_switch_context")));
void vPortSetupTimerInterrupt(void) __attribute__((alias("r128_setup_tick")));
void vTaskDelay(uint32_t ticks) __attribute__((alias("r128_delay")));
void FreeRTOS_StartScheduler(void) __attribute__((alias("r128_start_scheduler")));
void SysTick_Handler(void) __attribute__((alias("r128_systick_vector")));

int32_t FreeRTOS_CreateTask(void (*entry)(void *), const char *name, uint16_t words,
                            void *arg, uint32_t priority, void *handle)
{
    return r128_create_task((uint32_t)entry, name, words, (uint32_t)arg, priority,
                            (void **)handle);
}
#endif
