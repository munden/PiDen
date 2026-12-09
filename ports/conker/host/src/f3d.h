// Display-list interpreter of the PiDen build (F3DEX2 with Rare's changes, "F3DEX2CBFD", plus the RDP).
#pragma once
#include <cstdint>
#include <vector>

namespace f3d {

struct Config {
    int frame_w = 320, frame_h = 240;   // pixel size of the picture of the main framebuffers (4:3)
};

struct FrameStats {
    uint32_t cmds, draws, tris, verts, rects, tex_binds;
};

void init(uint8_t* rdram, const Config& cfg);
void shutdown();

// Runs one RSP graphics task's display list (address in game memory, KSEG0 or physical).
void run_task(uint32_t dl_addr);

// Which render target to show for a VI origin (physical address); -1 if none has been drawn there.
// w, h = the N64 size of that framebuffer.
int  target_for_origin(uint32_t origin, int* w, int* h);
void end_frame();                  // texture cache aging, statistics
const FrameStats& frame_stats();
void reset_frame_stats();

}  // namespace f3d
