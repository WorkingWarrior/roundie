#pragma once
#include <pthread.h>
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
#define portMAX_DELAY 0xffffffffU
#define portTICK_PERIOD_MS 10U
typedef pthread_mutex_t portMUX_TYPE;
typedef unsigned TickType_t;
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
/* Critical sections held by this thread: no FreeRTOS call may be made in one
 * (ESP-IDF freertos_idf.rst), and the mocks of such calls assert it is zero.
 * Weak, so every translation unit shares the one counter. */
__attribute__((weak)) _Thread_local unsigned mock_critical_depth;
#define portENTER_CRITICAL(lock) (pthread_mutex_lock(lock), mock_critical_depth++)
#define portEXIT_CRITICAL(lock) (mock_critical_depth--, pthread_mutex_unlock(lock))
