#include "engine/renderer/rhi/depth_convention.hpp"
#include "camera.hpp"

#include <algorithm>
#include <iostream>
#include <string>

#include "engine/world/actor.hpp"
#include "engine/renderer/components/camera_manager.hpp"
#include "engine/renderer/rhi/frustum.hpp"

#include "camera.reflection.hpp"

#include "engine/platform/windowing/iplatform.hpp"

#include "engine/world/engine.hpp"
#include <glm/gtx/string_cast.hpp>

namespace Shard::Engine::Objects::Components {
    
    Camera::Camera(std::shared_ptr<Actor> parent, uint32_t local_id) : Component(parent, local_id)
    {
    }

    void Camera::Init(int width, int height, float near, float far, float fov, bool ortho, float orthoSize)
    {
        this->width = width;
        this->height = height;
        this->nearPlane = near;
        this->farPlane = far;
        this->fov = fov;
        this->orthographic = ortho;
        this->orthoSize = orthoSize;

        SanitizePlanes();
    }

    void Camera::SanitizePlanes()
    {
        if (!orthographic)
            nearPlane = std::max(nearPlane, MIN_NEAR_PLANE);

        farPlane = std::max(farPlane, nearPlane + MIN_NEAR_PLANE);
    }

    void Camera::Destroy()
    {
        if(parent)
            GetEngineContext()->GetCameraManager()->RemoveCamera(parent->GetID());
    }

    void Camera::AddToCameraManager()
    {
        if(parent)
            GetEngineContext()->GetCameraManager()->AddCamera(parent->GetID(), std::static_pointer_cast<Camera>(shared_from_this()));
    }

    void Camera::Activate()
    {
        Component::Activate();

        if(parent)
            GetEngineContext()->GetCameraManager()->PromoteNextActiveCamera();
    }

    void Camera::DeActivate()
    {
        Component::DeActivate();

        if(parent)
            GetEngineContext()->GetCameraManager()->PromoteNextActiveCamera();
    }

    void Camera::UpdateSize(int new_width, int new_height)
    {
        if(!activated)
            return;

        this->width = new_width;
        this->height = new_height;
    }

    void Camera::UpdateMatrix()
    {
        if (!activated || parent == nullptr || parent->transform == nullptr)
            return;

        SanitizePlanes();

        view = glm::mat4(1.0f);
        projection = glm::mat4(1.0f);

        std::shared_ptr<Transform> tr = parent->transform;

        glm::vec3 position = tr->GetWorldPosition();
        eye = position;

        glm::mat4 rot = glm::mat4_cast(tr->GetWorldRotationQuat());
        glm::mat4 trans = glm::translate(glm::mat4(1.0f), position);
        view = glm::inverse(trans * rot);

        float aspect = (height != 0) ? float(width) / float(height) : 1.0f;

        if (orthographic)
        {
            float right = orthoSize * aspect;
            float left  = -right;
            float top   = orthoSize;
            float bottom= -top;

            projection = Rendering::Depth::ViewOrtho(left, right, bottom, top, nearPlane, farPlane);
        }
        else
        {
            projection = Rendering::Depth::ViewPerspective(glm::radians(fov), aspect, nearPlane, infiniteFarPlane ? 0.0f : farPlane);
        }

        cameraMatrix = projection * view;
    }

    void Camera::ScreenRay(float x, float y, glm::vec3& origin, glm::vec3& direction) const
    {
        const glm::vec2 ndc((2.0f * x) / float(std::max(width, 1)) - 1.0f, 1.0f - (2.0f * y) / float(std::max(height, 1)));
        // Unprojected around the camera, then moved there : in world space the two points would round to the same float far from the origin
        glm::mat4 rotationView = view;
        rotationView[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        const glm::mat4 inverse = glm::inverse(projection * rotationView);

        // Two points of the pixel's ray : on the near plane, and further. Not the far plane, which may be infinitely far.
        const glm::vec4 nearPoint = inverse * glm::vec4(ndc, Rendering::Depth::kViewNear, 1.0f);
        const glm::vec4 further = inverse * glm::vec4(ndc, 0.5f * Rendering::Depth::kViewNear, 1.0f);
        origin = glm::vec3(nearPoint) / nearPoint.w;
        const glm::vec3 along = glm::vec3(further) / further.w - origin;
        direction = glm::dot(along, along) > 0.0f ? glm::normalize(along) : glm::vec3(0.0f, 0.0f, -1.0f);
        origin += eye;
    }

    glm::mat4 Camera::GetGizmoProjection() const
    {
        const float aspect = height != 0 ? float(width) / float(height) : 1.0f;
        if (orthographic)
            return glm::ortho(-orthoSize * aspect, orthoSize * aspect, -orthoSize, orthoSize, nearPlane, farPlane);
        return glm::perspective(glm::radians(fov), aspect, nearPlane, farPlane);
    }

    void Camera::Deserialize(const json componentData)
    {
        json data = componentData;

        if (data.is_object())
        {
            if (!data.contains("nearPlane") && data.contains("near"))
                data["nearPlane"] = data["near"];

            if (!data.contains("farPlane") && data.contains("far"))
                data["farPlane"] = data["far"];
        }

        DeserializeReflectedFields(data);

        if (!orthographic && nearPlane < MIN_NEAR_PLANE)
            DEBUG_WARNING("Camera near plane " + std::to_string(nearPlane) + " is too small for a perspective camera, using " + std::to_string(MIN_NEAR_PLANE));

        Init(GetEngineContext()->GetWindow()->GetFramebufferWidth(), GetEngineContext()->GetWindow()->GetFramebufferHeight(),
             nearPlane, farPlane, fov, orthographic, orthoSize);

        DeserializeActive(data, false);
    }

    ordered_json Camera::Serialize()
    {
        return SerializeReflected("camera");
    }

    std::shared_ptr<Component> Camera::Clone() const
    {
        auto cloned = Object::Create<Camera>(*this);

        return cloned;
    }

    bool Camera::IsInFrustum(const glm::vec3 &boundsMin, const glm::vec3 &boundsMax)
    {
        if (!frustumCulling)
            return true;

        return Rendering::AABBInFrustum(Rendering::ExtractFrustumPlanes(cameraMatrix), boundsMin, boundsMax);
    }

    void Camera::OnFieldChanged(const FieldChangedEvent &event)
    {
        
    }

}