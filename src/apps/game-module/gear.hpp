#pragma once

#include <shard/game.hpp>

class Gear : public Shard::Script {
public:
    void OnFixedTick(float fixedDeltaTime) override;

    SHARD_FIELD(float, speed) = 10.0f;
    SHARD_FIELD(Shard::Vec3, axis) = {0, 1, 0};

private:
};
