// Based on https://github.com/Pintea/save_dds
// Licensed under the MIT License.

#pragma once

#include <filesystem>

namespace dds
{
    // 24bpp is saved as DXT1
    // 32bpp is saved as DXT5
    // Note: no mipmap support currently
    bool savedds(std::filesystem::path& path, const unsigned char* pData, int width, int height, int bpp);
}
