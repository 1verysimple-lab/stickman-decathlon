#include "esp_log.h"
#include "board.h"
#include "app.h"

void app_main(void)
{
    ESP_LOGI("main", "Stickman Decathlon starting");
    ESP_ERROR_CHECK(board_init());
    app_run();
}
