#include "app_state.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"

static app_state_t s_state;
static SemaphoreHandle_t s_mtx;

void app_state_init(void) { s_mtx = xSemaphoreCreateMutex(); }

app_state_t *app_state_lock(void)
{
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    return &s_state;
}

void app_state_unlock(void) { xSemaphoreGive(s_mtx); }

void app_state_get(app_state_t *out)
{
    *out = *app_state_lock();
    app_state_unlock();
}

uint32_t app_millis(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
