// File lookup on the user's own disc image: sceCdSearchFile answered from the ISO9660 directory with the real
// sector numbers, so the runtime's sceCdRead (which reads raw sectors from the configured image) needs no
// extracted copy of the big archives.
#include "pes6_images.h"
#include "ps2_runtime_macros.h"

#include <cctype>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace pes6
{
    namespace
    {
        struct IsoEntry { uint32_t lsn; uint32_t size; bool dir; std::string name; };

        bool readDir(std::ifstream &f, uint32_t lsn, uint32_t size, std::vector<IsoEntry> &out)
        {
            std::vector<uint8_t> d(size);
            f.clear();
            f.seekg((std::streamoff)lsn * 2048);
            if (!f.read((char *)d.data(), size))
                return false;
            for (size_t i = 0; i < d.size();)
            {
                const uint8_t len = d[i];
                if (len == 0) { i = (i / 2048 + 1) * 2048; continue; }
                IsoEntry e;
                std::memcpy(&e.lsn, &d[i + 2], 4);
                std::memcpy(&e.size, &d[i + 10], 4);
                e.dir = (d[i + 25] & 2) != 0;
                e.name.assign((const char *)&d[i + 33], d[i + 32]);
                const size_t semi = e.name.find(';');
                if (semi != std::string::npos) e.name.resize(semi);
                for (char &c : e.name) c = (char)std::toupper((unsigned char)c);
                if (!(e.name.size() == 1 && (e.name[0] == 0 || e.name[0] == 1)))
                    out.push_back(e);
                i += len;
            }
            return true;
        }

        bool isoFind(const std::string &image, std::string path, IsoEntry &found)
        {
            std::ifstream f(image, std::ios::binary);
            if (!f) return false;
            uint8_t pvd[2048];
            f.seekg(16 * 2048);
            if (!f.read((char *)pvd, sizeof(pvd)) || std::memcmp(pvd + 1, "CD001", 5) != 0) return false;
            uint32_t lsn, size;
            std::memcpy(&lsn, pvd + 156 + 2, 4);
            std::memcpy(&size, pvd + 156 + 10, 4);
            for (char &c : path) c = (c == '/') ? '\\' : (char)std::toupper((unsigned char)c);
            const size_t semi = path.find(';');
            if (semi != std::string::npos) path.resize(semi);
            size_t pos = 0;
            while (pos < path.size())
            {
                while (pos < path.size() && path[pos] == '\\') ++pos;
                size_t end = path.find('\\', pos);
                if (end == std::string::npos) end = path.size();
                const std::string part = path.substr(pos, end - pos);
                pos = end;
                if (part.empty()) break;
                std::vector<IsoEntry> entries;
                if (!readDir(f, lsn, size, entries)) return false;
                bool ok = false;
                for (const IsoEntry &e : entries)
                {
                    if (e.name == part)
                    {
                        found = e; lsn = e.lsn; size = e.size; ok = true;
                        break;
                    }
                }
                if (!ok) return false;
            }
            return true;
        }
    }

    // a file of the disc image by path (phase 2d, pes6_movies.cpp): its sector and size
    bool isoLocate(const std::string &path, uint32_t &lsn, uint32_t &size)
    {
        IsoEntry e{};
        const std::string image = PS2Runtime::getIoPaths().cdImage.string();
        if (image.empty() || !isoFind(image, path, e) || e.dir)
            return false;
        lsn = e.lsn;
        size = e.size;
        return true;
    }

    // int sceCdSearchFile(sceCdlFILE *fp, const char *name)   fp: u32 lsn, u32 size, char name[16], u8 date[8]
    void isoSearchFile(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)runtime;
        const uint32_t fp = GPR_U32(ctx, 4) & 0x01FFFFFFu;
        const uint32_t nameAddr = GPR_U32(ctx, 5) & 0x01FFFFFFu;
        const std::string path((const char *)rdram + nameAddr, strnlen((const char *)rdram + nameAddr, 255));
        IsoEntry e{};
        const std::string image = PS2Runtime::getIoPaths().cdImage.string();
        const bool ok = !image.empty() && isoFind(image, path, e) && !e.dir;
        if (ok)
        {
            std::memcpy(rdram + fp, &e.lsn, 4);
            std::memcpy(rdram + fp + 4, &e.size, 4);
            char nm[16] = {};
            std::snprintf(nm, sizeof(nm), "%s;1", e.name.c_str());
            std::memcpy(rdram + fp + 8, nm, 16);
            std::memset(rdram + fp + 24, 0, 8);
        }
        std::cerr << "[pes6:iso] sceCdSearchFile(\"" << path << "\") -> " << (ok ? "lsn=" : "NOT FOUND ")
                  << (ok ? std::to_string(e.lsn) + " size=" + std::to_string(e.size) : std::string()) << std::endl;
        SET_GPR_U64(ctx, 2, ok ? 1u : 0u);
        ctx->pc = GPR_U32(ctx, 31);
    }
}
