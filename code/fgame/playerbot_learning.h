#pragma once
#include "playerbot_combat_record.h"

namespace BotLearn
{
    struct Model;
    const Model& Active();
    uint64_t     Rules();
    void         Frame(uint64_t rules, int time, bool collecting);
    void         Observe(const BotCapture::Window& window);
    void         Disconnect(uint64_t key);
    void         Shutdown();
    void         Command();
    bool         Frozen();
    bool         Fits(size_t bytes);
} // namespace BotLearn
