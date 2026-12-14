#include "vb_diag.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "vb_diag";
static const char *NVS_NS = "vb_diag";

static vb_reset_code_t s_reset_code = VB_RESET_UNKNOWN;
static uint16_t s_boots;
static uint16_t s_wdt;
static uint16_t s_panic;
static uint16_t s_brownout;
static uint16_t s_sw;

static vb_reset_code_t map_reset_reason(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:
        return VB_RESET_POWER_ON;
    case ESP_RST_EXT:
        return VB_RESET_EXTERNAL;
    case ESP_RST_SW:
        return VB_RESET_SOFTWARE;
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP:
        return VB_RESET_PANIC;
    case ESP_RST_INT_WDT:
        return VB_RESET_INT_WDT;
    case ESP_RST_TASK_WDT:
        return VB_RESET_TASK_WDT;
    case ESP_RST_WDT:
        return VB_RESET_OTHER_WDT;
    case ESP_RST_DEEPSLEEP:
        return VB_RESET_DEEP_SLEEP;
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
        return VB_RESET_BROWNOUT;
    case ESP_RST_UNKNOWN:
        return VB_RESET_UNKNOWN;
    default:
        return VB_RESET_OTHER;
    }
}

const char *vb_diag_reset_name(uint8_t code)
{
    switch (code) {
    case VB_RESET_POWER_ON:
        return "power-on";
    case VB_RESET_EXTERNAL:
        return "external";
    case VB_RESET_SOFTWARE:
        return "software";
    case VB_RESET_PANIC:
        return "panic";
    case VB_RESET_INT_WDT:
        return "interrupt-wdt";
    case VB_RESET_TASK_WDT:
        return "task-wdt";
    case VB_RESET_OTHER_WDT:
        return "other-wdt";
    case VB_RESET_DEEP_SLEEP:
        return "deep-sleep";
    case VB_RESET_BROWNOUT:
        return "brownout";
    case VB_RESET_OTHER:
        return "other";
    default:
        return "unknown";
    }
}

static esp_err_t open_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* The partition is full or has a different layout. The counters are not important data. */
        ESP_LOGW(TAG, "NVS needs an erase (%s)", esp_err_to_name(err));
        if (nvs_flash_erase() == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    return err;
}

static uint16_t bump(nvs_handle_t h, const char *key, bool increment)
{
    uint16_t v = 0;
    if (nvs_get_u16(h, key, &v) != ESP_OK) {
        v = 0;
    }
    if (increment && v < UINT16_MAX) {
        v++;
        esp_err_t err = nvs_set_u16(h, key, v);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs_set_u16(%s): %s", key, esp_err_to_name(err));
        }
    }
    return v;
}

void vb_diag_init(void)
{
    s_reset_code = map_reset_reason(esp_reset_reason());

    /* NimBLE and the PHY calibration also use NVS, thus the init must occur before BLE starts. */
    esp_err_t err = open_nvs();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS is not available (%s), the reset counters stay at 0", esp_err_to_name(err));
        return;
    }

    nvs_handle_t h;
    err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(err));
        return;
    }

    const vb_reset_code_t rc = s_reset_code;
    s_boots = bump(h, "boots", true);
    s_wdt = bump(h, "wdt", rc == VB_RESET_INT_WDT || rc == VB_RESET_TASK_WDT || rc == VB_RESET_OTHER_WDT);
    s_panic = bump(h, "panic", rc == VB_RESET_PANIC);
    s_brownout = bump(h, "brownout", rc == VB_RESET_BROWNOUT);
    s_sw = bump(h, "sw", rc == VB_RESET_SOFTWARE);

    /* A commit is one small NVS write. With some power cycles each day, the flash wear is not important. */
    err = nvs_commit(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_commit: %s", esp_err_to_name(err));
    }
    nvs_close(h);
}

vb_reset_code_t vb_diag_reset_code(void)
{
    return s_reset_code;
}

void vb_diag_fill_status(vb_status_t *st)
{
    st->reset_code = (uint8_t)s_reset_code;
    st->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000LL);
    st->boot_count = s_boots;
    st->wdt_resets = s_wdt;
    st->panic_resets = s_panic;
    st->brownout_resets = s_brownout;
    st->sw_resets = s_sw;
}
