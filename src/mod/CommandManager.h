#pragma once

namespace my_mod {

class CommandManager {
public:
    static CommandManager& getInstance();

    bool registerCommands();

private:
    CommandManager() = default;
};

} // namespace my_mod
