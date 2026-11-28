#include "esp_log.h"
#include "board.h"
#include "game.h"

void app_main(void)
{
    ESP_LOGI("main", "Mosaico Kayak Race starting");
    ESP_ERROR_CHECK(board_init());
    game_run();
}
