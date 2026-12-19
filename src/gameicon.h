// The game's icon, read from the imported DUCKHUNT.EXE.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Icon {
    int w = 0, h = 0;
    std::vector<uint32_t> argb;  // 0xAARRGGBB, top row first
};

bool extractGameIcon(const std::string& exePath, Icon& icon);
Icon scaleIcon(const Icon& src, int factor);  // nearest-neighbour, keeps the pixel art crisp
