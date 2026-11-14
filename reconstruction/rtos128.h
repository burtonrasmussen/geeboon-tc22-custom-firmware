#ifndef TC22_RECONSTRUCTION_RTOS128_H
#define TC22_RECONSTRUCTION_RTOS128_H

#include <stdint.h>
#include <stddef.h>

/* Recovered from stock instructions, not from a guessed FreeRTOS release.
 * Staged for differential testing; not yet linked into the application.
 * The original 32-bit addresses/layout are part of this interface. */
typedef struct r128_item {
    uint32_t value;
    struct r128_item *next;
    struct r128_item *prev;
    void *owner;
    void *container;
} r128_item;

typedef struct {
    uint32_t count;
    r128_item *index;
    struct {
        uint32_t value;
        r128_item *next;
        r128_item *prev;
    } end;
} r128_list;

_Static_assert(sizeof(void *) == 4, "This reconstruction targets ARM32");
_Static_assert(sizeof(r128_item) == 20, "Stock list item layout");
_Static_assert(sizeof(r128_list) == 20, "Stock list layout");
_Static_assert(offsetof(r128_list, end) == 8, "Stock sentinel offset");

void r128_list_init(volatile r128_list *list);
void r128_item_init(volatile r128_item *item);
void r128_list_insert_end(volatile r128_list *list, volatile r128_item *item);
void r128_list_insert(volatile r128_list *list, volatile r128_item *item);
uint32_t r128_list_remove(volatile r128_item *item);
void r128_enter_critical(void);
void r128_exit_critical(void);
void r128_setup_tick(void);
void r128_suspend_all(void);
void r128_switch_context(void);
uint32_t *r128_init_stack(uint32_t *top, uint32_t entry, uint32_t arg);
void r128_task_exit_error(void);
uint32_t r128_increment_tick(void);
uint32_t r128_resume_all(void);
void r128_delay(uint32_t ticks);
void *r128_malloc(uint32_t size);
void r128_free(void *pointer);
int32_t r128_create_task(uint32_t entry, const char *name, uint16_t words,
                         uint32_t arg, uint32_t priority, void **handle);
void r128_start_scheduler(void);
uint32_t r128_port_start_scheduler(void);
void r128_start_first_task(void);
void r128_idle_task(void *arg);
void r128_port_tick(void);
void r128_systick_vector(void);
void r128_pendsv(void);
void r128_svc(void);

#endif
