/* Interface "shard.ragdoll" 1.0 : bodies joined by limited joints, made by a plugin : a character that falls, a hanging chain, a creature whose
 * animation is driven by motors.
 *
 * A ragdoll is a tree of parts. A part is a rigid body with a shape ; every part but the first hangs from an earlier one by a joint that lets it
 * swing inside a cone and twist between two angles. The ragdoll exists in the physics world without an actor : the plugin reads the pose of its
 * parts and does what it wants with them (move actors, or pose a skinned mesh with shard.render's object_set_pose, see shard/cpp/ragdoll.hpp).
 * It collides with the world, follows the gravity fields, and is found by the queries of shard.physics : a hit on a part has the ragdoll's handle
 * as its `collider`, the part's index as `box`, the ragdoll's `userData`, and its `owner` as `actor`. For the filter of a query a part counts as
 * the body of the owner (`ignore`, `tag`, SHARD_QUERY_COLLIDERS_ONLY leaves it out). Scripts get no contact callbacks for the parts.
 *
 * Positions are in the world, angles in radians, masses in kilograms, impulses in newton seconds. A ragdoll goes when it is destroyed, with its
 * plugin, or, if it has an owner, at the frame after the owner is gone.
 *
 * thread : script (shard_actors.h says where that is). SHARD_E_STALE_HANDLE : the ragdoll is gone or is not the plugin's.
 * SHARD_E_UNSUPPORTED : this host has no physics. Not offered to sandboxed plugins. */
#ifndef SHARD_RAGDOLL_H
#define SHARD_RAGDOLL_H

#include "shard_abi.h"
#include "shard_actors.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHARD_IFACE_RAGDOLL "shard.ragdoll"

typedef uint64_t ShardRagdoll;      /* 0 is never valid */

#define SHARD_RAGDOLL_MAX_PARTS     128u

#define SHARD_RAGDOLL_CAPSULE   1u  /* along the part's Y axis : size[0] half the height of the cylinder, size[1] the radius */
#define SHARD_RAGDOLL_BOX       2u  /* size : the half extents */
#define SHARD_RAGDOLL_SPHERE    3u  /* size[0] : the radius */

#define SHARD_RAGDOLL_DYNAMIC   0u  /* simulated : it falls */
#define SHARD_RAGDOLL_KINEMATIC 1u  /* moved by the plugin (drive_kinematic) : it pushes bodies and is pushed by none */

#define SHARD_RAGDOLL_START_KINEMATIC   1u
#define SHARD_RAGDOLL_NO_SELF_COLLISION 2u  /* no part collides with another. Otherwise only a part and its parent never do. */

typedef struct ShardRagdollPart {
    uint32_t structSize;            /* the same in every part of the array : it is also the distance from one part to the next */
    uint32_t shape;                 /* SHARD_RAGDOLL_CAPSULE, BOX or SPHERE */
    int32_t  parent;                /* an earlier part ; -1 for the first one, which is the only root */
    float    mass;                  /* 0 : from the volume of the shape */
    float    size[3];
    float    rotation[4];           /* quaternion x, y, z, w */
    double   position[3];           /* the centre of the shape */
    /* The joint with the parent (ignored for the root), described in the world at the pose the parts are created in */
    double   joint[3];              /* where the two parts are held together */
    float    twistAxis[3];          /* along the limb */
    float    planeAxis[3];          /* at a right angle to twistAxis ; it is made so if it is not quite */
    float    swingNormal;           /* half angle of the swing cone around the normal of the (twist, plane) plane, 0 to pi */
    float    swingPlane;            /* half angle of the swing cone around planeAxis, 0 to pi */
    float    twistMin;              /* -pi to 0 */
    float    twistMax;              /* 0 to pi */
    float    frictionTorque;        /* newton metres the joint resists with when no motor drives it */
    uint32_t reserved;
} ShardRagdollPart;

typedef struct ShardRagdollDesc {
    uint32_t structSize;
    uint32_t flags;                 /* SHARD_RAGDOLL_START_KINEMATIC, SHARD_RAGDOLL_NO_SELF_COLLISION */
    const ShardRagdollPart* parts;
    uint32_t partCount;             /* 1 to SHARD_RAGDOLL_MAX_PARTS */
    uint32_t reserved;
    ShardActor owner;               /* 0 : none */
    uint64_t userData;              /* handed back in the hits of a query */
    ShardStr profile;               /* a collision profile ; empty : the default of moving bodies */
    float    friction;              /* these two give way to the physics material of the profile */
    float    restitution;
    float    linearDamping;
    float    angularDamping;
} ShardRagdollDesc;

typedef struct ShardRagdollPose {
    double position[3];             /* the centre of the part's shape */
    float  rotation[4];             /* quaternion x, y, z, w */
} ShardRagdollPose;

typedef struct ShardRagdollMotor {
    uint32_t structSize;
    float frequency;                /* how stiffly a joint goes to its target, in hertz */
    float damping;                  /* 1 : without overshooting */
    float maxTorque;                /* newton metres */
} ShardRagdollMotor;

typedef struct ShardRagdollApi {
    uint32_t structSize;

    /* SHARD_E_INVALID_ARG : a part out of range (the log says which), SHARD_E_NOT_FOUND : no such collision profile or owner,
     * SHARD_E_OUT_OF_MEMORY : the physics world is full. The parts are in the world when the call returns. */
    ShardResult (SHARD_CALL *create)(ShardPluginCtx ctx, const ShardRagdollDesc* desc, ShardRagdoll* out);
    ShardResult (SHARD_CALL *destroy)(ShardPluginCtx ctx, ShardRagdoll ragdoll);

    /* SHARD_RAGDOLL_DYNAMIC or KINEMATIC. A ragdoll that turns dynamic keeps the velocities it was moving with. */
    ShardResult (SHARD_CALL *set_mode)(ShardPluginCtx ctx, ShardRagdoll ragdoll, uint32_t mode);

    /* The pose of the parts, in their order : writes up to `capacity` of them and their number into *count */
    ShardResult (SHARD_CALL *get_pose)(ShardPluginCtx ctx, ShardRagdoll ragdoll, ShardRagdollPose* out, uint32_t capacity, uint32_t* count);
    /* Teleports every part and stops it. `count` is the number of parts. */
    ShardResult (SHARD_CALL *set_pose)(ShardPluginCtx ctx, ShardRagdoll ragdoll, const ShardRagdollPose* poses, uint32_t count);
    /* A kinematic ragdoll : gives the parts the velocities that bring them to `poses` in `seconds`. Call it every fixed step with the step's
     * duration : a part keeps its velocity until the next call. SHARD_E_INVALID_ARG : the ragdoll is dynamic. */
    ShardResult (SHARD_CALL *drive_kinematic)(ShardPluginCtx ctx, ShardRagdoll ragdoll, const ShardRagdollPose* poses, uint32_t count, float seconds);
    /* A dynamic ragdoll : motors hold each joint at the angle it has in `poses` (the root is not driven), within their torque : an animated
     * character that still reacts to what hits it. The targets stay until the next call. `poses` NULL (and `count` 0) : motors off, `motor`
     * may then be NULL. */
    ShardResult (SHARD_CALL *drive_motors)(ShardPluginCtx ctx, ShardRagdoll ragdoll, const ShardRagdollMotor* motor,
                                           const ShardRagdollPose* poses, uint32_t count);

    /* `linear` and `angular` : either may be NULL */
    ShardResult (SHARD_CALL *get_velocity)(ShardPluginCtx ctx, ShardRagdoll ragdoll, uint32_t part, float linear[3], float angular[3]);
    /* The same velocity for every part (a character that was running when it was hit) ; either may be NULL to leave it */
    ShardResult (SHARD_CALL *set_velocity)(ShardPluginCtx ctx, ShardRagdoll ragdoll, const float linear[3], const float angular[3]);
    /* `point` in the world ; NULL : at the centre of mass of the part */
    ShardResult (SHARD_CALL *add_impulse)(ShardPluginCtx ctx, ShardRagdoll ragdoll, uint32_t part, const float impulse[3], const float point[3]);

    /* Whether any part is awake : a ragdoll at rest falls asleep and its pose stops changing */
    ShardResult (SHARD_CALL *is_active)(ShardPluginCtx ctx, ShardRagdoll ragdoll, int32_t* out);
    ShardResult (SHARD_CALL *activate)(ShardPluginCtx ctx, ShardRagdoll ragdoll);
} ShardRagdollApi;

#ifdef __cplusplus
}
#endif

#endif /* SHARD_RAGDOLL_H */
