#include "spaceship.hpp"

#include <cmath>
#include <limits>
#include <cstdio>

namespace {
    Shard::Vec3 g_P1, g_P2; Shard::Quat g_Q1{0,0,0,1}; float g_Dq1 = 0.f; int g_N = 0; Shard::Vec3 g_Cmd;   // DIAG-TEMP
    constexpr float kTriggerPress = 0.5f;

    float PadAxis(Shard::PadAxis axis, float deadZone)
    {
        const float raw = Shard::Input::PadAxisValue(0, axis, 0.f);
        const float magnitude = std::fabs(raw);
        if (magnitude <= deadZone)
            return 0.f;
        const float scaled = std::fmin(1.f, (magnitude - deadZone) / (1.f - deadZone));
        return raw < 0.f ? -scaled : scaled;
    }
}

void Spaceship::OnPlay()
{
    if (!Owner().Has<Shard::PhysicsBody>())
        Owner().Add<Shard::PhysicsBody>().SetShape(Shard::Shape::Sphere(collisionRadius));
    const Shard::PhysicsBody body = Owner().Get<Shard::PhysicsBody>();
    body.SetMotionType(Shard::MotionType::Dynamic);
    body.SetCustomGravity({ 0.f, 0.f, 0.f });   // it flies: the inertia is the script's
    body.SetLinearDamping(0.f);
    body.SetAngularDamping(0.f);

    const Shard::Pose pose = Owner().WorldPose();
    m_Frame = Shard::Normalize(pose.rotation * Shard::Conjugate(ModelOffset()));
    m_Clock = 0.f;
    m_Dashing = false;
    m_DashEndTime = 0.f;
    m_LastDashTime = -std::numeric_limits<float>::infinity();
    m_DashQueued = false;
    m_DashHeld = false;
    m_Velocity = { 0.f, 0.f, 0.f };
    m_AngularRates = { 0.f, 0.f, 0.f };
    m_CameraSnap = true;
}

void Spaceship::OnTick(float)
{
    bool pressed = Shard::Input::WasPressed(Shard::Key::Space);
    if (Shard::Input::GamepadCount() > 0)
    {
        const bool held = Shard::Input::PadAxisValue(0, Shard::PadAxis::RightTrigger, 0.f) >= kTriggerPress;
        pressed = pressed || (held && !m_DashHeld);
        m_DashHeld = held;
    }
    if (pressed)
        m_DashQueued = true;
}

Spaceship::Inputs Spaceship::ReadInputs() const
{
    Inputs in;

    if (Shard::Input::GamepadCount() > 0)
    {
        // SDL sticks are -1 up: flip the vertical ones so that up is positive.
        in.throttle = -PadAxis(Shard::PadAxis::LeftY, stickDeadZone);
        if (throttleStickStaysPut)
            in.throttle = (in.throttle + 1.f) * 0.5f;
        in.yaw = PadAxis(Shard::PadAxis::LeftX, stickDeadZone);
        in.pitch = -PadAxis(Shard::PadAxis::RightY, stickDeadZone);
        in.roll = PadAxis(Shard::PadAxis::RightX, stickDeadZone);
    }

    // The keyboard fills in what the pad left idle.
    if (in.throttle == 0.f) in.throttle = Shard::Input::Axis(Shard::Key::S, Shard::Key::W);
    if (in.yaw == 0.f)      in.yaw = Shard::Input::Axis(Shard::Key::A, Shard::Key::D);
    if (in.pitch == 0.f)    in.pitch = Shard::Input::Axis(Shard::Key::Down, Shard::Key::Up);
    if (in.roll == 0.f)     in.roll = Shard::Input::Axis(Shard::Key::Left, Shard::Key::Right);

    if (invertPitch)
        in.pitch = -in.pitch;
    return in;
}

void Spaceship::OnFixedTick(float dt)
{
    m_Clock += dt;
    const float now = m_Clock;
    const bool dashPressed = m_DashQueued;
    m_DashQueued = false;

    // What the physics step left: the ship's pose (a collision may have moved or turned it) and its real velocity.
    const Shard::Pose pose = Owner().WorldPose();
    m_Frame = Shard::Normalize(pose.rotation * Shard::Conjugate(ModelOffset()));
    m_Velocity = Owner().Velocity();

    // The camera lag runs on the fixed step, so it does not depend on the frame time.
    if (m_CameraSnap)
    {
        m_CameraPosition = pose.position;
        m_CameraRotation = pose.rotation;
        m_CameraSnap = false;
    }
    else
    {
        m_CameraPosition = Shard::Lerp(m_CameraPosition, pose.position, 1.f - std::exp(-cameraPositionLag * dt));
        m_CameraRotation = Shard::Slerp(m_CameraRotation, pose.rotation, 1.f - std::exp(-cameraRotationLag * dt));
    }

    // A dash is a straight burst: no steering and no throttle while it lasts.
    if (m_Dashing)
    {
        if (now >= m_DashEndTime)
        {
            m_Dashing = false;
            m_Velocity = FlightForward() * moveSpeed;   // back to cruising, not coasting at the dash's speed
        }
        else
            m_Velocity = FlightForward() * (dashDistance / dashDuration);
        Owner().SetVelocity(m_Velocity);
        Owner().SetAngularVelocity({ 0.f, 0.f, 0.f });
        return;
    }

    const Inputs in = ReadInputs();

    // Turn rates about the ship's own axes. The ship looks down -Z: a positive turn about +X raises the nose, a positive turn about +Y goes left,
    // and a positive turn about +Z rolls to the left, so yaw and roll are negated to make a push to the right turn right.
    // Inertia: the turn rates and the velocity chase what the sticks ask for instead of jumping to it.
    const float turnBlend = 1.f - std::exp(-turnResponsiveness * dt);
    m_AngularRates.x += (in.pitch * pitchSpeed - m_AngularRates.x) * turnBlend;
    m_AngularRates.y += (-in.yaw * yawSpeed - m_AngularRates.y) * turnBlend;
    m_AngularRates.z += (-in.roll * rollSpeed - m_AngularRates.z) * turnBlend;

    const Shard::Vec3 local{ Shard::Radians(m_AngularRates.x), Shard::Radians(m_AngularRates.y), Shard::Radians(m_AngularRates.z) };
    Owner().SetAngularVelocity(m_Frame * local);

    if (dashPressed && now >= m_LastDashTime + dashCooldown)
    {
        m_Dashing = true;
        m_DashEndTime = now + dashDuration;
        m_LastDashTime = now;
        return;     // the burst starts on the next step
    }

    const float throttle = allowReverse ? in.throttle : Shard::Clamp(in.throttle, 0.f, 1.f);
    const Shard::Vec3 wanted = FlightForward() * (throttle * moveSpeed);
    m_Velocity += (wanted - m_Velocity) * (1.f - std::exp(-acceleration * dt));
    Owner().SetVelocity(m_Velocity);
}

void Spaceship::OnLateTick(float frameDt)
{
    if (g_Diag) { fprintf(g_Diag, "L dt=%.5f alpha=%.4f\n", frameDt, Shard::Time::Now().fixedAlpha); }   // DIAG-TEMP
    if (!cameraPivot)
        return;

    const Shard::Pose ship = Owner().WorldPose();
    Shard::Pose pivot = cameraPivot.WorldPose();
    pivot.position = ship.position;
    pivot.rotation = ship.rotation;

    if (!m_CameraSnap)
    {
        // The engine draws the ship between the pose of the last fixed tick (the camera state) and the one the last step left: the pivot goes through the same segment.
        const Shard::TimeInfo time = Shard::Time::Now();
        const float alpha = Shard::Clamp(time.fixedAlpha, 0.f, 1.f);
        const Shard::Vec3 nextPosition = Shard::Lerp(m_CameraPosition, ship.position, 1.f - std::exp(-cameraPositionLag * time.fixedDeltaTime));
        const Shard::Quat nextRotation = Shard::Slerp(m_CameraRotation, ship.rotation, 1.f - std::exp(-cameraRotationLag * time.fixedDeltaTime));
        pivot.position = Shard::Lerp(m_CameraPosition, nextPosition, alpha);
        pivot.rotation = Shard::Slerp(m_CameraRotation, nextRotation, alpha);
    }

    cameraPivot.SetWorldPose(pivot);
}

SHARD_REGISTER_SCRIPT(Spaceship)
