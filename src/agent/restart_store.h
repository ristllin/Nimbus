#pragma once

// Engine 2 only (lane E2-Z58 item 3; defined in orchestrator_plain.cpp): a planned restart stores turns held in RAM
// first. Every software restart passes a shutdown handler (esp_register_shutdown_handler, registered in begin());
// when turns are held and the card answers it asks the poll task to store them through its staged-work slot
// (asked and run here, from main.cpp's stagedWorkPending and stagedWorkRun) and waits at most 5 s in all.
namespace agent::orchestrator {
bool restartStoreAsked();
void restartStoreRun();
}  // namespace agent::orchestrator
