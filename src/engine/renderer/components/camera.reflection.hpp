#pragma once

#include "camera.hpp"
#include "engine/assets/reflection/reflection_fields.hpp"

// Reflection for class Camera

inline FieldInfo Camera_farPlane_info = {
    "farPlane",
    TypeID::Float,
    offsetof(Shard::Engine::Objects::Components::Camera, farPlane),
    Editable,
    0, 0,
    "Farthest distance that is rendered. With an infinite far plane it only bounds lights, shadows and fog",
    nullptr,
    nullptr,
    &CopyConstruct<float>,
    &Assign<float>,
    &Destroy<float>,
    &Equals<float>
};

inline FieldInfo Camera_infiniteFarPlane_info = {
    "infiniteFarPlane",
    TypeID::Bool,
    offsetof(Shard::Engine::Objects::Components::Camera, infiniteFarPlane),
    Editable,
    0, 0,
    "Render to any distance, for planets and very large worlds. Perspective only",
    nullptr,
    nullptr,
    &CopyConstruct<bool>,
    &Assign<bool>,
    &Destroy<bool>,
    &Equals<bool>
};

inline FieldInfo Camera_nearPlane_info = {
    "nearPlane",
    TypeID::Float,
    offsetof(Shard::Engine::Objects::Components::Camera, nearPlane),
    Editable,
    0, 0,
    "Closest distance that is rendered. Too small a value causes depth precision artifacts",
    nullptr,
    nullptr,
    &CopyConstruct<float>,
    &Assign<float>,
    &Destroy<float>,
    &Equals<float>
};

inline FieldInfo Camera_orthographic_info = {
    "orthographic",
    TypeID::Bool,
    offsetof(Shard::Engine::Objects::Components::Camera, orthographic),
    Editable,
    0, 0,
    "Orthographic projection without perspective, instead of a perspective one",
    nullptr,
    nullptr,
    &CopyConstruct<bool>,
    &Assign<bool>,
    &Destroy<bool>,
    &Equals<bool>
};

inline FieldInfo Camera_frustumCulling_info = {
    "frustumCulling",
    TypeID::Bool,
    offsetof(Shard::Engine::Objects::Components::Camera, frustumCulling),
    Editable,
    0, 0,
    "Skip the objects outside of the camera view",
    nullptr,
    nullptr,
    &CopyConstruct<bool>,
    &Assign<bool>,
    &Destroy<bool>,
    &Equals<bool>
};

inline FieldInfo Camera_fov_info = {
    "fov",
    TypeID::Float,
    offsetof(Shard::Engine::Objects::Components::Camera, fov),
    Editable,
    0, 0,
    "Vertical field of view in degrees, perspective only",
    nullptr,
    nullptr,
    &CopyConstruct<float>,
    &Assign<float>,
    &Destroy<float>,
    &Equals<float>
};

inline FieldInfo Camera_orthoSize_info = {
    "orthoSize",
    TypeID::Float,
    offsetof(Shard::Engine::Objects::Components::Camera, orthoSize),
    Editable,
    0, 0,
    "Half of the vertical size of the view in world units, orthographic only",
    nullptr,
    nullptr,
    &CopyConstruct<float>,
    &Assign<float>,
    &Destroy<float>,
    &Equals<float>
};

inline ClassDescriptor Shard::Engine::Objects::Components::Camera::descriptor = {
    "Camera",
    {
        &Camera_farPlane_info,
        &Camera_infiniteFarPlane_info,
        &Camera_nearPlane_info,
        &Camera_orthographic_info,
        &Camera_frustumCulling_info,
        &Camera_fov_info,
        &Camera_orthoSize_info,
    }
};

