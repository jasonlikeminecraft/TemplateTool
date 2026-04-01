#pragma once  
#include "bcf_structs.hpp"  
#include <map>  
#include <tuple>  
#include <vector>  
#include <unordered_map>



struct RegionMergeUtils {
    static constexpr int64_t MAX_BLOCK_COUNT = 32767;

    // Sub-chunk dimensions (fixed)
    static constexpr int DIM_X = 144;
    static constexpr int DIM_Y = 376;
    static constexpr int DIM_Z = 144;
    static constexpr int GRID_SIZE = DIM_X * DIM_Y * DIM_Z;

    // Convert (x, y, z) to a flat index into the bitmap
    static inline int coordIndex(int x, int y, int z) noexcept {
        return x * DIM_Y * DIM_Z + y * DIM_Z + z;
    }

    // 将 BlockGroup 合并成 BlockRegion
    static std::vector<BlockRegion> mergeToRegions(const std::vector<BlockGroup>& groups) {
        std::vector<BlockRegion> regions;

        // 构建 grids — use vector<bool> bitmap (~950 KB) instead of unordered_set<uint64_t>
        std::unordered_map<PaletteID, std::vector<bool>> grids;

        for (const auto& bg : groups) {
            auto& grid = grids[bg.paletteId];
            if (grid.empty()) {
                grid.resize(GRID_SIZE, false);
            }
            for (size_t i = 0; i < bg.count; i++) {
                int idx = coordIndex(bg.x[i], bg.y[i], bg.z[i]);
                grid[idx] = true;
            }
        }

        // 贪心合并
        for (auto& [paletteId, grid] : grids) {
            for (int x = 0; x < DIM_X; x++) {
                for (int y = 0; y < DIM_Y; y++) {
                    for (int z = 0; z < DIM_Z; z++) {
                        if (!grid[coordIndex(x, y, z)]) continue;

                        Coord startX = static_cast<Coord>(x);
                        Coord startY = static_cast<Coord>(y);
                        Coord startZ = static_cast<Coord>(z);

                        // X 方向扩展
                        Coord maxX = startX;
                        while (maxX + 1 < DIM_X && grid[coordIndex(maxX + 1, startY, startZ)]) {
                            maxX++;
                        }

                        // Z 方向扩展
                        Coord maxZ = startZ;
                        bool canExpandZ = true;
                        while (canExpandZ && maxZ + 1 < DIM_Z) {
                            for (Coord cx = startX; cx <= maxX; cx++) {
                                if (!grid[coordIndex(cx, startY, maxZ + 1)]) {
                                    canExpandZ = false;
                                    break;
                                }
                            }
                            if (canExpandZ) maxZ++;
                        }

                        // Y 方向扩展
                        Coord maxY = startY;
                        bool canExpandY = true;
                        while (canExpandY && maxY + 1 < DIM_Y) {
                            for (Coord cx = startX; cx <= maxX; cx++) {
                                for (Coord cz = startZ; cz <= maxZ; cz++) {
                                    if (!grid[coordIndex(cx, maxY + 1, cz)]) {
                                        canExpandY = false;
                                        break;
                                    }
                                }
                                if (!canExpandY) break;
                            }
                            if (canExpandY) maxY++;
                        }

                        // 创建区域
                        regions.push_back({
                            paletteId,
                            startX, startY, startZ,
                            maxX, maxY, maxZ
                            });

                        // Clear bits directly instead of building an eraseList
                        for (Coord cy = startY; cy <= maxY; cy++) {
                            for (Coord cx = startX; cx <= maxX; cx++) {
                                for (Coord cz = startZ; cz <= maxZ; cz++) {
                                    grid[coordIndex(cx, cy, cz)] = false;
                                }
                            }
                        }
                    }
                }
            }
        }

        return regions;
    }
};
