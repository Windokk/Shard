#pragma once

// On a laptop with two GPUs, Windows runs a program on the integrated one unless it asks otherwise. NVIDIA and AMD drivers read
// these exports from the executable itself (a DLL's are ignored), so include this in exactly one .cpp of each program that draws.
// A per-program choice made in Windows' graphics settings still wins.
#ifdef _WIN32
extern "C" {
    __declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif
