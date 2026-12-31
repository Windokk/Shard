#pragma once

#include <shard/game.hpp>

// Third person character : a dynamic physics body moved through its velocity, with a camera that orbits it
class CharacterController : public Shard::Script {
public:
    void OnPlay() override;
    void OnTick(float deltaTime) override;
    void OnFixedTick(float fixedDeltaTime) override;
    void OnLateTick(float deltaTime) override;

    SHARD_FIELD(float, horizontalSpeed, Tooltip("Units per second")) = 60.0f;
    SHARD_FIELD(float, maxJumpHeight, Range(0.f, 20.f), Tooltip("How high above its take-off the character rises, in units")) = 4.0f;

    SHARD_FIELD(float, jumpSpeed, Range(0.f, 50.f), Tooltip("Upward speed at take-off, in units per second. The rise slows down to stop at the max jump height")) = 7.0f;

    SHARD_FIELD(Shard::Actor, body, Tooltip("The model turned to face where the character walks"));
    SHARD_FIELD(float, turnSpeed, Range(0.f, 50.f), Tooltip("How fast the model turns")) = 10.0f;

    // Ground

    SHARD_FIELD(float, groundSnap, Range(0.f, 2.f), Tooltip("How far the ground can drop away in one step and the character still follow it")) = 0.5f;
    SHARD_FIELD(float, maxSlope, Range(0.f, 80.f), Tooltip("The steepest ground the character stands on, in degrees")) = 50.0f;

    // Camera
    
    SHARD_FIELD(float, mouseSensitivity) = 0.1f;
    SHARD_FIELD(double, lockedMouseX, Runtime()) = 0;
    SHARD_FIELD(double, lockedMouseY, Runtime()) = 0;
    SHARD_FIELD(bool, firstFrame, Runtime()) = true;
    SHARD_FIELD(float, pitch, Runtime()) = 0.0f;
    SHARD_FIELD(float, yaw, Runtime()) = 0.0f;

    SHARD_FIELD(Shard::Actor, camera);

    SHARD_FIELD(Shard::Vec3, eyeOffset, Tooltip("The point the camera orbits, from the character's position")) = {0, 4, 0};
    SHARD_FIELD(float, cameraDistance, Range(0.5f, 50.f), Tooltip("How far the camera orbits from that point")) = 5.0f;
    SHARD_FIELD(float, cameraWallMargin, Range(0.f, 2.f), Tooltip("The gap kept from a wall that comes between the character and the camera")) = 0.2f;

private:
    struct Ground {
        float follow;   // the vertical velocity that keeps the capsule on the ground
        float climb;    // the part of it owed to the slope
    };

    // How to stay on the ground while the capsule moves at `velocity`; empty when there is no ground to stand on
    std::optional<Ground> FollowGround(Shard::Vec3 velocity, float fixedDeltaTime) const;

    Shard::Quat m_Upright{ 0.f, 0.f, 0.f, 1.f };    // the body's rotation when play began, held against collisions
    float m_Radius = 0.5f, m_HalfHeight = 0.5f;     // of the capsule
    float m_GravityFactor = 1.f;                    // the body's own, given back in the air
    bool m_Grounded = false;
    bool m_Jumping = false;         // rising from a jump : the ground is not followed
    bool m_GravityOff = false;      // the script holds the vertical velocity : on the ground and while rising
    float m_JumpClimb = 0.f;        // the vertical speed owed to the slope left, kept during the rise
    float m_JumpTime = 0.f;         // since take-off
    bool m_JumpRequested = false;   // a press seen by a frame, waiting for the next physics step
    float jumpStartY = 0.0f;
};
