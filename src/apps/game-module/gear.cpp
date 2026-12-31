#include "gear.hpp"

void Gear::OnFixedTick(float)
{
    Owner().SetAngularVelocity(Owner().WorldRotation() * axis * speed);
}

SHARD_REGISTER_SCRIPT(Gear)