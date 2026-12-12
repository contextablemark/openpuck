/* See spike_soak.h. Compiled to nothing without CONFIG_OPENBOT_SPIKE_SOAK. */
#include "sdkconfig.h"

#if CONFIG_OPENBOT_SPIKE_SOAK

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "dg_agent.h"
#include "session_ctl.h"
#include "spike_soak.h"

static const char *TAG = "spike_soak";

#define READY_TIMEOUT_MS 20000
#define STOP_TIMEOUT_MS  180000
#define NUDGE_DELAY_MS   1500
#define RESTART_WAIT_MS  1500
#define START_ATTEMPTS   3
#define NUDGE_TEXT       "Tell me a five-sentence story about a lighthouse keeper."

static spike_soak_hook_t s_before_start;
static spike_soak_hook_t s_on_ready;
static TaskHandle_t s_task;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void spike_soak_set_hooks(spike_soak_hook_t before_start, spike_soak_hook_t on_ready)
{
    s_before_start = before_start;
    s_on_ready = on_ready;
}

static void soak_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(2000));
    while (session_ctl_is_running() || session_ctl_is_busy()) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    /* session_ctl drops requests inside its post-stop cooldown; wait it out. */
    vTaskDelay(pdMS_TO_TICKS((uint32_t)CONFIG_OPENBOT_SOAK_GAP_S * 1000u));

    const uint32_t t_begin = now_ms();
    const uint32_t budget_ms = (uint32_t)CONFIG_OPENBOT_SOAK_MINUTES * 60u * 1000u;
    uint32_t cycle = 0;

    while (now_ms() - t_begin < budget_ms) {
        cycle++;
        const uint32_t t0 = now_ms();

        ESP_LOGI(TAG, "EVT soak cycle=%u start", (unsigned)cycle);
        if (s_before_start) s_before_start(cycle);
        session_ctl_request_start();

        /* A request can be dropped (busy/cooldown in session_ctl.c): re-issue it. */
        int attempts = 1;
        uint32_t t_req = now_ms();
        bool ready = false;
        while (now_ms() - t0 < READY_TIMEOUT_MS) {
            if (dg_agent_is_ready()) {
                ready = true;
                break;
            }
            if (attempts < START_ATTEMPTS && !session_ctl_is_running() &&
                now_ms() - t_req >= RESTART_WAIT_MS) {
                attempts++;
                ESP_LOGI(TAG, "EVT soak cycle=%u restart_request n=%d", (unsigned)cycle, attempts);
                session_ctl_request_start();
                t_req = now_ms();
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (ready) {
            ESP_LOGI(TAG, "EVT soak cycle=%u ready t=%u", (unsigned)cycle, (unsigned)(now_ms() - t0));
            if (s_on_ready) s_on_ready(cycle);
        } else {
            ESP_LOGI(TAG, "EVT soak cycle=%u notready t=%u", (unsigned)cycle, (unsigned)(now_ms() - t0));
            session_ctl_request_stop();
        }

        if (ready) {
            vTaskDelay(pdMS_TO_TICKS(NUDGE_DELAY_MS));
            dg_agent_nudge(NUDGE_TEXT);
        }

        const uint32_t t_wait = now_ms();
        bool stop_sent = false;
        while (session_ctl_is_running()) {
            if (!stop_sent && now_ms() - t_wait > STOP_TIMEOUT_MS) {
                session_ctl_request_stop();
                stop_sent = true;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        ESP_LOGI(TAG, "EVT soak cycle=%u stopped t=%u", (unsigned)cycle, (unsigned)(now_ms() - t0));
        vTaskDelay(pdMS_TO_TICKS((uint32_t)CONFIG_OPENBOT_SOAK_GAP_S * 1000u));
    }

    ESP_LOGI(TAG, "EVT soak stack hwm=%u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    ESP_LOGI(TAG, "EVT soak done cycles=%u", (unsigned)cycle);
    s_task = NULL;
    vTaskDelete(NULL);
}

void spike_soak_start(void)
{
    if (s_task) return;
    if (xTaskCreatePinnedToCore(soak_task, "spike_soak", 4096, NULL, 2, &s_task, 0) != pdPASS) {
        s_task = NULL;
        ESP_LOGE(TAG, "EVT soak failed to start");
    }
}

#endif /* CONFIG_OPENBOT_SPIKE_SOAK */
