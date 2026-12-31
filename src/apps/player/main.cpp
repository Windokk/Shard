#include "engine/core/config/cvar.hpp"
#include "engine/world/engine.hpp"
#include "engine/world/world_manager.hpp"
#include "engine/assets/resources_manager.hpp"
#include "engine/game_module.hpp"
#include "engine/plugins/manager.hpp"
#include "engine/platform/windowing/sdl/sdl_platform.hpp"
#include "engine/platform/hardware/prefer_discrete_gpu.hpp"
#include "apps/player/player_window.hpp"

using namespace Shard;
using namespace Shard::Engine;
using namespace Shard::Engine::Core;
using namespace Shard::Engine::Rendering;
using namespace Shard::Engine::Input;
using namespace Shard::Engine::Objects::Components;
using namespace Shard::Engine::Objects;
using namespace Shard::Game;

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <map>
#include "engine/renderer/rhi/gpu_memory.hpp"
#include "engine/renderer/rhi/render_thread.hpp"
#include "engine/renderer/rhi/resources/texture/image_export.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include <vector>
#include "engine/platform/hardware/system_info.hpp"
#include "engine/core/diagnostics/profiler.hpp"
#include <iostream>
#include <optional>
#include "engine/core/determinism/determinism.hpp"
#include "engine/platform/replay/input_replay.hpp"
#include "engine/platform/windowing/sdl/sdl_window.hpp"
#include "engine/replay_session.hpp"
#include "engine/world/time_manager.hpp"

Debugging::Level minDebugLevel = Debugging::Level::Log;
std::string mainModuleLib = "";
Shard::Engine::PluginStartupOptions pluginOptions;

std::optional<ViewMode> debugViewMode;

int maxFrames = -1;

bool benchmark = false;
int benchWarmup = 120;

std::string screenshotPath;

// Record and replay make the run deterministic: every frame is one fixed step, so the clock no longer drives the simulation.
std::string recordPath;
std::string replayPath;
std::optional<uint64_t> seedArgument;
uint64_t checkEvery = 60;

bool ParseViewMode(const std::string& name, ViewMode& out)
{
    static const struct { const char* name; ViewMode mode; } modes[] = {
        { "lit", ViewMode::Lit },
        { "unlit", ViewMode::Unlit },
        { "wireframe", ViewMode::Wireframe },
        { "shaded-wireframe", ViewMode::ShadedWireframe },
        { "normals", ViewMode::Normals },
        { "depth", ViewMode::Depth },
        { "uvs", ViewMode::UVs },
        { "gi", ViewMode::GlobalIllumination },
        { "ssao", ViewMode::SSAO },
        { "lightmap-uvs", ViewMode::LightmapUVs },
        { "shadow-cascades", ViewMode::ShadowCascades },
    };

    for (const auto& m : modes)
    {
        if (name == m.name)
        {
            out = m.mode;
            return true;
        }
    }
    return false;
}

EngineCreationSettings ComputeEngineSettings(int argc, char* argv[]) {
    {
        std::vector<std::string> cvarWarnings;
        Shard::Engine::Core::CVarRegistry::Global().ParseCommandLine(argc, argv, &cvarWarnings);
        for (const std::string& w : cvarWarnings) std::cerr << "[WARNING] " << w << std::endl;
    }
    Engine::Core::EngineCreationSettings settings;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            settings.windowWidth = std::stoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            settings.windowHeight = std::stoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--fullscreen") == 0) {
            settings.fullscreen = true;
        }
        else if (strcmp(argv[i], "--vsync") == 0 && i + 1 < argc) {
            settings.vsync = atoi(argv[++i]) != 0;
        }
        else if (strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            settings.project = argv[++i];
        }
        else if (strcmp(argv[i], "--bench") == 0) {
            benchmark = true;
        }
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshotPath = argv[++i];
        }
        else if (strcmp(argv[i], "--bench-warmup") == 0 && i + 1 < argc) {
            benchWarmup = std::stoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--world") == 0 && i + 1 < argc) {
            settings.startWorld = argv[++i];
        }
        else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) {
            settings.scriptFile = argv[++i];
        }
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            maxFrames = std::stoi(argv[++i]);
        }
        else if (strcmp(argv[i], "--gravity") == 0 && i + 3 < argc) {
            float x = std::stof(argv[++i]);
            float y = std::stof(argv[++i]);
            float z = std::stof(argv[++i]);
            settings.gravity = glm::vec3(x, y, z);
            settings.overrideGravity = true;
        }
        else if (strcmp(argv[i], "--debug") == 0 && i + 1 < argc) {
            std::string level = argv[++i];
            if (level == "log") {
                minDebugLevel = Debugging::Level::Log;
            } else if (level == "info") {
                minDebugLevel = Debugging::Level::Info;
            } else if (level == "warning") {
                minDebugLevel = Debugging::Level::Warning;
            } else if (level == "error") {
                minDebugLevel = Debugging::Level::Error;
            } else if (level == "fatal") {
                minDebugLevel = Debugging::Level::Fatal;
            } else {
                std::cerr << "Unknown debug level: " << level << ". Using default (Log).\n";
            }
        }
        else if (strcmp(argv[i], "--view-mode") == 0 && i + 1 < argc) {
            std::string name = argv[++i];
            ViewMode mode;
            if (ParseViewMode(name, mode))
                debugViewMode = mode;
            else
                std::cerr << "Unknown view mode: " << name << ". Use lit, unlit, wireframe, shaded-wireframe, normals, depth, uvs, gi or ssao." << std::endl;
        }
        else if (strcmp(argv[i], "--record") == 0 && i + 1 < argc) {
            recordPath = argv[++i];
        }
        else if (strcmp(argv[i], "--replay") == 0 && i + 1 < argc) {
            replayPath = argv[++i];
        }
        else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seedArgument = std::stoull(argv[++i]);
        }
        else if (strcmp(argv[i], "--check-every") == 0 && i + 1 < argc) {
            checkEvery = std::stoull(argv[++i]);
        }
        else if(strcmp(argv[i], "--game") == 0 && i + 1 < argc){
            mainModuleLib = argv[++i];
        }
        else if (const int taken = Engine::ParsePluginArgument(argc, argv, i, pluginOptions); taken > 0) {
            i += taken - 1;
        }
        else if(strcmp(argv[i], "--api") == 0 && i + 1 < argc){
            std::string api = argv[++i];
            if(api == "opengl")
                settings.api = 0;
            if(api == "vulkan")
                settings.api = 1;
            if(api == "dx11")
                settings.api = 2;
            if(api == "dx12")
                settings.api = 3;
        }
    }

    return settings;
}

void early_crash(){
    if (maxFrames >= 0) {
        std::cout << "Shard Engine has crashed." << std::endl;
        std::exit(1);
    }

    std::cout << "Shard Engine has crashed. Press Enter to exit..." << std::endl;
    std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    std::cin.get();
    std::terminate();
}

int main(int argc, char* argv[]) {

    EngineCreationSettings engineSettings = ComputeEngineSettings(argc, argv);
    engineSettings.readOnly = maxFrames >= 0;

    Engine::Core::Platform::ReplayData replay;
    const bool playing = !replayPath.empty();
    const bool recording = !recordPath.empty();
    if (playing) {
        std::string error;
        if (!Engine::Core::Platform::ReplayData::Load(replayPath, replay, error)) {
            std::cerr << error << std::endl;
            early_crash();
        }
        if (engineSettings.startWorld.empty())
            engineSettings.startWorld = replay.world;
        if (maxFrames < 0) {
            maxFrames = int(replay.Length());
            engineSettings.readOnly = true;
        }
    }
    if (playing || recording) {
        engineSettings.deterministic = true;
        engineSettings.readOnly = true;
        engineSettings.seed = seedArgument ? seedArgument : (playing ? std::optional<uint64_t>(replay.seed) : std::optional<uint64_t>(1));
    }
    else if (seedArgument) {
        engineSettings.seed = seedArgument;
    }

    if(engineSettings.project == ""){
        std::cerr<<"No project specified, aborting..."<<std::endl;
        early_crash();
    }

    
    EngineInstance* engine = &EngineInstance::GetInstance();

    Engine::Core::SetEngine(engine);
    Engine::Debugging::SetLogger(&Engine::Debugging::Logger::GetInstance());

    pluginOptions.host = Engine::Plugins::Host::Player;
    pluginOptions.gameModule = mainModuleLib;
    pluginOptions.project = engineSettings.project;
    pluginOptions.deterministic = engineSettings.deterministic;
    pluginOptions.readOnly = engineSettings.readOnly;
    pluginOptions.strictLock = playing;
    if (!Engine::StartPlugins(pluginOptions)) {
        early_crash();
    }
    if (playing && !replay.plugins.empty()) {
        const Engine::Plugins::PluginSetDiff diff = Engine::Plugins::ComparePluginSets(Engine::Plugins::PluginManager::Get().SimulationPluginSet(), Engine::Plugins::PluginSetFromLines(replay.plugins));
        if (!diff.Same()) {
            std::cerr << "The replay was recorded with other plugins than the ones loaded now : " << diff.Describe() << std::endl;
            early_crash();
        }
    }

    engineSettings.platform = new Shard::Engine::Core::Platform::SDLPlatform<Shard::Game::Core::Platform::PlayerWindow>();

    Engine::Core::GetEngine().Init(engineSettings);

    if (Engine::Core::GetEngine().GetWorldManager()->GetLoadedWorldCount() == 0) {
        std::cerr << "No world was loaded, aborting..." << std::endl;
        early_crash();
    }

    if (debugViewMode)
    {
        DebugViewState debugView;
        debugView.mode = *debugViewMode;
        Engine::Core::GetEngine().GetRenderer()->SetDebugView(debugView);
    }

    Engine::Core::GetEngine().SetPlayMode(true);

    Engine::Core::ReplaySession session;
    Engine::Core::Platform::SDLWindow* sdlWindow = dynamic_cast<Engine::Core::Platform::SDLWindow*>(Engine::Core::GetEngine().GetWindow());
    const float fixedStep = Engine::Core::GetEngine().GetTimeManager()->GetFixedDeltaTime();
    if (playing || recording) {
        if (!sdlWindow) {
            std::cerr << "--record / --replay need the SDL window" << std::endl;
            early_crash();
        }
        if (playing && replay.fixedStep > 0.0f && replay.fixedStep != fixedStep) {
            std::cerr << "The replay was recorded with a fixed step of " << replay.fixedStep << " s, the project has " << fixedStep << " s" << std::endl;
            early_crash();
        }
        session.SetCheckInterval(checkEvery);
        session.onState = [](const Engine::Core::SimulationStateHash& state) { std::cout << "[STATE] " << state.Describe() << std::endl; };
        if (playing) {
            sdlWindow->SetOSInputSuppressed(true);
            session.Play(replay);
        }
        else
            session.Record(*sdlWindow, *engineSettings.seed, fixedStep, engineSettings.startWorld);
    }

    int frames = 0;
    std::vector<float> frameTimes;
    Engine::Debugging::FrameProfile profileSum;
    std::map<std::string, std::vector<float>> gpuSamples;     // the time of each pass, one value a measured frame
    uint64_t gpuSeen = 0;
    while (!Engine::Core::GetEngine().ShouldEnd()) {
        if (maxFrames >= 0 && frames >= maxFrames) break;
        const auto frameStart = std::chrono::steady_clock::now();
        session.BeforeFrame(uint64_t(frames), [&](const Engine::Core::Platform::OSEvent& event) { sdlWindow->PostEvent(event); });
        if (!Engine::Core::GetEngine().Run()) break;
        session.AfterFrame(Engine::Core::GetEngine());
        if (session.Diverged()) break;
        if (benchmark && frames >= benchWarmup)
            frameTimes.push_back(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - frameStart).count());
        if (benchmark && frames >= benchWarmup) {
            const auto& p = Engine::Core::GetEngine().GetProfiler()->GetLastFrameProfile();
            for (size_t c = 0; c < Engine::Debugging::kProfileCategoryCount; c++) profileSum.categoryMs[c] += p.categoryMs[c];
            for (size_t c = 0; c < Engine::Debugging::kRenderSubSampleCount; c++) profileSum.renderSubMs[c] += p.renderSubMs[c];
            if (auto* gpu = Engine::Core::GetEngine().GetRenderer()->GetRendererAPI()->GetGpuProfiler(); gpu && gpu->LatestSequence() != gpuSeen) {
                gpuSeen = gpu->LatestSequence();
                std::map<std::string, float> frame;
                for (const auto& t : gpu->Latest()) frame[t.name] += float(t.ms);
                for (const auto& [name, ms] : frame) gpuSamples[name].push_back(ms);
            }
        }
        frames++;
    }

    int replayResult = 0;
    if (playing || recording) {
        session.Finish(Engine::Core::GetEngine());
        if (session.Diverged()) {
            std::cerr << "[REPLAY FAILED] " << session.Report() << std::endl;
            replayResult = 2;
        }
        else if (playing)
            std::cout << "[REPLAY] " << session.ChecksPassed() << " state check(s) matched" << std::endl;
        if (recording) {
            std::string error;
            Engine::Core::Platform::ReplayData recorded = session.TakeRecording();
            recorded.plugins = Engine::Plugins::PluginSetToLines(Engine::Plugins::PluginManager::Get().SimulationPluginSet());
            if (recorded.Save(recordPath, error))
                std::cout << "[REPLAY] recorded " << frames << " frames to " << recordPath << std::endl;
            else {
                std::cerr << error << std::endl;
                replayResult = 1;
            }
        }
    }

    if (!screenshotPath.empty()) {
        std::vector<uint8_t> pixels;
        auto viewport = Engine::Core::GetEngine().GetRenderer()->GetViewportFramebuffer();
        Engine::Rendering::RenderThread::Get().Flush();     // flush so the last frame is drawn before readback
        if (viewport && Engine::Rendering::OnGraphicsThread([&] { return viewport->ReadPixelsRGBA8(pixels); }))
        {
            // ReadPixelsRGBA8 returns the top row first, WritePNG expects the bottom row first. Flip back or the PNG is upside down.
            const size_t rowBytes = size_t(viewport->GetWidth()) * 4;
            for (size_t y = 0; y < size_t(viewport->GetHeight()) / 2; y++)
                std::swap_ranges(pixels.begin() + y * rowBytes, pixels.begin() + (y + 1) * rowBytes, pixels.begin() + (size_t(viewport->GetHeight()) - 1 - y) * rowBytes);
            Engine::Rendering::ImageExport::WritePNG(Filesystem::Path(screenshotPath), viewport->GetWidth(), viewport->GetHeight(), 4, pixels.data());
        }
        else
            std::cerr << "Screenshot failed" << std::endl;
    }

    if (benchmark && !frameTimes.empty()) {
        std::vector<float> sorted = frameTimes;
        std::sort(sorted.begin(), sorted.end());
        double sum = 0.0;
        for (float t : sorted) sum += t;
        const double avg = sum / sorted.size();
        const float p99 = sorted[std::min(sorted.size() - 1, size_t(sorted.size() * 0.99))];
        std::cout << "[BENCH] frames " << sorted.size() << " avg " << avg << " ms (" << 1000.0 / avg << " fps), median " << sorted[sorted.size() / 2]
                  << " ms, p99 " << p99 << " ms, worst " << sorted.back() << " ms" << std::endl;
        for (size_t c = 0; c < Engine::Debugging::kProfileCategoryCount; c++)
            std::cout << "[BENCH]   " << Engine::Debugging::ProfileCategoryName((Engine::Debugging::ProfileCategory)c) << " " << profileSum.categoryMs[c] / sorted.size() << " ms" << std::endl;
        for (size_t c = 0; c < Engine::Debugging::kRenderSubSampleCount; c++)
            std::cout << "[BENCH]     render/" << Engine::Debugging::RenderSubSampleName((Engine::Debugging::RenderSubSample)c) << " " << profileSum.renderSubMs[c] / sorted.size() << " ms" << std::endl;
        // The median beside the mean : another program on the GPU only moves the mean
        for (auto& [name, samples] : gpuSamples) {
            std::sort(samples.begin(), samples.end());
            double total = 0.0;
            for (float ms : samples) total += ms;
            std::cout << "[BENCH]   gpu/" << name << " " << total / samples.size() << " ms, median " << samples[samples.size() / 2] << " ms" << std::endl;
        }
        if (Engine::Rendering::RenderThread::Get().IsRunning()) {
            const auto t = Engine::Rendering::RenderThread::Get().GetStats();
            std::cout << "[BENCH] render thread : " << t.averageFrameMs << " ms per frame, busy " << t.busyFraction * 100.0 << "%, simulation waited "
                      << t.averageWaitMs << " ms per frame, parked in invokes " << t.averageInvokeMs << " ms" << std::endl;
        } else {
            std::cout << "[BENCH] no render thread" << std::endl;
        }
        {
            const auto stats = Engine::Core::GetEngine().GetProfiler()->GetStats();
            std::cout << "[BENCH] scene : " << stats.cmds << " draw commands, " << stats.primitives << " indices, " << stats.vertices << " vertices, " << stats.actors << " actors" << std::endl;
        }
        std::cout << "[BENCH] graphics calls from the wrong thread : " << Engine::Rendering::RenderThread::Get().WrongThreadCount() << std::endl;
        std::cout << "[BENCH] gpu memory (engine) " << Engine::Rendering::GpuMemory::Report() << std::endl;
        std::cout << "[BENCH] ram " << Engine::Core::Platform::ProcessMemoryUsage() / (1024.0 * 1024.0) << " MB, vram "
                  << Engine::Core::GetEngine().GetRenderer()->GetGpuMemoryStatus().usedBytes / (1024.0 * 1024.0) << " MB" << std::endl;
    }

    Engine::Core::GetEngine().Destroy();

    Engine::StopPlugins();

    if (maxFrames >= 0) {
        std::cout << "Rendered " << frames << " frames, shut down cleanly." << std::endl;
        return replayResult;
    }

    std::cout << "Shard Engine has finished. Press Enter to exit..." << std::endl;
    std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    std::cin.get();

    return replayResult;
}