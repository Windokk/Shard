#pragma once

#include <shard/game.hpp>

class Spaceship : public Shard::Script {
public:
    void OnPlay() override;
    void OnTick(float deltaTime) override;
    void OnFixedTick(float fixedDeltaTime) override;
    void OnLateTick(float deltaTime) override;

    SHARD_FIELD(float, moveSpeed, Range(0.f, 200.f), Tooltip("Units per second at full throttle")) = 6.19f;
    SHARD_FIELD(float, dashDistance, Tooltip("Units covered by a dash")) = 10.f;
    SHARD_FIELD(float, dashDuration, Tooltip("Seconds")) = 0.2f;
    SHARD_FIELD(float, dashCooldown, Tooltip("Seconds between the starts of two dashes")) = 1.f;

    SHARD_FIELD(float, pitchSpeed, Tooltip("Degrees per second at a full stick")) = 90.f;
    SHARD_FIELD(float, yawSpeed, Tooltip("Degrees per second at a full stick")) = 90.f;
    SHARD_FIELD(float, rollSpeed, Tooltip("Degrees per second at a full stick")) = 120.f;
    SHARD_FIELD(bool, invertPitch, Tooltip("Pushing the stick up points the nose down")) = false;
    SHARD_FIELD(bool, allowReverse, Tooltip("Pulling the throttle stick back flies backward; otherwise it only stops the ship")) = false;
    SHARD_FIELD(float, stickDeadZone) = 0.125f;
    SHARD_FIELD(float, collisionRadius, Tooltip("Radius of the sphere collider the script adds when the ship has no physics body of its own")) = 1.f;
    SHARD_FIELD(float, modelYawOffset, Range(-180.f, 180.f), Tooltip("Degrees about Y that turn the model's nose onto the flight direction (-Z). 90 for a nose along +X, 180 for a nose along +Z, 0 if it already looks down -Z")) = 90.f;
    SHARD_FIELD(bool, throttleStickStaysPut, Tooltip("The throttle stick does not spring back (an RC radio): its bottom is zero throttle and its top is full throttle")) = false;

    SHARD_FIELD(float, acceleration, Range(0.1f, 20.f), Tooltip("How fast the velocity catches up with the throttle, per second. Low = heavy ship that keeps drifting")) = 1.2f;
    SHARD_FIELD(float, turnResponsiveness, Range(0.1f, 20.f), Tooltip("How fast the turn rates catch up with the sticks, per second. Low = the ship keeps spinning after the stick is released")) = 3.f;
    SHARD_FIELD(float, cameraPositionLag, Range(0.1f, 50.f), Tooltip("How fast the camera pivot catches up with the ship's position, per second. Low = more lag")) = 6.f;
    SHARD_FIELD(float, cameraRotationLag, Range(0.1f, 50.f), Tooltip("How fast the camera pivot catches up with the ship's orientation, per second. Low = more lag")) = 3.f;

    SHARD_FIELD(Shard::Actor, cameraPivot, Tooltip("Optional: follows the ship (its position and its actual orientation, model included) with lag, parent the camera to it"));

private:
    struct Inputs {
        float throttle = 0.f;   // -1 to 1
        float yaw = 0.f;        // -1 (left) to 1 (right)
        float pitch = 0.f;      // -1 (down) to 1 (up)
        float roll = 0.f;       // -1 (left) to 1 (right)
    };

    Inputs ReadInputs() const;
    Shard::Quat ModelOffset() const { return Shard::AxisAngle({ 0.f, 1.f, 0.f }, Shard::Radians(modelYawOffset)); }
    Shard::Vec3 FlightForward() const { Shard::Pose frame; frame.rotation = m_Frame; return frame.Forward(); }

    Shard::Quat m_Frame{ 0.f, 0.f, 0.f, 1.f };  // the flight orientation, nose down -Z; the actor shows it turned by ModelOffset

    float m_Clock = 0.f;
    bool m_Dashing = false;
    float m_DashEndTime = 0.f;
    float m_LastDashTime = 0.f;
    bool m_DashQueued = false;      // a press seen by OnTick, consumed by the next fixed step
    bool m_DashHeld = false;        // the trigger is an axis: the press is its crossing of one half
    Shard::Vec3 m_Velocity{ 0.f, 0.f, 0.f };    // world, units per second
    Shard::Vec3 m_AngularRates{ 0.f, 0.f, 0.f };// pitch, yaw, roll as stick-scaled degrees per second
    Shard::Vec3 m_Position{ 0.f, 0.f, 0.f };           // the position after the last physics step
    Shard::Vec3 m_PreviousPosition{ 0.f, 0.f, 0.f };
    Shard::Quat m_PreviousFrame{ 0.f, 0.f, 0.f, 1.f };
    Shard::Vec3 m_CameraPosition{ 0.f, 0.f, 0.f };
    Shard::Quat m_CameraRotation{ 0.f, 0.f, 0.f, 1.f };
    bool m_CameraSnap = true;
};
