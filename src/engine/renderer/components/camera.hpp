#pragma once

#include "engine/core/color.hpp"

#include "engine/world/components/component.hpp"

#include "engine/assets/reflection/attributes.hpp"

namespace Shard::Engine::Objects::Components {
    
    struct Plane
    {
        glm::vec3 normal = { 0.f, 1.f, 0.f };
        float     d = 0.f;

        Plane() = default;

        Plane(const glm::vec3& p1, const glm::vec3& norm)
            : normal(glm::normalize(norm)),
            d(glm::dot(normal, p1))
        {}

        float getSignedDistanceToPlane(const glm::vec3& point) const
        {
            return glm::dot(normal, point) - d;
        }
    };

    struct Frustum
    {
        Plane topFace;
        Plane bottomFace;

        Plane rightFace;
        Plane leftFace;

        Plane farFace;
        Plane nearFace;
    };

    class CLASS() Camera : public Component
    {
        public :
            
            Camera(std::shared_ptr<Actor> parent, uint32_t local_id);

            void Init(int width, int height, float near, float far, float fov, bool ortho, float orthoSize);

            void AddToCameraManager();

            void Activate() override;
            void DeActivate() override;

            void Destroy() override;

            void UpdateSize(int new_width, int new_height);

            void UpdateMatrix();

            void SetOrthographic(bool ortho) { orthographic = ortho; }

            bool IsOrthographic() { return orthographic; }

            void SetFOV(float newFOV) { fov = newFOV; }

            float* GetFOV() { return &fov; }

            void SetOrthoSize(float orthoSize) { this->orthoSize = orthoSize; }

            float* GetOrthoSize() { return &orthoSize; }
 
            void OnFieldChanged(const FieldChangedEvent& event) override;

            void SetNearPlane(float newNear) { nearPlane = newNear; }
            void SetFarPlane(float newFar) { farPlane = newFar; }
            void SetNearFarPlanes(float newNear, float newFar) { nearPlane = newNear; farPlane = newFar; }

            void ToggleFrustumCulling() { frustumCulling = !frustumCulling; }

            void Deserialize(const json componentData) override;
            
            ordered_json Serialize() override;
            
            std::shared_ptr<Component> Clone() const override;

            bool IsInFrustum(const glm::vec3& boundsMin, const glm::vec3& boundsMax);

            // The ray under a pixel of the camera's view, in world space : from the near plane, unit direction
            void ScreenRay(float x, float y, glm::vec3& origin, glm::vec3& direction) const;

            // The same view as OpenGL's conventional projection (z in [-w, w], finite far plane), for CPU tools written for it, such as the transform gizmo.
            // It places things on screen exactly as the render projection does : only the depth differs.
            glm::mat4 GetGizmoProjection() const;

            glm::mat4 GetMatrix()
            {
                return cameraMatrix;
            }

            glm::mat4 GetView()
            {
                return view;
            }

            glm::mat4 GetProjection()
            {
                return projection;
            }

            glm::vec2 GetSize()
            {
                return glm::vec2(width, height);
            }

            static constexpr float MIN_NEAR_PLANE = 0.01f;

            FIELD(Editable, tooltip=Farthest distance that is rendered. With an infinite far plane it only bounds lights, shadows and fog)
            float farPlane = 100.0f;

            FIELD(Editable, tooltip=Render to any distance, for planets and very large worlds. Perspective only)
            bool infiniteFarPlane = false;

            FIELD(Editable, tooltip=Closest distance that is rendered. Too small a value causes depth precision artifacts)
            float nearPlane = 0.1f;

            FIELD(Editable, tooltip=Orthographic projection without perspective, instead of a perspective one)
            bool orthographic = false;

            FIELD(Editable, tooltip=Skip the objects outside of the camera view)
            bool frustumCulling = true;

            FIELD(Editable, tooltip=Vertical field of view in degrees, perspective only)
            float fov = 60.0f;

            FIELD(Editable, tooltip=Half of the vertical size of the view in world units, orthographic only)
            float orthoSize = 10.0f;

        private:

            // Perspective needs 0 < near < far. With near == 0 all depth collapses onto the far plane and the cascade splits turn into NaN.
            void SanitizePlanes();

            glm::mat4 view;
            glm::mat4 projection;
            glm::mat4 cameraMatrix = glm::mat4(1.0f);
            glm::vec3 eye = glm::vec3(0.0f);

            int width = 0;
            int height = 0;

            DECLARE_DESCRIPTOR(Camera)
    };
}