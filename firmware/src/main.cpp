#include <Arduino.h>
#include <esp_task_wdt.h>
#include "cyd_config.h"
#include "app_state.h"
#include "board/board_hal.h"
#include "touch/touch_hal.h"
#include "ui/ui_task.h"
#include "net/net_task.h"

// Global RTOS primitives & shared state
SemaphoreHandle_t g_spi_bus_mutex = nullptr;
SemaphoreHandle_t g_state_mutex   = nullptr;
SemaphoreHandle_t g_art_mutex     = nullptr;
QueueHandle_t     g_cmd_queue     = nullptr;
QueueHandle_t     g_touch_queue   = nullptr;

AppState g_app_state{};
uint16_t g_album_art[ART_SIZE * ART_SIZE];
uint8_t  g_pin_thumb[PIN_THUMB_BYTES];
volatile bool g_album_art_ready = false;
volatile bool g_pin_thumb_ready = false;
volatile uint8_t g_active_page  = PAGE_HOME;
volatile bool g_portal_requested = false;

volatile uint32_t g_ui_heartbeat_ms    = 0;
volatile uint32_t g_net_heartbeat_ms   = 0;
volatile uint32_t g_touch_heartbeat_ms = 0;

volatile uint32_t g_hold_vol_until_ms  = 0;
volatile uint32_t g_hold_brt_until_ms  = 0;
volatile uint32_t g_hold_seek_until_ms = 0;
volatile uint32_t g_hold_mic_until_ms  = 0;
volatile uint32_t g_hold_spk_until_ms  = 0;
volatile uint32_t g_hold_play_until_ms = 0;

void setup() {
    Serial.setRxBufferSize(USB_RX_BUF_SIZE);
    Serial.begin(USB_LINK_BAUD);
    Serial.printf("\n# [CYD-Desk] v%s (%s) boot baud=%u\n", CYD_FW_VERSION, CYD_HW_REVISION, (unsigned)USB_LINK_BAUD);

    // Initialize queues before tasks start
    g_cmd_queue   = xQueueCreate(12, sizeof(NetCmd));
    g_touch_queue = xQueueCreate(16, sizeof(TouchEvent));

    // Seed default timer preset (25m)
    g_app_state.timer_preset = 25 * 60;
    g_app_state.timer_left   = 25 * 60;
    g_app_state.pc_bright    = -1;

    board_init();
    Serial.printf("# [CYD-Desk] Reset=%s Crashes=%lu FreeHeap=%lu Largest=%lu\n",
                  board_get_reset_reason_str(),
                  (unsigned long)board_get_crash_count(),
                  (unsigned long)board_get_free_heap(),
                  (unsigned long)board_get_largest_free_block());

    // Hardware Task Watchdog (resets MCU if either Core 0 net or Core 1 UI hangs)
    esp_task_wdt_init(WDT_TIMEOUT_S, true);

    ui_init_display();
    touch_hal_init();

    uint32_t boot_ms = millis();
    g_ui_heartbeat_ms = boot_ms;
    g_net_heartbeat_ms = boot_ms;
    g_touch_heartbeat_ms = boot_ms;

    // Start pinned dual-core RTOS tasks
    touch_hal_start_task(); // Core 1, prio 5 (100 Hz SPI touch)
    ui_task_start();        // Core 1, prio 4 (sole TFT_eSPI owner)
    net_task_start();       // Core 0, prio 3 (USB + Wi-Fi + HTTP + ETag + Portal)
}

static inline bool hb_stalled(volatile uint32_t *hb_ptr, uint32_t stall_ms) {
    uint32_t hb = __atomic_load_n(hb_ptr, __ATOMIC_ACQUIRE);
    uint32_t now = millis();
    return (int32_t)(now - hb) > (int32_t)stall_ms;
}

void loop() {
    // Software RTOS supervisor: complements hardware esp_task_wdt.
    // Reboots cleanly if any task stalls > SUPERVISOR_STALL_MS or heap stays critically low.
    // Reads heartbeat BEFORE millis() and uses signed wrap-safe diff so preemption by
    // higher-priority tasks (touch=5, ui=4, net=3) can never underflow to a false reboot.
    static uint32_t low_heap_since = 0;
    uint32_t now = millis();
    if (now > 15000u) {
        if (hb_stalled(&g_ui_heartbeat_ms, SUPERVISOR_STALL_MS)) {
            Serial.println("# [SUPERVISOR] UI task stalled; rebooting");
            Serial.flush();
            esp_restart();
        }
        if (hb_stalled(&g_net_heartbeat_ms, SUPERVISOR_STALL_MS)) {
            Serial.println("# [SUPERVISOR] NET task stalled; rebooting");
            Serial.flush();
            esp_restart();
        }
        if (hb_stalled(&g_touch_heartbeat_ms, SUPERVISOR_STALL_MS)) {
            Serial.println("# [SUPERVISOR] TOUCH task stalled; rebooting");
            Serial.flush();
            esp_restart();
        }
        if (board_get_free_heap() < HEAP_PANIC_FLOOR_B) {
            if (low_heap_since == 0) low_heap_since = now;
            else if ((int32_t)(now - low_heap_since) >= 10000) {
                Serial.println("# [SUPERVISOR] Low heap sustained; rebooting");
                Serial.flush();
                esp_restart();
            }
        } else {
            low_heap_since = 0;
        }
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
}
