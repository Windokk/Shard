#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "engine/renderer/rhi/pipelines/pipeline.hpp"

// How the engine uses the depth buffer. Everything that builds a projection, clears a depth buffer or compares depths takes it from here.
//
// Clip space is z in [0, w] on every backend (glClipControl on OpenGL, Vulkan's own). There are two directions :
//
//  - *View* passes (what a camera sees) use a **reversed Z** : 1 at the near plane, 0 at the far plane, or at infinity. Floating point has most of its precision
//    near 0, and a perspective projection crowds its values near the near plane ; reversing one against the other leaves a nearly constant relative precision
//    over the whole range, so a planet can be drawn from 10 cm to the horizon with one depth buffer. The far plane can then be infinitely far.
//    A nearer fragment has a *greater* depth, an empty depth buffer is 0, and the view's depth attachments are 32 bit float.
//
//  - *Shadow* maps stay in the standard direction : 0 at the light's near plane, 1 at its far plane, cleared to 1, and tested with "less". Their range is short
//    and their biases are written for that direction.
//
// In a shader, the NDC z of a depth value is the value itself (no `* 2.0 - 1.0`), "no geometry" in a view depth buffer is `depth <= 0.0`, and the linear view
// depth of a perspective projection P is `P[3][2] / (depth + P[2][2])`.
namespace Shard::Engine::Rendering::Depth {

    // What an empty depth buffer holds : the farthest value of its direction
    inline constexpr float kViewClear = 0.0f;
    inline constexpr float kShadowClear = 1.0f;

    inline constexpr DepthCompareOp kViewNearer = DepthCompareOp::Greater;
    inline constexpr DepthCompareOp kViewNearerOrEqual = DepthCompareOp::GreaterOrEqual;
    inline constexpr DepthCompareOp kShadowNearer = DepthCompareOp::Less;

    // Depth values of a view, in [0, 1]
    inline constexpr float kViewNear = 1.0f;
    inline constexpr float kViewFar = 0.0f;

    // A camera's perspective projection (right handed, looking down -Z), reversed. `zFar <= zNear` (0 is the usual way to ask) makes the far plane infinite.
    inline glm::mat4 ViewPerspective(float fovY, float aspect, float zNear, float zFar)
    {
        if (zFar > zNear)
            return glm::perspectiveRH_ZO(fovY, aspect, zFar, zNear);   // swapping near and far is what reverses it

        const float focal = 1.0f / glm::tan(fovY * 0.5f);
        glm::mat4 projection(0.0f);
        projection[0][0] = focal / aspect;
        projection[1][1] = focal;
        projection[2][3] = -1.0f;    // w = -z
        projection[3][2] = zNear;    // z = near, so depth = near / distance
        return projection;
    }

    // A camera's orthographic projection, reversed. It has no infinite form : the far plane is always finite.
    inline glm::mat4 ViewOrtho(float left, float right, float bottom, float top, float zNear, float zFar)
    {
        return glm::orthoRH_ZO(left, right, bottom, top, zFar, zNear);
    }

    // A light's projections, for shadow maps and other targets in the standard direction
    inline glm::mat4 ShadowPerspective(float fovY, float aspect, float zNear, float zFar) { return glm::perspectiveRH_ZO(fovY, aspect, zNear, zFar); }
    inline glm::mat4 ShadowOrtho(float left, float right, float bottom, float top, float zNear, float zFar) { return glm::orthoRH_ZO(left, right, bottom, top, zNear, zFar); }
}
