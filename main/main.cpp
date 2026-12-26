// Wires the panel together: the display and touch (Waveshare BSP + esp_lvgl_adapter), the core
// task that owns the App, and two queues between them: commands in (UI -> core) and updates out
// (core -> UI). An LVGL timer drains the updates and finished artwork on the GUI task.
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <variant>

#include "app/app.hpp"
#include "app/log.hpp"
#include "backend/ma_client.hpp"
#include "backend/mock_backend.hpp"
#include "board.hpp"
#include "board_art.hpp"
#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "esp_lv_adapter.h"
#include "ui/ui.hpp"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include "esp_task_wdt.h"
#include "sdkconfig.h"

namespace {

// Every ESP-IDF log line also goes to Settings → Logs. Small buffer: this runs on whichever task
// logs, some with small stacks; longer lines are cut there (the serial console still has them).
vprintf_like_t g_console_vprintf = nullptr;
int keep_log_line(const char* fmt, va_list args) {
    char line[128];
    va_list copy;
    va_copy(copy, args);
    std::vsnprintf(line, sizeof line, fmt, copy);
    va_end(copy);
    app::log::add(line);
    return g_console_vprintf(fmt, args);
}

constexpr const char* TAG = "panel";
using Job = std::function<void()>;

QueueHandle_t g_jobs;     // Job*: commands, socket data, anything that must run on the core task
QueueHandle_t g_updates;  // app::Update*: drained by the UI

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

// A full queue waits instead of dropping: a lost job is a lost server reply or tap. Bounded, so
// the core and UI tasks waiting on each other's full queue can never deadlock.
constexpr TickType_t kQueueWait = pdMS_TO_TICKS(2000);

void post_job(Job fn) {
    auto* job = new Job(std::move(fn));
    if (xQueueSend(g_jobs, &job, kQueueWait) != pdTRUE) {
        ESP_LOGE(TAG, "core queue full, job dropped");
        delete job;
    }
}

void publish(app::Update u) {
    auto* item = new app::Update(std::move(u));
    if (xQueueSend(g_updates, &item, kQueueWait) != pdTRUE) {
        ESP_LOGW(TAG, "UI queue full, update dropped");
        delete item;
    }
}

class NvsSettings : public app::Settings {
public:
    NvsSettings() { ESP_ERROR_CHECK(nvs_open("panel", NVS_READWRITE, &h_)); }

    std::string get(const std::string& key, const std::string& fallback = "") override {
        size_t len = 0;
        if (nvs_get_str(h_, key.c_str(), nullptr, &len) != ESP_OK || len == 0) return fallback;
        std::string v(len, '\0');
        if (nvs_get_str(h_, key.c_str(), v.data(), &len) != ESP_OK) return fallback;
        v.resize(len - 1);  // drop the terminating NUL
        return v;
    }
    void set(const std::string& key, const std::string& value) override {
        if (nvs_set_str(h_, key.c_str(), value.c_str()) == ESP_OK) dirty_ = true;
        else ESP_LOGE(TAG, "could not save setting %s", key.c_str());
    }
    // One flash commit per core job, not per key (one display change sets seven keys).
    void flush() {
        if (dirty_) nvs_commit(h_);
        dirty_ = false;
    }
    void erase_all() override {
        nvs_erase_all(h_);
        nvs_commit(h_);
    }

private:
    nvs_handle_t h_{};
    bool dirty_ = false;
};

std::atomic<app::App*> g_app{nullptr};  // set by the core task once the App exists; used only there

void core_task(void*) {
    static NvsSettings settings;
    static board::BoardPlatform platform(post_job);
#if CONFIG_PANEL_BACKEND_MA
    // Development shortcut: a URL in menuconfig skips first-time setup.
    if (settings.get("server_url").empty() && CONFIG_PANEL_MA_URL[0]) {
        settings.set("server_url", CONFIG_PANEL_MA_URL);
        settings.set("token", CONFIG_PANEL_MA_TOKEN);
        settings.set("setup_done", "1");
    }
    static ma::Client backend("", "", settings.get("server_id"), post_job);  // App configures it
#else
    static backend::MockBackend backend;
#endif
    static app::App app(backend, settings, platform, publish);
    g_app = &app;
    app.start();
    for (;;) {
        Job* job = nullptr;
        // Short wait keeps tick() (debounce, mock latency) at ~10 ms resolution.
        while (xQueueReceive(g_jobs, &job, pdMS_TO_TICKS(10)) == pdTRUE) {
            (*job)();
            delete job;
            app.tick(now_ms());
            settings.flush();
        }
        app.tick(now_ms());
        settings.flush();
    }
}

// GUI task (LVGL timer, lock held): hand every update and finished image to the UI.
void drain_updates(lv_timer_t*) {
    // The LVGL task is watched: if it stops running its timers for 5 s, the task watchdog panics
    // and writes a core dump with every task's stack (a hung screen is otherwise silent).
    static bool watched = esp_task_wdt_add(nullptr) == ESP_OK;
    if (watched) esp_task_wdt_reset();
    // After an update: a minute of the UI running is proof enough; otherwise the bootloader goes
    // back to the previous version on the next start.
    static bool confirmed = false;
    if (!confirmed && esp_timer_get_time() > 60'000'000) {
        confirmed = true;
        esp_ota_mark_app_valid_cancel_rollback();
    }
    app::Update* u = nullptr;
    while (xQueueReceive(g_updates, &u, 0) == pdTRUE) {
        ui::apply(std::move(*u));
        delete u;
    }
    board::art_drain();
}

// bsp_display_start_with_config with a taller draw strip. The BSP draws 25-row strips: a full
// screen took 32 strips at ~50 ms. 56-row strips (buffer_height 100 in the panel's portrait
// rows; 140 KB internal RAM) brought it to ~38 ms and a scroll frame from ~45 to ~33 ms on the
// device. PSRAM strips were slower (~80 ms); taller internal ones left too little RAM for Wi-Fi.
bool start_display(bsp_display_cfg_t& cfg) {
    if (esp_lv_adapter_init(&cfg.lv_adapter_cfg) != ESP_OK || bsp_display_brightness_init() != ESP_OK) return false;
    esp_lcd_panel_handle_t panel = nullptr;
    esp_lcd_panel_io_handle_t io = nullptr;
    if (bsp_display_new(nullptr, &panel, &io) != ESP_OK) return false;
    esp_lv_adapter_display_config_t d{};
    d.panel = panel;
    d.panel_io = io;
    d.profile.interface = ESP_LV_ADAPTER_PANEL_IF_MIPI_DSI;
    d.profile.rotation = cfg.rotation;
    d.profile.hor_res = BSP_LCD_H_RES;
    d.profile.ver_res = BSP_LCD_V_RES;
    d.profile.buffer_height = 100;
    d.tear_avoid_mode = cfg.tear_avoid_mode;
    lv_display_t* disp = esp_lv_adapter_register_display(&d);
    esp_lcd_touch_handle_t touch = nullptr;
    if (!disp || bsp_touch_new(&cfg, &touch) != ESP_OK) return false;
    esp_lv_adapter_touch_config_t t = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, touch);
    if (!esp_lv_adapter_register_touch(&t)) return false;
    return esp_lv_adapter_start() == ESP_OK;
}

void start_ui() {
    bsp_display_cfg_t cfg{};
    cfg.lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    // The UI is built and rebuilt on the LVGL task (screens, the QR code, text layout): the default
    // 8 KB overflowed on the sign-in screen. Internal RAM, for speed.
    cfg.lv_adapter_cfg.task_stack_size = 32 * 1024;
    // The 10.1" panel is 800×1280 portrait: rotate to 1280×800 landscape; menuconfig picks 90° or
    // 270° to match how the panel hangs (270° is upright on the Waveshare board).
    // The adapter rotates the image in hardware (LVGL itself stays at 0°), so touch arrives in the
    // panel's portrait coordinates and is turned here: the GT911 driver mirrors, then swaps x/y.
    // Measured on the device at 270°: x = 1280 − raw y, y = raw x.
    cfg.touch_flags.swap_xy = 1;
#if CONFIG_PANEL_ROTATION_270
    cfg.rotation = ESP_LV_ADAPTER_ROTATE_270;
    cfg.touch_flags.mirror_y = 1;
#else
    cfg.rotation = ESP_LV_ADAPTER_ROTATE_90;
    cfg.touch_flags.mirror_x = 1;
#endif
    cfg.tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL;
    if (!start_display(cfg)) {
        ESP_LOGE(TAG, "display did not start");
        return;
    }
    board::backlight_ready();  // the brightness the core already asked for (from settings)
    board::art_start();
    // Wait for the LVGL task to let go (the BSP passes this to esp_lv_adapter_lock, where -1 waits
    // forever and 0 does not wait at all). The UI must never be built without the lock.
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        ESP_LOGE(TAG, "could not take the LVGL lock");
        return;
    }
    // 8 MB: the 32 MB PSRAM also holds three frame buffers (~6 MB), the code (XIP) and every MA
    // reply; 24 MB filled it once songs had covers (2.11) and a failed allocation aborts.
    ui::set_art_loader([](ui::ArtRequest r, auto done) { board::art_load(std::move(r), std::move(done)); }, 8u << 20);
    ui::start([](app::Command c) { post_job([c = std::move(c)]() mutable { g_app.load()->handle(std::move(c)); }); });
    lv_timer_create(drain_updates, 10, nullptr);
    esp_lv_adapter_unlock();
}

}  // namespace

// Music Assistant replies become thousands of small cJSON nodes (a search is ~1 MB of JSON). In the
// small internal RAM they starved the Wi-Fi link's DMA buffers; PSRAM has room.
void* json_alloc(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

extern "C" void app_main() {
    g_console_vprintf = esp_log_set_vprintf(keep_log_line);
    cJSON_Hooks hooks{json_alloc, free};
    cJSON_InitHooks(&hooks);
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    g_jobs = xQueueCreate(64, sizeof(Job*));
    g_updates = xQueueCreate(64, sizeof(app::Update*));
    xTaskCreate(core_task, "core", 12 * 1024, nullptr, 5, nullptr);
    while (!g_app) vTaskDelay(pdMS_TO_TICKS(5));  // the UI's first screen already sends commands
    start_ui();
}
