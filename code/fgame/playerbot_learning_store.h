#pragma once
#include "playerbot_combat_model.h"
#include <filesystem>

namespace BotLearn
{
    // All names are internal. No administrator-supplied path reaches the filesystem.
    class Store
    {
        std::filesystem::path root;
        std::string           prefix;
        uint64_t              rules, quota;
        int                   slot       = -1;
        uint64_t              generation = 0;
        std::string           Read(std::string name) const;
        bool                  Write(std::string name, std::string_view data) const;
        bool                  LoadSlot(int index, Model& model) const;

    public:
        Store(std::filesystem::path directory, uint64_t key, uint64_t bytes);
        bool Fits(uint64_t bytes) const;
        bool Load(Model& model, bool *invalid = nullptr);
        bool Previous(Model& model) const;
        bool Publish(Model& model);
        bool Export(const Model& model) const;
        bool Import(Model& model) const;
        bool Frozen() const;
        bool Freeze(bool value) const;
    };
} // namespace BotLearn
