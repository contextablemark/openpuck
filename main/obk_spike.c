/* See obk_spike.h. Compiled to nothing without CONFIG_OPENBOT_SPIKE_DUAL. */
#include "sdkconfig.h"

#if CONFIG_OPENBOT_SPIKE_DUAL

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "obk_client.h"
#include "session_ctl.h"
#include "spike_soak.h"

static const char *TAG = "obk_spike";

#define SAMPLE_US        10000
#define HOOK_BEFORE      (1u << 0)
#define HOOK_READY       (1u << 1)
#define RUN_LIMIT_MS     90000
#define COLLIDE_CAP_MS   300000
#define MIDTURN_WAIT_MS  3000
#define MIDTURN_POLL_MS  5000
#define COLLIDE_WAIT_MS  400
#define COLLIDE_POLL_MS  2000
#define STALE_MS_COLLIDE 500
#define STALE_MS_MIDTURN 1500

typedef struct {
    obk_send_t send;
    esp_err_t send_err;
    obk_list_t list;
    char outcome[16];
    int polls;
} cycle_result_t;

static TaskHandle_t s_task;
static volatile uint32_t s_cycle;
static uint32_t s_boot_random;
static char s_conv[64];
static cycle_result_t *s_res;
static volatile uint32_t s_before_ms, s_ready_ms;

static esp_timer_handle_t s_timer;
static volatile uint32_t s_dma_min;
static volatile uint32_t s_int_min;
static uint32_t s_win_t0;
static uint32_t s_win_cycle;
static const char *s_win_what;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Reads two counters and nothing else: no allocation, no logging. */
static void sample_cb(void *arg)
{
    (void)arg;
    uint32_t dma = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
    uint32_t internal = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (dma < s_dma_min) s_dma_min = dma;
    if (internal < s_int_min) s_int_min = internal;
}

static void win_open(uint32_t cycle, const char *what)
{
#if CONFIG_OPENBOT_ONE_AT_A_TIME
    while (session_ctl_is_running() || session_ctl_is_busy()) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
#endif
    s_dma_min = UINT32_MAX;
    s_int_min = UINT32_MAX;
    sample_cb(NULL); /* so a window shorter than one tick has real minima */
    s_win_cycle = cycle;
    s_win_what = what;
    ESP_LOGI(TAG, "EVT obk window open cycle=%u what=%s", (unsigned)cycle, what);
    s_win_t0 = now_ms();
    esp_timer_start_periodic(s_timer, SAMPLE_US);
}

static void win_close(int http)
{
    esp_timer_stop(s_timer);
    uint32_t ms = now_ms() - s_win_t0;
    ESP_LOGI(TAG, "EVT obk window close cycle=%u what=%s ms=%u http=%d dmamin=%u intmin=%u",
             (unsigned)s_win_cycle, s_win_what, (unsigned)ms, http,
             (unsigned)s_dma_min, (unsigned)s_int_min);
}

static void ensure_conversation(uint32_t cycle)
{
    if (s_conv[0] != '\0') return;
    /* A configured id is used as is: create always makes a NEW conversation. */
    if (sizeof(CONFIG_OPENBOT_CONVERSATION_ID) > 1) {
        strlcpy(s_conv, CONFIG_OPENBOT_CONVERSATION_ID, sizeof(s_conv));
        return;
    }
    char id[64] = "";
    win_open(cycle, "create");
    esp_err_t err = obk_create_conversation(CONFIG_OPENBOT_BOT_ID, id);
    win_close(err == ESP_OK ? 201 : -1);
    if (err == ESP_OK) {
        strlcpy(s_conv, id, sizeof(s_conv));
    } else {
        ESP_LOGW(TAG, "create failed: %s", esp_err_to_name(err));
    }
}

static int step_http(esp_err_t err, int http)
{
    return (err == ESP_OK || err == ESP_FAIL) ? http : -1;
}

static void do_send(uint32_t cycle, const char *msg_id, cycle_result_t *r)
{
    char text[80];
    snprintf(text, sizeof(text), "Reply with just the word ok. (puck spike, cycle %u)", (unsigned)cycle);
    memset(&r->send, 0, sizeof(r->send));
    win_open(cycle, "send");
    r->send_err = obk_send_message(s_conv, CONFIG_OPENBOT_BOT_ID, msg_id, text, &r->send);
    win_close(step_http(r->send_err, r->send.http));
}

static bool poll_once(uint32_t cycle, const char *run_id, cycle_result_t *r)
{
    obk_run_t run;
    memset(&run, 0, sizeof(run));
    win_open(cycle, "run");
    esp_err_t err = obk_get_run(s_conv, run_id, &run);
    win_close(step_http(err, run.http));
    r->polls++;
    if (err == ESP_OK && run.found && run.outcome[0] != '\0') {
        strlcpy(r->outcome, run.outcome, sizeof(r->outcome));
        return true;
    }
    return false;
}

static void do_list(uint32_t cycle, const char *msg_id, cycle_result_t *r)
{
    memset(&r->list, 0, sizeof(r->list));
    win_open(cycle, "list");
    esp_err_t err = obk_list_after(s_conv, CONFIG_OPENBOT_BOT_ID, msg_id, &r->list);
    win_close(step_http(err, r->list.http));
}

static void log_cycle(uint32_t cycle, uint32_t t0, const cycle_result_t *r)
{
    ESP_LOGI(TAG, "EVT obk cycle=%u send=%d queued=%d run=%s polls=%d outcome=%s reply_len=%u total_ms=%u",
             (unsigned)cycle, r->send.http, r->send.queued ? 1 : 0,
             r->send.run_id[0] != '\0' ? r->send.run_id : "-", r->polls,
             r->outcome[0] != '\0' ? r->outcome : "-",
             (unsigned)r->list.reply_len, (unsigned)(now_ms() - t0));
    ESP_LOGI(TAG, "EVT obk stack hwm=%u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static bool sent_ok(const cycle_result_t *r)
{
    return r->send_err == ESP_OK && r->send.run_id[0] != '\0';
}

#if CONFIG_OPENBOT_DUAL_ARM_MIDTURN
static void arm_midturn(uint32_t cycle, const char *msg_id)
{
    cycle_result_t *r = s_res;
    memset(r, 0, sizeof(*r));
    const uint32_t t0 = now_ms();

    vTaskDelay(pdMS_TO_TICKS(MIDTURN_WAIT_MS));
    obk_client_close();
    do_send(cycle, msg_id, r);
    if (sent_ok(r)) {
        const uint32_t t_poll = now_ms();
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(MIDTURN_POLL_MS));
            if (poll_once(cycle, r->send.run_id, r) || now_ms() - t_poll >= RUN_LIMIT_MS) break;
        }
        do_list(cycle, msg_id, r);
    }
    log_cycle(cycle, t0, r);
}
#endif

#if CONFIG_OPENBOT_DUAL_ARM_COLLIDE
static void arm_collide(uint32_t cycle, const char *msg_id)
{
    cycle_result_t *r = s_res;
    memset(r, 0, sizeof(*r));
    const uint32_t t0 = now_ms();

    obk_client_close();
    vTaskDelay(pdMS_TO_TICKS(COLLIDE_WAIT_MS));
    do_send(cycle, msg_id, r);
    if (sent_ok(r)) {
        bool started = false;
        bool have_outcome = false;
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(COLLIDE_POLL_MS));
            if (poll_once(cycle, r->send.run_id, r)) have_outcome = true;
            const uint32_t el = now_ms() - t0;
            if (session_ctl_is_running()) started = true;
            bool over = started ? !session_ctl_is_running() : el >= RUN_LIMIT_MS;
            if (over && (have_outcome || el >= RUN_LIMIT_MS)) break;
            if (el >= COLLIDE_CAP_MS) break;
        }
        do_list(cycle, msg_id, r);
    }
    log_cycle(cycle, t0, r);
}
#endif

static void spike_task(void *arg)
{
    (void)arg;
    char msg_id[40];

    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
        const uint32_t cycle = s_cycle;

#if CONFIG_OPENBOT_DUAL_ARM_MIDTURN
        const bool run_arm = (bits & HOOK_READY) != 0;
#else
        const bool run_arm = (bits & HOOK_BEFORE) != 0;
#endif
        if (!run_arm) continue;

#if CONFIG_OPENBOT_DUAL_ARM_MIDTURN
        const uint32_t stale_ms = STALE_MS_MIDTURN;
        const uint32_t hook_ms = s_ready_ms;
#else
        const uint32_t stale_ms = STALE_MS_COLLIDE;
        const uint32_t hook_ms = s_before_ms;
#endif
        const uint32_t late = now_ms() - hook_ms;
#if !CONFIG_OPENBOT_ONE_AT_A_TIME
        if (late > stale_ms) {
            ESP_LOGW(TAG, "EVT obk skip cycle=%u late_ms=%u", (unsigned)cycle, (unsigned)late);
            continue;
        }
#else
        (void)late;
        (void)stale_ms;
#endif

        ensure_conversation(cycle);
        if (s_conv[0] == '\0') continue;

        snprintf(msg_id, sizeof(msg_id), "puck-spike-%08" PRIx32 "-%" PRIu32, s_boot_random, cycle);
#if CONFIG_OPENBOT_DUAL_ARM_MIDTURN
        arm_midturn(cycle, msg_id);
#else
        arm_collide(cycle, msg_id);
#endif
    }
}

static void hook_before_start(uint32_t cycle)
{
    s_before_ms = now_ms();
    s_cycle = cycle;
    if (s_task) xTaskNotify(s_task, HOOK_BEFORE, eSetBits);
}

static void hook_on_ready(uint32_t cycle)
{
    s_ready_ms = now_ms();
    s_cycle = cycle;
    if (s_task) xTaskNotify(s_task, HOOK_READY, eSetBits);
}

void obk_spike_start(void)
{
    if (s_task) return;
    s_boot_random = esp_random();
    const esp_timer_create_args_t targs = { .callback = sample_cb, .name = "obk_sample" };
    if (esp_timer_create(&targs, &s_timer) != ESP_OK) {
        ESP_LOGE(TAG, "sampler timer failed");
        return;
    }
    s_res = heap_caps_calloc(1, sizeof(*s_res), MALLOC_CAP_SPIRAM);
    if (!s_res) {
        ESP_LOGE(TAG, "no PSRAM for results");
        esp_timer_delete(s_timer);
        s_timer = NULL;
        return;
    }
    if (xTaskCreatePinnedToCoreWithCaps(spike_task, "obk_spike", 8192, NULL, 2, &s_task, 0,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        s_task = NULL;
        heap_caps_free(s_res);
        s_res = NULL;
        esp_timer_delete(s_timer);
        s_timer = NULL;
        ESP_LOGE(TAG, "task failed to start");
        return;
    }
    spike_soak_set_hooks(hook_before_start, hook_on_ready);
}

#endif /* CONFIG_OPENBOT_SPIKE_DUAL */
