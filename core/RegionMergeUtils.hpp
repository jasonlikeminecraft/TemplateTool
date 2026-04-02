#pragma once
#include "bcf_structs.hpp"
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

struct RegionMergeUtils {
    static constexpr int64_t MAX_BLOCK_COUNT = 32767;

    static constexpr int DIM_X = 144;
    static constexpr int DIM_Y = 376;
    static constexpr int DIM_Z = 144;
    static constexpr int GRID_SIZE = DIM_X * DIM_Y * DIM_Z;
    static constexpr int YZ_PLANE = DIM_Y * DIM_Z;

    static inline int coordIndex(int x, int y, int z) noexcept {
        return x * YZ_PLANE + y * DIM_Z + z;
    }

    static std::vector<BlockRegion> mergeToRegions(const std::vector<BlockGroup>& groups) {
        std::vector<BlockRegion> regions;

        std::unordered_map<PaletteID, std::vector<const BlockGroup*> > groupsByPalette;
        groupsByPalette.reserve(groups.size());
        std::vector<uint8_t> grid(GRID_SIZE, static_cast<uint8_t>(0));

        for (size_t i = 0; i < groups.size(); ++i) {
            const BlockGroup& bg = groups[i];
            groupsByPalette[bg.paletteId].push_back(&bg);
        }

        typedef std::unordered_map<PaletteID, std::vector<const BlockGroup*> >::const_iterator PaletteIt;
        for (PaletteIt it = groupsByPalette.begin(); it != groupsByPalette.end(); ++it) {
            const PaletteID paletteId = it->first;
            const std::vector<const BlockGroup*>& paletteGroups = it->second;
            std::vector<int> occupiedIndices;

            for (size_t groupIndex = 0; groupIndex < paletteGroups.size(); ++groupIndex) {
                const BlockGroup* bg = paletteGroups[groupIndex];
                occupiedIndices.reserve(occupiedIndices.size() + bg->count);
                for (size_t blockIndex = 0; blockIndex < bg->count; ++blockIndex) {
                    const int idx = coordIndex(bg->x[blockIndex], bg->y[blockIndex], bg->z[blockIndex]);
                    if (grid[idx] == 0) {
                        grid[idx] = 1;
                        occupiedIndices.push_back(idx);
                    }
                }
            }

            std::sort(occupiedIndices.begin(), occupiedIndices.end());

            for (size_t occupiedIndexPos = 0; occupiedIndexPos < occupiedIndices.size(); ++occupiedIndexPos) {
                const int idx = occupiedIndices[occupiedIndexPos];
                if (grid[idx] == 0) {
                    continue;
                }

                const int x = idx / YZ_PLANE;
                const int yz = idx - x * YZ_PLANE;
                const int y = yz / DIM_Z;
                const int z = yz - y * DIM_Z;
                const int rowBase = x * YZ_PLANE + y * DIM_Z;

                const Coord startX = static_cast<Coord>(x);
                const Coord startY = static_cast<Coord>(y);
                const Coord startZ = static_cast<Coord>(z);

                Coord maxX = startX;
                int nextXBase = rowBase + YZ_PLANE;
                while (maxX + 1 < DIM_X && grid[nextXBase + z] != 0) {
                    ++maxX;
                    nextXBase += YZ_PLANE;
                }

                Coord maxZ = startZ;
                bool canExpandZ = true;
                while (canExpandZ && maxZ + 1 < DIM_Z) {
                    const int nextZ = maxZ + 1;
                    for (Coord cx = startX; cx <= maxX; ++cx) {
                        const int testIdx = cx * YZ_PLANE + startY * DIM_Z + nextZ;
                        if (grid[testIdx] == 0) {
                            canExpandZ = false;
                            break;
                        }
                    }
                    if (canExpandZ) {
                        ++maxZ;
                    }
                }

                Coord maxY = startY;
                bool canExpandY = true;
                while (canExpandY && maxY + 1 < DIM_Y) {
                    const int nextY = maxY + 1;
                    for (Coord cx = startX; cx <= maxX; ++cx) {
                        const int yBase = cx * YZ_PLANE + nextY * DIM_Z;
                        for (Coord cz = startZ; cz <= maxZ; ++cz) {
                            if (grid[yBase + cz] == 0) {
                                canExpandY = false;
                                break;
                            }
                        }
                        if (!canExpandY) {
                            break;
                        }
                    }
                    if (canExpandY) {
                        ++maxY;
                    }
                }

                BlockRegion region;
                region.paletteId = paletteId;
                region.x1 = startX;
                region.y1 = startY;
                region.z1 = startZ;
                region.x2 = maxX;
                region.y2 = maxY;
                region.z2 = maxZ;
                regions.push_back(region);

                for (Coord cy = startY; cy <= maxY; ++cy) {
                    const int yBase = cy * DIM_Z;
                    for (Coord cx = startX; cx <= maxX; ++cx) {
                        const int clearBase = cx * YZ_PLANE + yBase;
                        for (Coord cz = startZ; cz <= maxZ; ++cz) {
                            grid[clearBase + cz] = 0;
                        }
                    }
                }
            }

            for (size_t clearIndex = 0; clearIndex < occupiedIndices.size(); ++clearIndex) {
                grid[occupiedIndices[clearIndex]] = 0;
            }
        }

        return regions;
    }
};
