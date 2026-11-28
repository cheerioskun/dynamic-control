#ifndef ACC_SEMAPHORE_H
#define ACC_SEMAPHORE_H

#include "acc_controller.h"
#include "acc_sensor.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
#define ACC_NOEXCEPT noexcept
extern "C" {
#else
#define ACC_NOEXCEPT
#endif

// Shrinkable-capacity FIFO semaphore with optional adaptive capacity control.
typedef struct AccSemaphore AccSemaphore;

// Creates a semaphore with an explicit initial capacity (>= 1) and no
// built-in adaptive controller. Capacity can still be adjusted dynamically
// via acc_sem_set_capacity().
AccSemaphore *acc_sem_create(uint32_t init_cap) ACC_NOEXCEPT;

// Creates an adaptive semaphore driven by AccController + AccSensor.
AccSemaphore *acc_sem_create_adaptive(const AccControllerConfig *config,
                                      AccSensor sensor) ACC_NOEXCEPT;

void acc_sem_destroy(AccSemaphore *sem) ACC_NOEXCEPT;

// Non-blocking acquire. Returns true if a permit was acquired.
bool acc_sem_try_wait(AccSemaphore *sem) ACC_NOEXCEPT;

// Blocking FIFO acquire.
void acc_sem_wait(AccSemaphore *sem) ACC_NOEXCEPT;

// Release a permit. If holders > cap (capacity shrunk), does not wake a waiter.
void acc_sem_post(AccSemaphore *sem) ACC_NOEXCEPT;

// Dynamically adjusts capacity (>= 1). Growing capacity wakes queued waiters
// in FIFO order up to the new limit; shrinking lets in-flight holders drain.
void acc_sem_set_capacity(AccSemaphore *sem, uint32_t new_cap) ACC_NOEXCEPT;

uint32_t acc_sem_capacity(const AccSemaphore *sem) ACC_NOEXCEPT;
uint32_t acc_sem_holders(const AccSemaphore *sem) ACC_NOEXCEPT;
uint64_t acc_sem_queue_length(const AccSemaphore *sem) ACC_NOEXCEPT;
uint64_t acc_sem_queue_delay_us(const AccSemaphore *sem) ACC_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef ACC_NOEXCEPT
#endif
