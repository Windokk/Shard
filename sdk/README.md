# Shard SDK

What a plugin built outside the engine needs : the headers of the C ABI, a header-only C++ layer over it, a CMake package and a template. A plugin built with it links nothing of the engine and loads in every engine of the same ABI major (and a minor at least its own), whatever compiler built either side.

```
sdk/
  VERSION                   the SDK's version = the C ABI's revision (major.minor.patch)
  include/shard/            the C ABI : C11 and C++17, plain C
  include/shard/cpp/        the C++ SDK : header-only C++17, compiled into the plugin
  cmake/                    find_package(ShardSDK) and shard_sdk_add_plugin
  bin/ShardPkg              packs and signs a plugin (installed SDK only : the engine's build makes it)
  templates/plugin/         a plugin to start from
```

In short : a plugin and the engine cannot share C++ objects, so they talk through plain C functions (the **C ABI**, `include/shard/`). Writing those calls by hand is long, so the **C++ SDK** (`include/shard/cpp/`) wraps them in classes and lambdas, and is compiled into your plugin. It adds no run-time cost to a simple loop ; the few things that can slow a plugin down are listed in `docs/docs/concepts/plugins.md` ("Does the SDK make a plugin slower ?"). Use the C++ SDK by default, and the C headers directly only for a hot spot or from a language other than C++.

Get it with `cmake --install build --component sdk --prefix <dir>` (it lands in `<dir>/sdk`) or the `ShardSDKArchive` target (`build/shard-sdk-<version>.zip`). This folder of the repository is an SDK too. Start with `docs/docs/tutorials/write-a-game-with-the-sdk.md` ("Write a game with the SDK") ; the reference is `docs/docs/api_reference.md` (generated from these headers), the concepts are in `docs/docs/concepts/plugins.md` ("The C ABI and the SDK"), and the plan and its decisions in `docs/design-notes/c-abi-sdk.fr.md`.

## The C ABI

| Header | Content |
|---|---|
| `shard.h` | every header below |
| `shard_abi.h` | versions (`SHARD_ABI_MAJOR/MINOR`), `ShardResult`, `ShardStr`, `ShardPluginCtx`, `ShardState`, log levels |
| `shard_host.h` | `ShardHostApi` (what the host gives), `ShardPluginInfo` and `ShardPluginCallbacks` (what the plugin returns), `shard_plugin_entry` |
| `shard_plugin.h` | `shard.plugin` 1.1 : the plugin's id, version, folder, host, permissions |
| `shard_cvars.h` | `shard.cvars` 1.0 : variables the plugin owns (bool, int, float, string) |
| `shard_commands.h` | `shard.commands` 1.1 : console commands ; running a console line |
| `shard_components.h` | `shard.components` 1.4 : component types described field by field (an ECS component and an actor component at once) ; blobs, text and asset fields ; in a script, references to other actors and strings the plugin owns ; `on_added` / `on_removed` / `on_changed` |
| `shard_ecs.h` | `shard.ecs` 1.1 : queries, component access and structural changes, from a system ; the engine's components it can read ; moving an actor |
| `shard_systems.h` | `shard.systems` 1.0 : systems in the scheduler's phases |
| `shard_events.h` | `shard.events` 1.1 : events by name |
| `shard_hooks.h` | `shard.hooks` 1.0 : the engine's hooks, by name |
| `shard_services.h` | `shard.services` 1.0 : tables of functions plugins offer each other |
| `shard_extensions.h` | `shard.extensions` 1.0 : asset validators, asset types, asset importers |
| `shard_content.h` | `shard.content` 1.0 : the modules' content (`mod://`, logical paths) |
| `shard_state.h` | `shard.state` 1.0 : what survives a hot reload |
| `shard_actors.h` | `shard.actors` 1.2 : the actors of a world : pose, hierarchy, tags, creating and finding, the engine's components as JSON ; stable ids, world bounds, finding in a sphere or a box |
| `shard_scripts.h` | `shard.scripts` 1.2 : a plugin's classes living on actors, called back as the engine's own scripts are ; physics contacts ; running in the editor's edit mode, told of the fields the inspector edits |
| `shard_input.h` | `shard.input` 1.1 : keyboard, mouse and gamepads, polled ; the events of the frame, modifiers, clipboard, cursor shape, text input, capturing the input for a UI |
| `shard_physics.h` | `shard.physics` 1.2 : velocities, forces, impulses, gravity and ray casts ; every hit of a ray, overlaps, sweeps, static colliders without an actor (voxel chunks, navigation obstacles, terrain tiles as height fields) |
| `shard_ragdoll.h` | `shard.ragdoll` 1.0 : bodies joined by limited joints : falling characters, chains, animation driven by motors, posing a skinned mesh from the result |
| `shard_audio.h` | `shard.audio` 1.0 : playing the sound of an actor, one shot sounds |
| `shard_worlds.h` | `shard.worlds` 1.1 : loading a world, spawning a prefab by name ; the loaded worlds |
| `shard_editor.h` | `shard.editor` 1.5 : panels, menu items, toolbar buttons, inspectors, viewport gizmos, viewport tools and the selection of the editor, drawn with a set of widgets (`ShardUiApi`, `ShardGizmoApi`) ; a drawing canvas (lines, shapes, text, images, mouse and keys) for node graphs, undo entries, asset openers and templates. Offered by the editor only |
| `shard_jobs.h` | `shard.jobs` 1.0 : the engine's worker threads : jobs, parallel loops, handing a result back to the main thread |
| `shard_timers.h` | `shard.timers` 1.0 : delays, repeating timers, coroutines and event latches, run by the simulation in the fixed step |
| `shard_time.h` | `shard.time` 1.0 : the frame, fixed step and simulation time, the time scale, a hash of the simulation state (to check a replay or a network peer) |
| `shard_assets.h` | `shard.assets` 1.0 : the project's assets by path or id : listing, reading and writing files, reading the triangles of a mesh and the pixels of an image |
| `shard_reflect.h` | `shard.reflect` 1.0 : the component and event types with their fields, and functions plugins register and call by name (the blocks of a visual script) |
| `shard_net.h` | `shard.net` 1.0 : UDP and TCP sockets, polled at the start of the frame. A plugin declares the permission `net` |
| `shard_render.h` | `shard.render` 1.1 : meshes, textures and materials made by the plugin, objects drawn in the world, instanced and sprite batches (particles), skinned meshes, a 2D overlay over the viewport (a UI), the camera |
| `shard_debug.h` | `shard.debug` 1.0 : lines, shapes and texts drawn for a duration (paths, volumes, forces) |
| `shard_experimental.h` | `shard.experimental.world_ecs` 0.1 : the engine's entities from the main thread. No compatibility promise |

A plugin sets `"abi": "c1"` in its `shard-plugin.json` and exports `shard_plugin_entry` (`shard_sdk_add_plugin` and `SHARD_C_PLUGIN` do both). In the engine's repository, `tests/plugin_fixtures/c_plugin/c_plugin.c` is a plugin in C that uses every interface, `tests/plugin_fixtures/sdk_spin/spin.cpp` one in C++, and `tests/plugin_fixtures/game_scripts` a game of several files with the gameplay layer.

## The C++ SDK

`#include <shard/game.hpp>` and write your game as classes : `Shard::Script` for what lives on an actor (`OnPlay`, `OnTick(dt)`...), `Shard::Actor` and `Shard::Scene` for the world, `Shard::Input` for the keyboard, mouse and pads, `Shard::Physics`, `Shard::Audio` and `Shard::Worlds` for rays, sounds and loading, `Shard::Random` for numbers a replay reproduces, `SHARD_EDITOR_PANEL` for a window in the editor, the maths of `shard/cpp/math.hpp`. The fields of a script are declared in its class, one by one, with `SHARD_FIELD(float, power, Range(0.f, 10.f), Tooltip("..")) = 3.f;` (`shard/cpp/field.hpp`), and the engine's components are typed handles (`actor.Add<Shard::Model>().SetMesh(mesh)`, `shard/cpp/engine_components.hpp`). Each source file registers its own scripts, components and systems with a line at its bottom (`SHARD_REGISTER_SCRIPT`, `SHARD_DEFINE_COMPONENT`, `SHARD_ON_LOAD`, see `shard/cpp/registry.hpp`), so a game is as many files as you like and `SHARD_GAME_MODULE()` in one of them. For a plugin that is not a game, derive from `Shard::Plugin` and end with `SHARD_C_PLUGIN(YourClass)`. The C++ layer uses the standard library freely : it is compiled into the plugin and nothing of it crosses the ABI. Every callback catches what the plugin throws.

A C++ plugin built against the engine's own headers (`"abi": "cpp"`) uses the same wrappers for what those headers do not offer a plugin (colliders, undo entries, viewport tools...) after `Shard::Engine::Plugins::AttachSdk(ctx)` in `OnLoad` : see "The SDK in a C++ plugin" in `docs/docs/concepts/plugins.md`.

## Revisions

| ABI | Added |
|---|---|
| 1.0 | the entry point, the callbacks, and the interfaces plugin, cvars, commands, components, ecs, systems, events, hooks, services, extensions, content, state |
| 1.1 | `shard.plugin` 1.1 : `host`, `has_permission` |
| 1.2 | `shard.components` 1.1 : blobs (`SHARD_FIELD_BLOB`, `blob_create` / `blob_data` / `blob_resize` / `blob_free`) ; `shard.events` 1.1 : `describe` ; `ShardHostApi::engineVersion` filled |
| 1.3 | `shard.components` 1.2 : text and asset fields (`SHARD_FIELD_STRING`, `SHARD_FIELD_ASSET`, `string_set` / `string_get`) ; `shard.ecs` 1.1 : `set_local_transform`, a system moves the actor behind an entity |
| 1.4 | `shard.scripts` 1.0, `shard.actors` 1.0, `shard.input` 1.0 : gameplay classes on actors, the world, the keyboard ; the C++ gameplay layer (`shard/game.hpp`) |
| 1.5 | `shard.physics` 1.0, `shard.audio` 1.0, `shard.worlds` 1.0, `shard.editor` 1.0 ; `shard.scripts` 1.1 : `on_contact_*`, `text_get` / `text_set` ; `shard.components` 1.3 : `SHARD_FIELD_ACTOR`, `SHARD_FIELD_ACCESSOR` ; `shard.plugin` 1.2 : `random_stream` |
| 1.6 | `shard.editor` 1.1 : many more widgets (tabs, tables, menus, popups, groups, disabled sections...), menu items, toolbar buttons, inspectors, gizmos over the viewport, the selection, notifications ; a sandboxed plugin may use it with the permission `editor` |
| 1.7 | the base for particle systems, AI and navigation, voxels, a runtime UI, animation, networking and visual scripting. New : `shard.jobs`, `shard.time`, `shard.assets`, `shard.reflect`, `shard.net`, `shard.render`, `shard.debug` 1.0. Grown : `shard.physics` 1.1 (queries, colliders), `shard.input` 1.1 (events, clipboard, cursor, capture), `shard.actors` 1.2 (stable ids, spatial queries), `shard.components` 1.4 (lifecycle callbacks), `shard.scripts` 1.2 (edit mode, field changes), `shard.worlds` 1.1, `shard.commands` 1.1 (`execute`), `shard.editor` 1.2 (canvas, undo, asset openers and templates). Limits : no texture arrays, a 2D clip mask is its bounding rectangle, sprites and overlays are drawn by OpenGL (bindless textures) and Vulkan alike, the overlay of a Vulkan frame repacking its geometries every frame. The sandbox (WebAssembly) offers `time` (the simulation's clock only), `assets` (the project's files, with `fs.read:project` and `fs.write:project`), `jobs` (run one after the other on the main thread : no parallelism) and `debug` ; not `reflect`, `net` and `render` yet : native plugins only |
| 1.8 | `shard.timers` 1.0 : delays (`after`), repeating timers (`every`), coroutines (`start`, a step function that says how long to sleep) and event latches, advanced by the simulation in the fixed step. The sandbox (WebAssembly) offers it |
| 1.10 | `shard.assets` 1.1 : `mesh_skin_read`, the skeleton and skin weights of a skinned FBX ; the FBX importer takes every mesh of a file (their material slots follow one another) and `shard.render`'s `mesh_from_asset` of a skinned model gives a mesh `object_set_pose` can pose ; the GPU skins it (the engine's geometry shaders have a `SKINNED` variant that reads the frame's bone matrices) |
| 1.11 | `shard.extensions` 1.1 : an asset type has a name, an accent colour and an icon in the content browser (`ShardAssetTypeItem::displayName`, `accent`, `icon`) ; `shard.components` 1.5 and `shard.scripts` 1.3 : `ShardFieldHint`, a string field takes the project files of some extensions dropped on it in the inspector (alone or as a `;` list) ; `shard.scripts` 1.3 : `ShardScriptDesc::displayName`, the name the editor shows for a script, and `category`, its submenu in Add Component (`shard.components` 1.5 : `ShardComponentDesc::displayName` and `category` too) ; `shard.editor` 1.3 : `add_actor_template` (entries of the world tree's Create menus), `add_asset_action` (content browser context menu), `add_actor_action` (world tree context menu), and `/` in the label of `add_asset_template` makes submenus. The sandbox refuses the three new ones |
| 1.12 | `shard.editor` 1.4 : drop hooks (`add_drop_handler` : a plugin takes the assets dropped on the viewport, the world tree, the content browser or the Properties panel before the editor does), custom asset editors (`add_asset_editor`, `set_asset_editor_dirty`, `open_asset_editor` : one window per open asset of the plugin's extension, with a dirty mark, Ctrl+S and an unsaved changes question) ; a `"shard.asset"` drag and drop payload of `ShardUiApi` is an asset dragged from or to the content browser. Not offered to sandboxed plugins |
| 1.13 | `shard.ragdoll` 1.0 : ragdolls (capsule, box and sphere parts joined by swing and twist limits), kinematic and motor driven poses, impulses ; the queries of `shard.physics` find their parts ; `shard/cpp/ragdoll.hpp` builds one from the skeleton of a skinned model and gives the bone matrices back. Native plugins only |
| 1.14 | `shard.physics` 1.2 : `SHARD_COLLIDER_HEIGHTFIELD`, a terrain tile as a grid of heights (about 2 bytes a sample instead of ~30 for a mesh) with holes (a height that is not finite) and a material index per cell, reported in the `box` of a hit, its cell in `triangle` ; `Shard::Collider::Heightfield` / `UpdateHeightfield`. The fields sit at the end of `ShardColliderDesc`, a plugin built for 1.13 keeps working ; `shard.render` 1.1 : `SHARD_TEXTURE_R16`, a 16 bit normalized channel (OpenGL and Vulkan) |
| 1.15 | `shard.editor` 1.5 : viewport tools (`add_viewport_tool`, `set_viewport_tool_active`, `ShardViewportInput`) : a mode of the viewport (listed in its mode dropdown) that gives the mouse of the viewport to a plugin (a ray under the cursor with a double precision origin, buttons, wheel, modifiers) and lets it draw its cursor over the scene ; the camera keeps the right button and W A S D meanwhile. `Shard::ViewportTool` in `shard/cpp/editor.hpp`. Not offered to sandboxed plugins |
| 1.16 | `shard.physics` 1.3 : world queries with double precision positions for planet-scale worlds (`raycast_d`, `raycast_all_d`, `overlap_*_d`, `sweep_*_d`, `ShardWorldHit` ; `Physics::RaycastWorld` and the like in `shard/cpp/physics.hpp`). `shard.render` 1.2 : texture arrays (`ShardTextureDesc.layers > 1`, one layer updated at a time, sampled with a `sampler2DArray` ; `Texture::CreateArray` / `UpdateLayer`), and `ShardCameraInfo.infiniteFarPlane`. The depth convention is now reversed-Z : a view's depth is 1 at the near plane and 0 at the far one |
| 1.17 | `shard.editor` 1.6 : `set_keyboard_focus_here` of `ShardUiApi` (`Ui::SetKeyboardFocusHere`), and `asset_field` (`Ui::AssetField`), the field the editor picks an asset with : a searchable list, drag and drop from the content browser, its selection, reveal and clear. `shard.render` 1.3 : instance batches can sway in the wind and fade with the distance (`windStrength`, `fadeStart`, `fadeEnd` of `ShardInstanceBatchDesc`), and `SHARD_OBJECT_CAST_SHADOWS` is now honoured for them (it was ignored : a batch always cast shadows) |

A copy of the 1.0 headers is frozen in `tests/plugin_fixtures/abi_1_0` : a plugin built against it must keep loading (`tests/plugins/abi_compat_tests.cpp`).

## Rules for changing these headers

* A struct that crosses the boundary starts with `uint32_t structSize` and only ever grows at its end. Tables grow at their end too.
* A change to a struct or a table raises `SHARD_ABI_MINOR`, the interface's minor in `query_interface` (`src/engine/plugins/abi/c_plugin.cpp`) and `VERSION` ; an incompatible change raises the major. Say it in the table of revisions above.
* `tests/plugins/abi_layout_tests.cpp` pins every layout : update it in the same change, deliberately.
* Fixed size types only inside a struct (`int32_t`, `uint64_t`), handles instead of pointers to host objects, no exception across the boundary, every function documents its thread (`any`, `system`, `main`).
* Never edit `tests/plugin_fixtures/abi_1_0`.
* `shard.experimental.*` interfaces promise nothing : major 0, handed out for their exact minor, refused to signed native plugins, not pinned by the layout tests and not counted in `SHARD_ABI_MINOR`. Something moves out of them into a frozen interface (and a new ABI minor) once it has been used enough.
* The comments are the API reference : run `python scripts/gen_api_reference.py` after changing a header (the test `Docs.ApiReference` checks it, and that the revision a header announces is the one the host offers).
