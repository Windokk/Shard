#include "freecam.hpp"

#include <cmath>

void Freecam::OnPlay()
{
    const Shard::Vec3 facing = Owner().LocalPose().Forward();
    pitch = Shard::Degrees(std::asin(Shard::Clamp(facing.y, -1.0f, 1.0f)));
    yaw = Shard::Degrees(std::atan2(-facing.x, -facing.z));

    Shard::Input::SetCursorMode(Shard::CursorMode::Disabled);
    firstFrame = true;
}

void Freecam::OnTick(float deltaTime)
{
    const float step = speed * deltaTime;

    Shard::Pose pose = Owner().LocalPose();
    const Shard::Vec3 forward = pose.Forward();
    const Shard::Vec3 right = pose.Right();
    bool moved = false;
    if (Shard::Input::IsKeyDown(Shard::Key::W)) { pose.position += forward * step; moved = true; }
    if (Shard::Input::IsKeyDown(Shard::Key::A)) { pose.position += right * -step; moved = true; }
    if (Shard::Input::IsKeyDown(Shard::Key::S)) { pose.position += forward * -step; moved = true; }
    if (Shard::Input::IsKeyDown(Shard::Key::D)) { pose.position += right * step; moved = true; }
    if (moved)
        Owner().SetLocalPose(pose);

    const Shard::Vec2 cursor = Shard::Input::CursorPosition();

    if (firstFrame)
    {
        lockedMouseX = cursor.x;
        lockedMouseY = cursor.y;
        firstFrame = false;
    }

    const double deltaX = cursor.x - lockedMouseX;
    const double deltaY = lockedMouseY - cursor.y;

    pitch += float(deltaY * mouseSensitivity);
    yaw -= float(deltaX * mouseSensitivity);

    pitch = Shard::Clamp(pitch, -89.0f, 89.0f);

    Owner().SetRotation(Shard::FromEulerDegrees(pitch, yaw, 0.f));

    Shard::Input::SetCursorPosition(lockedMouseX, lockedMouseY);
}

SHARD_REGISTER_SCRIPT(Freecam)
