#include "character-controller.hpp"

#include <algorithm>
#include <cmath>

void CharacterController::OnPlay()
{
    if (!Owner().Has<Shard::PhysicsBody>())
        Owner().Add<Shard::PhysicsBody>().SetShape(Shard::Shape::Capsule(0.5f, 0.5f));
    const Shard::PhysicsBody physics = Owner().Get<Shard::PhysicsBody>();
    physics.SetMotionType(Shard::MotionType::Dynamic);
    physics.SetFriction(0.f);  // the script sets the velocity: friction would only hang the character on the walls it pushes into

    m_Upright = Owner().WorldRotation();
    m_Radius = physics.GetFloat("shapes/0/params/radius", 0.5f);
    m_HalfHeight = physics.GetFloat("shapes/0/params/halfHeight", 0.5f);
    m_GravityFactor = physics.GravityFactor();
    m_Grounded = false;
    m_Jumping = false;
    m_GravityOff = false;
    m_JumpRequested = false;

    if (camera)
    {
        // Between two physics steps the renderer smooths a body and what hangs from it. A camera left elsewhere sees the character shake
        if (camera.Parent() != Owner())
            camera.SetParent(Owner());

        const Shard::Vec3 facing = camera.Forward();
        pitch = Shard::Degrees(std::asin(Shard::Clamp(facing.y, -1.0f, 1.0f)));
        yaw = Shard::Degrees(std::atan2(-facing.x, -facing.z));
    }

    Shard::Input::SetCursorMode(Shard::CursorMode::Disabled);
    firstFrame = true;
}

// Reads the jump key, then turns the model to face where the character walks. The physics capsule itself stays upright and unturned
void CharacterController::OnTick(float deltaTime)
{
    // A frame can hold no physics step or several : the press is read here, once, and spent by the next step
    if (Shard::Input::WasPressed(Shard::Key::Space))
        m_JumpRequested = true;

    if (!body)
        return;

    Shard::Vec3 heading = Owner().Velocity();
    heading.y = 0.f;   // falling does not tip the model over
    if (Shard::Length(heading) <= 0.2f)
        return;

    const float step = std::min(turnSpeed * deltaTime, 1.f);
    body.SetWorldRotation(Shard::Slerp(body.WorldRotation(), Shard::LookRotation(heading), step));
}

void CharacterController::OnFixedTick(float fixedDeltaTime)
{
    const Shard::Vec3 input{ Shard::Input::Axis(Shard::Key::A, Shard::Key::D), 0.f, Shard::Input::Axis(Shard::Key::W, Shard::Key::S) };
    const Shard::Vec3 moveDir = Shard::Normalize(Shard::FromEulerDegrees(0.f, yaw, 0.f) * input);

    Shard::Vec3 velocity = moveDir * horizontalSpeed;
    float remaining = 0.f;   // the height the jump still has to rise
    if (m_Jumping)
    {
        m_JumpTime += fixedDeltaTime;
        remaining = maxJumpHeight - (Owner().Position().y - jumpStartY - m_JumpClimb * m_JumpTime);
        if (remaining <= 0.001f || Owner().Velocity().y <= 0.f)   // the top of the jump, or a ceiling
            m_Jumping = false;
    }

    std::optional<Ground> ground;
    if (!m_Jumping)
        ground = FollowGround(velocity, fixedDeltaTime);

    if (m_JumpRequested && ground && jumpSpeed > 0.f && maxJumpHeight > 0.f)
    {
        m_Jumping = true;
        m_JumpClimb = std::max(ground->climb, 0.f);   // running uphill, the slope does not swallow the jump
        m_JumpTime = 0.f;
        jumpStartY = Owner().Position().y;
        remaining = maxJumpHeight;
        ground.reset();
    }
    m_JumpRequested = false;   // a press in the air is dropped
    m_Grounded = ground.has_value();

    const bool gravityOff = m_Grounded || m_Jumping;
    if (gravityOff != m_GravityOff)
    {
        m_GravityOff = gravityOff;
        Owner().Get<Shard::PhysicsBody>().SetGravityFactor(gravityOff ? 0.f : m_GravityFactor);
    }

    if (ground)
        velocity.y = ground->follow;
    else if (m_Jumping)
    {
        // Constant deceleration from jumpSpeed to a stop at maxJumpHeight : v^2 = 2 a d
        const float deceleration = jumpSpeed * jumpSpeed / (2.f * maxJumpHeight);
        velocity.y = m_JumpClimb + std::min(std::sqrt(2.f * deceleration * remaining), remaining / fixedDeltaTime);
    }
    else
        velocity.y = std::min(Owner().Velocity().y, 0.f);   // walking off a ledge never throws upwards
    Owner().SetVelocity(velocity);

    Shard::Quat error = m_Upright * Shard::Conjugate(Owner().WorldRotation());
    const float sign = error.w < 0.f ? -1.f : 1.f;
    Owner().SetAngularVelocity(Shard::Vec3{ error.x, error.y, error.z } * (2.f * sign / fixedDeltaTime));
}

std::optional<CharacterController::Ground> CharacterController::FollowGround(Shard::Vec3 velocity, float fixedDeltaTime) const
{
    const float probe = m_Radius * 0.9f;
    const float gap = 0.01f;
    const float reach = m_Grounded ? groundSnap : 0.05f;
    const float minUp = std::cos(Shard::Radians(maxSlope));

    Shard::QueryFilter filter;
    filter.ignore = Owner();
    const float longest = m_HalfHeight + (m_Radius - probe) / minUp + gap + reach;
    const auto hit = Shard::Physics::SweepSphere(Owner().WorldPosition(), probe, { 0.f, -1.f, 0.f }, longest, filter);
    if (!hit || hit->normal.y < minUp)
        return std::nullopt;

    const float rise = m_HalfHeight + (m_Radius - probe) / hit->normal.y + gap - hit->distance;
    if (rise < -reach)
        return std::nullopt;

    const float slope = -(hit->normal.x * velocity.x + hit->normal.z * velocity.z) / hit->normal.y;
    return Ground{ slope + rise / fixedDeltaTime, slope };
}

void CharacterController::OnLateTick(float)
{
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
    yaw   -= float(deltaX * mouseSensitivity);
    pitch  = Shard::Clamp(pitch, -89.0f, 89.0f);

    Shard::Input::SetCursorPosition(lockedMouseX, lockedMouseY);

    if (!camera)
        return;

    const Shard::Vec3 pivot = Owner().WorldPosition() + eyeOffset;

    Shard::Pose view = camera.WorldPose();
    view.rotation = Shard::FromEulerDegrees(pitch, yaw, 0.f);

    const Shard::Vec3 back = view.Forward() * -1.f;
    float distance = cameraDistance;
    if (const auto hit = Shard::Physics::Raycast(pivot, back, cameraDistance + cameraWallMargin, Shard::Layers::Static, Owner()))
        distance = Shard::Clamp(hit->distance - cameraWallMargin, 0.f, cameraDistance);

    view.position = pivot + back * distance;
    camera.SetWorldPose(view);
}

SHARD_REGISTER_SCRIPT(CharacterController)