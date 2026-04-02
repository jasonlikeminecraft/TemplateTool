#pragma once
#include "Writer/BCFCachedWriter.hpp"
#include "core/BlockStateConverter.hpp"
#include <tag.h>
#include <io/stream_reader.h>
#include <io/izlibstream.h>
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>
#include <cstdint>
#include <algorithm>

class SchemToBCF {
private:
    struct CachedPaletteEntry {
        bool isAir = false;
        std::string blockName;
        std::vector<std::pair<std::string, std::string>> states;
        PaletteID writerPaletteId = 0;
    };

    struct RawPaletteEntry {
        std::string blockFullName;
        int paletteId = -1;
    };

    struct ParsedMetadata {
        int16_t width = 0;
        int16_t height = 0;
        int16_t length = 0;
        std::vector<RawPaletteEntry> paletteEntries;
    };

    struct PendingBlock {
        uint16_t x = 0;
        uint16_t y = 0;
        uint16_t z = 0;
        uint32_t paletteId = 0;
    };

    const std::string m_filename;
    const std::string m_outputFilename;
    const std::string m_conversionTableFile;
    BlockStateConverter m_converter;

public:
    SchemToBCF(const std::string& filename, const std::string& outputFilename,
        const std::string& conversionTableFile = "D:\\Projects\\TemplateTool\\snbt_convert.txt")
        : m_filename(filename), m_outputFilename(outputFilename), m_conversionTableFile(conversionTableFile) {
        convert();
    }

    void convert() {
        std::ifstream file(m_filename, std::ios::binary);
        if (!file) {
            std::cerr << "无法打开文件" << std::endl;
            return;
        }

        BCFCachedWriter writer(m_outputFilename, "./temp_bcf_cache", 50000);

        try {
            zlib::izlibstream gzstream(file);
            nbt::io::stream_reader reader(gzstream, endian::big);

            ParsedMetadata metadata;
            std::vector<CachedPaletteEntry> paletteMap;
            bool paletteReady = false;
            bool blockDataProcessed = false;
            bool blockDataNeedsSecondPass = false;
            bool sizeLogged = false;

            if (reader.read_type() != nbt::tag_type::Compound) {
                throw std::runtime_error("Invalid schem file: root tag is not a compound.");
            }
            reader.read_string();

            while (true) {
                const nbt::tag_type tagType = reader.read_type(true);
                if (tagType == nbt::tag_type::End) {
                    break;
                }

                const std::string tagName = reader.read_string();
                if (tagName == "Width" && tagType == nbt::tag_type::Short) {
                    reader.read_num(metadata.width);
                }
                else if (tagName == "Height" && tagType == nbt::tag_type::Short) {
                    reader.read_num(metadata.height);
                }
                else if (tagName == "Length" && tagType == nbt::tag_type::Short) {
                    reader.read_num(metadata.length);
                }
                else if (tagName == "Palette" && tagType == nbt::tag_type::Compound) {
                    metadata.paletteEntries = readPalette(reader);
                    preparePaletteMap(metadata, paletteMap, writer);
                    paletteReady = true;

                    logDimensionsIfReady(metadata, sizeLogged);
                }
                else if (tagName == "BlockData" && tagType == nbt::tag_type::Byte_Array) {
                    const size_t byteCount = readArrayLength(reader, "BlockData");
                    logDimensionsIfReady(metadata, sizeLogged);
                    std::cout << "方块数据大小: " << byteCount << " 字节" << std::endl;

                    if (paletteReady && hasValidDimensions(metadata)) {
                        decodeAndEmitBlockData(reader.get_istr(), byteCount, metadata, paletteMap, writer);
                        blockDataProcessed = true;
                    }
                    else {
                        discardBytes(reader.get_istr(), byteCount);
                        blockDataNeedsSecondPass = true;
                    }
                }
                else {
                    skipPayload(reader, tagType);
                }

                logDimensionsIfReady(metadata, sizeLogged);
            }

            if (!paletteReady) {
                throw std::runtime_error("Palette is missing.");
            }
            if (!hasValidDimensions(metadata)) {
                throw std::runtime_error("Invalid schem dimensions.");
            }
            if (!blockDataProcessed) {
                if (!blockDataNeedsSecondPass) {
                    throw std::runtime_error("BlockData is missing.");
                }
                processBlockDataSecondPass(metadata, paletteMap, writer);
                blockDataProcessed = true;
            }

            std::cout << "转换完成!" << std::endl;
            writer.finalize();
            std::cout << "写入文件完成!" << std::endl;
        }
        catch (const std::exception& e) {
            std::cerr << "转换错误: " << e.what() << std::endl;
        }
    }

private:
    bool hasValidDimensions(const ParsedMetadata& metadata) const {
        return metadata.width > 0 && metadata.height > 0 && metadata.length > 0;
    }

    void logDimensionsIfReady(const ParsedMetadata& metadata, bool& sizeLogged) {
        if (!sizeLogged && hasValidDimensions(metadata)) {
            std::cout << "尺寸: " << metadata.width << "x" << metadata.height << "x" << metadata.length << std::endl;
            sizeLogged = true;
        }
    }

    size_t readArrayLength(nbt::io::stream_reader& reader, const char* fieldName) {
        int32_t length = 0;
        reader.read_num(length);
        if (length < 0) {
            throw std::runtime_error(std::string(fieldName) + " has an invalid length.");
        }
        return static_cast<size_t>(length);
    }

    std::vector<RawPaletteEntry> readPalette(nbt::io::stream_reader& reader) {
        std::vector<RawPaletteEntry> entries;

        while (true) {
            const nbt::tag_type entryType = reader.read_type(true);
            if (entryType == nbt::tag_type::End) {
                break;
            }

            const std::string blockFullName = reader.read_string();
            if (entryType == nbt::tag_type::Int) {
                int32_t paletteId = 0;
                reader.read_num(paletteId);
                entries.push_back({ blockFullName, paletteId });
            }
            else {
                skipPayload(reader, entryType);
            }
        }

        return entries;
    }

    void preparePaletteMap(
        const ParsedMetadata& metadata,
        std::vector<CachedPaletteEntry>& paletteMap,
        BCFCachedWriter& writer
    ) {
        loadRequiredConversions(metadata.paletteEntries);
        paletteMap = buildPaletteCache(metadata.paletteEntries);
        for (size_t i = 0; i < paletteMap.size(); ++i) {
            CachedPaletteEntry& entry = paletteMap[i];
            if (entry.isAir) {
                continue;
            }
            entry.writerPaletteId = writer.registerPaletteEntry(entry.blockName, entry.states);
        }
    }

    int getSubChunkIndex(int x, int z) const {
        int subChunkIndexX = x / 144;
        int subChunkIndexZ = z / 144;

        if (x < 0 && x % 144 != 0) --subChunkIndexX;
        if (z < 0 && z % 144 != 0) --subChunkIndexZ;

        const int subChunkCountX = 454;
        const int offset = 227;
        return (subChunkIndexZ + offset) * subChunkCountX + (subChunkIndexX + offset);
    }

    void decodeAndEmitBlockData(
        std::istream& input,
        size_t byteCount,
        const ParsedMetadata& metadata,
        const std::vector<CachedPaletteEntry>& paletteMap,
        BCFCachedWriter& writer
    ) {
        const size_t totalBlocks =
            static_cast<size_t>(metadata.width) *
            static_cast<size_t>(metadata.height) *
            static_cast<size_t>(metadata.length);

        static constexpr size_t INPUT_BUFFER_SIZE = 1 << 20;
        std::vector<uint8_t> inputBuffer(INPUT_BUFFER_SIZE);
        std::unordered_map<int, std::vector<PendingBlock> > subChunkBlocks;

        size_t remainingBytes = byteCount;
        size_t processedBlocks = 0;
        size_t inputPos = 0;
        size_t inputEnd = 0;

        while (processedBlocks < totalBlocks) {
            int paletteId = 0;
            int shift = 0;
            bool completed = false;

            while (!completed) {
                if (inputPos == inputEnd) {
                    const size_t chunk = std::min(remainingBytes, inputBuffer.size());
                    if (chunk == 0) {
                        throw std::runtime_error("BlockData ended before all blocks were decoded.");
                    }

                    input.read(reinterpret_cast<char*>(inputBuffer.data()), static_cast<std::streamsize>(chunk));
                    if (!input) {
                        throw std::runtime_error("Failed to read BlockData.");
                    }

                    remainingBytes -= chunk;
                    inputPos = 0;
                    inputEnd = chunk;
                }

                const uint8_t byte = inputBuffer[inputPos++];
                paletteId |= (byte & 0x7F) << shift;
                if ((byte & 0x80) == 0) {
                    completed = true;
                }
                else {
                    shift += 7;
                    if (shift >= 35) {
                        throw std::runtime_error("BlockData contains an oversized VarInt.");
                    }
                }
            }

            if (paletteId >= 0 && static_cast<size_t>(paletteId) < paletteMap.size()) {
                const CachedPaletteEntry& entry = paletteMap[paletteId];
                if (!entry.isAir) {
                    const size_t linearIndex = processedBlocks;
                    const size_t plane = static_cast<size_t>(metadata.width) * static_cast<size_t>(metadata.length);
                    const int y = static_cast<int>(linearIndex / plane);
                    const size_t rem = linearIndex % plane;
                    const int z = static_cast<int>(rem / static_cast<size_t>(metadata.width));
                    const int x = static_cast<int>(rem % static_cast<size_t>(metadata.width));

                    const int subChunkIndex = getSubChunkIndex(x, z);
                    PendingBlock block;
                    block.x = static_cast<uint16_t>(x);
                    block.y = static_cast<uint16_t>(y);
                    block.z = static_cast<uint16_t>(z);
                    block.paletteId = static_cast<uint32_t>(paletteId);
                    subChunkBlocks[subChunkIndex].push_back(block);
                }
            }

            ++processedBlocks;
        }

        if (processedBlocks != totalBlocks) {
            throw std::runtime_error("Decoded block count does not match schematic dimensions.");
        }

        discardBytes(input, remainingBytes);
        const int subChunkSize = 144;
        for (int scz = 0; scz * subChunkSize < metadata.length; ++scz) {
            for (int scx = 0; scx * subChunkSize < metadata.width; ++scx) {
                const int xStart = scx * subChunkSize;
                const int zStart = scz * subChunkSize;
                const int subChunkIndex = getSubChunkIndex(xStart, zStart);
                std::unordered_map<int, std::vector<PendingBlock> >::iterator it = subChunkBlocks.find(subChunkIndex);
                if (it == subChunkBlocks.end()) {
                    continue;
                }

                const std::vector<PendingBlock>& blocks = it->second;
                for (size_t i = 0; i < blocks.size(); ++i) {
                    const PendingBlock& block = blocks[i];
                    const CachedPaletteEntry& entry = paletteMap[block.paletteId];
                    writer.addPaletteBlockOrdered(
                        static_cast<int>(block.x),
                        static_cast<int>(block.y),
                        static_cast<int>(block.z),
                        entry.writerPaletteId
                    );
                }

                subChunkBlocks.erase(it);
            }
        }
    }

    bool readNextVarInt(std::istream& input, size_t& remainingBytes, int& value) {
        value = 0;
        int shift = 0;

        while (remainingBytes > 0) {
            char rawByte = 0;
            input.read(&rawByte, 1);
            if (!input) {
                throw std::runtime_error("Failed to read BlockData.");
            }

            --remainingBytes;
            const uint8_t byte = static_cast<uint8_t>(rawByte);
            value |= (byte & 0x7F) << shift;

            if ((byte & 0x80) == 0) {
                return true;
            }

            shift += 7;
            if (shift >= 35) {
                throw std::runtime_error("BlockData contains an oversized VarInt.");
            }
        }

        return false;
    }

    void processBlockDataSecondPass(
        const ParsedMetadata& metadata,
        const std::vector<CachedPaletteEntry>& paletteMap,
        BCFCachedWriter& writer
    ) {
        std::ifstream file(m_filename, std::ios::binary);
        if (!file) {
            throw std::runtime_error("Failed to reopen schem file for second pass.");
        }

        zlib::izlibstream gzstream(file);
        nbt::io::stream_reader reader(gzstream, endian::big);

        if (reader.read_type() != nbt::tag_type::Compound) {
            throw std::runtime_error("Invalid schem file during second pass.");
        }
        reader.read_string();

        while (true) {
            const nbt::tag_type tagType = reader.read_type(true);
            if (tagType == nbt::tag_type::End) {
                break;
            }

            const std::string tagName = reader.read_string();
            if (tagName == "BlockData" && tagType == nbt::tag_type::Byte_Array) {
                const size_t byteCount = readArrayLength(reader, "BlockData");
                decodeAndEmitBlockData(reader.get_istr(), byteCount, metadata, paletteMap, writer);
                return;
            }

            skipPayload(reader, tagType);
        }

        throw std::runtime_error("BlockData was not found during second pass.");
    }

    void copyBytes(std::istream& input, std::ostream& output, size_t count) {
        static constexpr size_t BUFFER_SIZE = 8192;
        char buffer[BUFFER_SIZE];

        while (count > 0) {
            const size_t chunk = std::min(count, BUFFER_SIZE);
            input.read(buffer, static_cast<std::streamsize>(chunk));
            if (!input) {
                throw std::runtime_error("Failed to read NBT payload.");
            }

            output.write(buffer, static_cast<std::streamsize>(chunk));
            if (!output) {
                throw std::runtime_error("Failed to write BlockData spool file.");
            }

            count -= chunk;
        }
    }

    void skipPayload(nbt::io::stream_reader& reader, nbt::tag_type tagType) {
        switch (tagType) {
        case nbt::tag_type::Byte: {
            int8_t value = 0;
            reader.read_num(value);
            return;
        }
        case nbt::tag_type::Short: {
            int16_t value = 0;
            reader.read_num(value);
            return;
        }
        case nbt::tag_type::Int: {
            int32_t value = 0;
            reader.read_num(value);
            return;
        }
        case nbt::tag_type::Long: {
            int64_t value = 0;
            reader.read_num(value);
            return;
        }
        case nbt::tag_type::Float: {
            float value = 0;
            reader.read_num(value);
            return;
        }
        case nbt::tag_type::Double: {
            double value = 0;
            reader.read_num(value);
            return;
        }
        case nbt::tag_type::Byte_Array: {
            const size_t length = readArrayLength(reader, "Byte_Array");
            discardBytes(reader.get_istr(), length);
            return;
        }
        case nbt::tag_type::String:
            reader.read_string();
            return;
        case nbt::tag_type::List: {
            const nbt::tag_type elementType = reader.read_type();
            int32_t length = 0;
            reader.read_num(length);
            for (int32_t i = 0; i < length; ++i) {
                skipPayload(reader, elementType);
            }
            return;
        }
        case nbt::tag_type::Compound: {
            while (true) {
                const nbt::tag_type childType = reader.read_type(true);
                if (childType == nbt::tag_type::End) {
                    break;
                }
                reader.read_string();
                skipPayload(reader, childType);
            }
            return;
        }
        case nbt::tag_type::Int_Array: {
            const size_t length = readArrayLength(reader, "Int_Array");
            for (size_t i = 0; i < length; ++i) {
                int32_t value = 0;
                reader.read_num(value);
            }
            return;
        }
        case nbt::tag_type::Long_Array: {
            const size_t length = readArrayLength(reader, "Long_Array");
            for (size_t i = 0; i < length; ++i) {
                int64_t value = 0;
                reader.read_num(value);
            }
            return;
        }
        default:
            throw std::runtime_error("Unsupported NBT tag encountered while parsing schem.");
        }
    }

    void discardBytes(std::istream& stream, size_t count) {
        static constexpr size_t BUFFER_SIZE = 1 << 20;
        std::vector<char> buffer(BUFFER_SIZE);

        while (count > 0) {
            const size_t chunk = std::min(count, BUFFER_SIZE);
            stream.read(buffer.data(), static_cast<std::streamsize>(chunk));
            if (!stream) {
                throw std::runtime_error("Failed to skip NBT payload.");
            }
            count -= chunk;
        }
    }

    void loadRequiredConversions(const std::vector<RawPaletteEntry>& paletteEntries) {
        if (m_conversionTableFile.empty()) {
            return;
        }

        std::unordered_set<std::string> requiredBlocks;
        requiredBlocks.reserve(paletteEntries.size());

        for (const auto& entry : paletteEntries) {
            if (entry.blockFullName.find("air") != std::string::npos) {
                continue;
            }

            auto [blockName, states] = parseBlockNameAndStates(entry.blockFullName);
            requiredBlocks.insert(m_converter.makeLookupKey(blockName, states));
        }

        m_converter.loadFromFileFiltered(m_conversionTableFile, requiredBlocks);
    }

    std::vector<CachedPaletteEntry> buildPaletteCache(const std::vector<RawPaletteEntry>& paletteEntries) {
        int maxPaletteId = -1;
        for (const auto& entry : paletteEntries) {
            if (entry.paletteId > maxPaletteId) {
                maxPaletteId = entry.paletteId;
            }
        }

        std::vector<CachedPaletteEntry> paletteMap(maxPaletteId + 1);
        for (const auto& rawEntry : paletteEntries) {
            auto& entry = paletteMap[rawEntry.paletteId];
            entry.isAir = rawEntry.blockFullName.find("air") != std::string::npos;

            if (entry.isAir) {
                continue;
            }

            auto [blockName, states] = parseBlockNameAndStates(rawEntry.blockFullName);
            auto converted = m_converter.convert(blockName, states);
            entry.blockName = std::move(converted.first);
            entry.states = std::move(converted.second);
        }

        return paletteMap;
    }

    std::pair<std::string, std::vector<std::pair<std::string, std::string>>>
        parseBlockNameAndStates(const std::string& fullName) {
        const size_t bracketPos = fullName.find('[');
        if (bracketPos == std::string::npos) {
            return { fullName, {} };
        }

        std::string blockName = fullName.substr(0, bracketPos);
        std::vector<std::pair<std::string, std::string>> states;

        const size_t start = bracketPos + 1;
        const size_t end = fullName.find(']', start);
        if (end == std::string::npos) {
            return { blockName, {} };
        }

        const std::string statesStr = fullName.substr(start, end - start);
        size_t pos = 0;
        while (pos < statesStr.size()) {
            size_t commaPos = statesStr.find(',', pos);
            if (commaPos == std::string::npos) {
                commaPos = statesStr.size();
            }

            const std::string pair = statesStr.substr(pos, commaPos - pos);
            const size_t equalPos = pair.find('=');
            if (equalPos != std::string::npos) {
                const std::string key = pair.substr(0, equalPos);
                const std::string value = pair.substr(equalPos + 1);
                if (key != "waterlogged") {
                    states.emplace_back(key, value);
                }
            }

            pos = commaPos + 1;
        }

        return { blockName, states };
    }
};
