#include "esp_log.h"
#include "board.h"
#include "app.h"
#include "capture.h"

void app_main(void)
{
    ESP_LOGI("main", "Stickman Decathlon starting");
    ESP_ERROR_CHECK(board_init());
    capture_init();
    app_run();
}
