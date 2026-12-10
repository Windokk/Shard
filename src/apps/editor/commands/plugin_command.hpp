#pragma once

#include "commands.hpp"

#include <functional>
#include <string>

namespace Shard::Editor::Commands{

    // A change a plugin recorded with ShardEditorApi::undo_push
    class PluginCommand final : public Command {
        public:
            PluginCommand(std::string label, std::function<void()> undo, std::function<void()> redo, bool changesWorld)
                : name(std::move(label)), undo(std::move(undo)), redo(std::move(redo)), changesWorld(changesWorld) {}

            void Undo() override { if (undo) undo(); }
            void Redo() override { if (redo) redo(); }
            bool ChangesWorld() const override { return changesWorld; }
            const std::string& GetName() const override { return name; }

        private:
            std::string name;
            std::function<void()> undo, redo;
            bool changesWorld;
    };
}
