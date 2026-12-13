// Native file service (docs/FILE_SERVICE_PLAN.md §4): the game's bulk file reads answered by the host from the disc
// image, without the CRI file machinery (ADXF/ADXSTM/CVFS/DVCI) and its emulated disc. Off by default.
//
// PES6_FILE_SERVICE=shadow (step 3 of the plan): the guest path does the real work, and every time the game sees a
// read complete (ADXF_GetStat returns 3) the native backend reads the same sectors itself and compares them, byte for
// byte, with what the guest put in EE RAM. Reads guest state only, never writes it, and adds no guest cycles: the
// run's state hashes are the same with and without it. Full CPU-vs-CPU match: 453 reads, all identical.
//
// PES6_FILE_SERVICE=native (step 4): ADXF_ReadNw on a handle whose file the host knows is served by the host. The
// handle gets the fields adxf_ReadNw32 gives it, but no stream joint and no ADXSTM request; adxf_ExecOne (0x15D928) on
// that handle waits for the read's disc slots (settleSlot: the CRI server's one disc request per pass, shared with the
// audio streams, which stay on the guest path) and then copies the sectors into EE RAM and turns the handle complete
// with the cursor advanced, at the same server pass as the guest would. Full match with the timing wall: every read
// complete at the same pass and vblank, scenes, scratchpad and IOP identical in all 1,239 prints; EE RAM differs only
// in the CRI's own bookkeeping (ADXF globals 0x3789E0-0x378B04, SRD request counters 0x3850F0, the SVM lock state
// 0x396E10, one dead stack word). Opens, seeks, closes, partitions and the audio streams stay on the guest path.
//
// The backend (class FileBackend) is the part that stays: it knows the disc only as a file of 2048-byte sectors,
// finds files in the ISO9660 directory (isoLocate, pes6_iso.cpp) and the entries of an AFS archive from the archive's
// own table. Entry i of an AFS archive starts at its table offset (always a whole sector on this disc, and equal to
// the cumulative rounded layout that ADXF_GetPtStat builds: checked on all five archives, 12/12) and is
// ceil(size/2048) sectors long.
//
// Partitions (the game's archive ids, docs/GAME_MENUS.md): 0 0_SOUND, 1 0_TEXT, 2 E_SOUND, 3 E_TEXT, 4 OVER. The
// name used is the one the game mounted (registry 0x3785D8[id] -> partition record +0x10); a mismatch with this table
// is reported. The open calls pump the CRI server and usually come back on another dispatch, so a handle is matched
// to its open by call order and confirmed on its own fields (+0x30 entry offset in the archive, +0x0C size): a handle
// that does not match is left to the guest.
//
// Wrapped, on top of whatever is already there (installed after the file probe, which then sees only guest reads):
//   ADXF_OpenAfs 0x15CF60, ADXF_Open 0x15CBF8, ADXF_ReadNw 0x15D668, ADXF_GetStat 0x15DE78, ADXF_Close 0x15D0B8,
//   adxf_ExecServer 0x15DA18 (one pass of the file server over the 16 handles: counts the passes, gives out the disc
//   slots), adxf_ExecOne 0x15D928 (native mode), sceCdRead 0x1147B0 (which pass the guest used the disc in).
//   PES6_FILE_SERVICE_LOG=1 logs each read's passes, each disc read and each slot yielded.
// Handle record (0x44 bytes, pool 0x378198): +1 status, +2 joint is own, +3 stop pending, +8 joint, +0x0C size in
// sectors, +0x14 position, +0x18 absolute sector in the file, +0x1C requested, +0x20 transferred, +0x24 destination,
// +0x28 buffer bytes, +0x30 entry offset in the archive.
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace pes6
{
    bool isoLocate(const std::string &path, uint32_t &lsn, uint32_t &size); // pes6_iso.cpp

    namespace
    {
        constexpr uint32_t kSector = 2048u;

        // ---- the backend: disc image as sectors, ISO files, AFS entries ----
        class FileBackend
        {
        public:
            struct Range { uint32_t lsn = 0, sectors = 0, bytes = 0; bool ok = false; uint32_t rel = 0; }; // lsn: absolute disc sector; rel: sector offset in the file the guest streams (the archive)

            bool open(const std::string &image)
            {
                m_image.open(image, std::ios::binary);
                return (bool)m_image;
            }
            // all or nothing: dst is written only when every sector was read
            bool read(uint32_t lsn, uint32_t sectors, uint8_t *dst)
            {
                if (!m_image.is_open())
                    return false;
                m_tmp.resize((size_t)sectors * kSector);
                m_image.clear(); // a failed read leaves failbit: the next one starts clean
                m_image.seekg((std::streamoff)lsn * kSector);
                if (!m_image.read((char *)m_tmp.data(), (std::streamsize)m_tmp.size()))
                    return false;
                std::memcpy(dst, m_tmp.data(), m_tmp.size());
                return true;
            }
            Range file(const std::string &path)
            {
                Range r;
                uint32_t lsn = 0, size = 0;
                if (isoLocate(path, lsn, size))
                    r = {lsn, (size + kSector - 1u) / kSector, size, true};
                return r;
            }
            Range afsEntry(const std::string &archive, uint32_t entry)
            {
                Afs &a = afs(archive);
                Range r;
                if (!a.ok || entry >= a.table.size())
                    return r;
                const auto [off, size] = a.table[entry];
                r = {a.file.lsn + off / kSector, (size + kSector - 1u) / kSector, size, off % kSector == 0u, off / kSector};
                return r;
            }

        private:
            struct Afs { Range file; std::vector<std::pair<uint32_t, uint32_t>> table; bool ok = false; };
            Afs &afs(const std::string &archive)
            {
                auto it = m_afs.find(archive);
                if (it != m_afs.end())
                    return it->second;
                Afs &a = m_afs[archive];
                a.file = file(archive);
                std::vector<uint8_t> head(kSector);
                if (!a.file.ok || !read(a.file.lsn, 1, head.data()) || std::memcmp(head.data(), "AFS", 3) != 0)
                    return a;
                uint32_t count = 0;
                std::memcpy(&count, &head[4], 4);
                const uint32_t need = 8u + count * 8u, sectors = (need + kSector - 1u) / kSector;
                if (count == 0u || count > 65535u || sectors > a.file.sectors)
                    return a;
                head.resize((size_t)sectors * kSector);
                if (!read(a.file.lsn, sectors, head.data()))
                    return a;
                a.table.resize(count);
                for (uint32_t i = 0; i < count; ++i)
                {
                    std::memcpy(&a.table[i].first, &head[8 + i * 8], 4);
                    std::memcpy(&a.table[i].second, &head[12 + i * 8], 4);
                    if ((uint64_t)a.table[i].first + a.table[i].second > (uint64_t)a.file.sectors * kSector)
                        return a; // an entry past the archive's end: not an archive we understand
                }
                a.ok = true;
                return a;
            }
            std::ifstream m_image;
            std::vector<uint8_t> m_tmp;
            std::map<std::string, Afs> m_afs;
        };

        // ---- the shadow ----
        PS2Runtime *g_rt = nullptr;
        uint8_t *g_ram = nullptr;
        bool g_verbose = false;
        bool g_native = false; // PES6_FILE_SERVICE=native: owned handles are read by the host, not by ADXSTM
        bool g_streams = false; // PES6_FILE_SERVICE_STREAMS (with native): the ADXT streams' disc reads are served by the host
        FileBackend g_backend;

        enum Slot { kOpenAfs, kOpen, kRead, kStat, kClose, kServer, kExecOne, kCdRead, kStopSync, kFsPass, kStmExec, kCvfsRead, kCvfsStat, kSrdServer, kSrdAlloc, kSlots };
        PS2Runtime::RecompiledFunction g_orig[kSlots] = {};
        const char *const k_partNames[] = {"0_SOUND.AFS", "0_TEXT.AFS", "E_SOUND.AFS", "E_TEXT.AFS", "OVER.AFS"};

        uint64_t vb() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }
        bool inRam(uint32_t addr, uint32_t n) { addr &= 0x1FFFFFFu; return (uint64_t)addr + n <= 0x2000000u; }
        uint32_t u32(uint32_t addr)
        {
            uint32_t v = 0;
            addr &= 0x1FFFFFFu;
            if (g_ram && inRam(addr, 4))
                std::memcpy(&v, g_ram + addr, 4);
            return v;
        }
        std::string str(uint32_t addr, size_t max = 255)
        {
            std::string s;
            addr &= 0x1FFFFFFu;
            for (size_t i = 0; g_ram && i < max && addr + i < 0x2000000u && g_ram[addr + i] != 0; ++i)
                s.push_back((char)g_ram[addr + i]);
            return s;
        }
        // a guest destination for a native read: main RAM through one of its mappings (kuseg, uncached 0x2/0x3,
        // kseg0, kseg1), whole, and 64-byte aligned as adxf_ReadNw (0x15D6C0) requires; anything else (the
        // scratchpad 0x70000000 above all, which the 0x1FFFFFF mask would alias into RAM) is left to the guest
        bool ramDest(uint32_t addr, uint64_t bytes)
        {
            const uint32_t seg = addr & ~0x1FFFFFFu;
            if (seg != 0u && seg != 0x20000000u && seg != 0x30000000u && seg != 0x80000000u && seg != 0xA0000000u)
                return false;
            return (addr & 63u) == 0u && (uint64_t)(addr & 0x1FFFFFFu) + bytes <= 0x2000000u;
        }
        std::string baseName(std::string name)
        {
            const size_t slash = name.find_last_of("\\/:");
            if (slash != std::string::npos)
                name.erase(0, slash + 1);
            const size_t semi = name.find(';');
            if (semi != std::string::npos)
                name.resize(semi);
            for (char &ch : name)
                ch = (char)std::toupper((unsigned char)ch);
            return name;
        }
        bool returned(R5900Context *c, uint32_t ra, uint32_t sp) { return c->pc == ra && GPR_U32(c, 29) == sp; }
        void put8(uint32_t addr, uint8_t v) { addr &= 0x1FFFFFFu; if (g_ram && inRam(addr, 1)) g_ram[addr] = v; }
        void put32(uint32_t addr, uint32_t v) { addr &= 0x1FFFFFFu; if (g_ram && inRam(addr, 4)) std::memcpy(g_ram + addr, &v, 4); }
        void ret(R5900Context *c, int32_t v) { SET_GPR_U64(c, 2, (uint64_t)(int64_t)v); c->pc = GPR_U32(c, 31); }

        // the archive the game mounted as partition p: its file name in the partition record, as the ISO knows it
        std::string partitionFile(uint32_t p)
        {
            const uint32_t rec = p < 256u ? u32(0x3785D8u + p * 4u) : 0u;
            std::string name = rec ? str(rec + 0x10u) : std::string();
            const size_t slash = name.find_last_of("\\/:");
            if (slash != std::string::npos)
                name.erase(0, slash + 1);
            for (char &ch : name)
                ch = (char)std::toupper((unsigned char)ch);
            if (name.empty() && p < 5u)
                name = k_partNames[p];
            return name;
        }

        struct Shadow
        {
            std::string what;
            FileBackend::Range range;      // the file (or archive entry) on the disc, native
            bool byOrder = false;          // matched to its open by call order, not by the returned handle
            uint64_t readVb = 0;           // vblank of the pending ReadNw (0: none)
            uint32_t pos = 0, sectors = 0, dst = 0;
            uint64_t readPass = 0;         // server passes done before the read was issued
            uint32_t readPhase = 0;        // the server's phase word (0x37AC70) when the read was issued: 0 idle, 1-8 inside
            bool flipped = false;          // the server has turned the read terminal
            // native mode: a read the host serves (status 2 until the server pass it is due at)
            bool native = false;
            uint32_t accepted = 0;         // sectors the read covers (min(asked, size - position))
            uint32_t chunksLeft = 0;       // disc requests still to make (one per 512 sectors)
            uint64_t firstSlot = 0;        // the first disc slot it may take (see settleSlot)
            uint32_t copied = 0;           // sectors already in EE RAM
            uint64_t gen = 0;              // which native read this is (queue entries of an older one are stale)
            std::string file;              // the archive (AFS) or the path (Open), base name, upper case
        };
        std::map<uint32_t, Shadow> g_handles;
        Shadow g_pendingOpen; // the last open request, for a handle whose open did not return in one piece
        uint64_t g_checked = 0, g_same = 0, g_diff = 0, g_unresolved = 0, g_sectors = 0, g_sizeDiff = 0;
        std::vector<uint8_t> g_buf;
        // timing: server passes (adxf_ExecServer 0x15DA18, which runs adxf_ExecOne 0x15D928 on every open handle)
        // from ReadNw to the pass that turns the handle's status terminal, by size of the read
        uint64_t g_passes = 0;
        uint64_t g_fsPass = 0; // file server passes (0x15E3C8), counted on entry (PES6_FILE_SERVICE_LOG)
        uint64_t g_nativeReads = 0, g_nativeSectors = 0, g_refused = 0;
        std::map<std::pair<uint32_t, uint64_t>, uint64_t> g_timing; // (sectors, passes) -> reads

        Shadow resolveAfs(uint32_t p, uint32_t e)
        {
            Shadow s;
            const std::string arc = partitionFile(p);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "afs %u/%u", p, e);
            s.what = buf;
            if (p < 5u && arc != k_partNames[p])
                std::fprintf(stderr, "[filesvc] partition %u is \"%s\", not %s\n", p, arc.c_str(), k_partNames[p]);
            s.range = g_backend.afsEntry(arc, e);
            s.file = baseName(arc);
            return s;
        }
        Shadow resolvePath(const std::string &path)
        {
            Shadow s;
            s.what = "\"" + path + "\"";
            s.range = g_backend.file(path);
            s.file = baseName(path);
            return s;
        }

        // PES6_FILE_SERVICE_LOG: when an open starts and ends, in server passes (the open pumps the server)
        void logOpen(const char *what, const std::string &file)
        {
            if (g_verbose)
                std::fprintf(stderr, "[filesvc] vb%llu pass %llu phase %u %s %s\n", (unsigned long long)vb(),
                             (unsigned long long)g_passes, u32(0x37AC70u), what, file.c_str());
        }
        void wOpenAfs(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t p = GPR_U32(c, 4), e = GPR_U32(c, 5), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            g_pendingOpen = resolveAfs(p, e);
            logOpen("open", g_pendingOpen.what);
            g_orig[kOpenAfs](r, c, rt);
            if (returned(c, ra, sp))
                logOpen("open returned", g_pendingOpen.what);
            if (returned(c, ra, sp) && GPR_U32(c, 2) != 0u)
                g_handles[GPR_U32(c, 2)] = g_pendingOpen;
        }
        void wOpen(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t path = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            g_pendingOpen = resolvePath(path ? str(path) : std::string());
            logOpen("open", g_pendingOpen.what);
            g_orig[kOpen](r, c, rt);
            if (returned(c, ra, sp))
                logOpen("open returned", g_pendingOpen.what);
            if (returned(c, ra, sp) && GPR_U32(c, 2) != 0u)
                g_handles[GPR_U32(c, 2)] = g_pendingOpen;
        }
        // The timing of a guest read, measured over a full match (PES6_FILE_SERVICE_LOG, 453 reads): the CRI server
        // pass (0x15E3C8: phases 1-8 in 0x37AC70) makes at most one disc request, at phase 8 (dvci/srd server
        // 0x16D138), and a stream asks for at most 512 sectors at a time (the handle's request limit, +0x2C). A read
        // issued between passes takes the disc at the next pass's phase 8 if it is free, one slot per 512 sectors, and
        // turns complete at the phase 5 (adxf_ExecServer) after its last slot: 1 + ceil(n/512) passes. When an audio
        // stream (0_SOUND, music) already holds that slot, the read waits one pass: the 10 reads out of 453 that took
        // one pass more. So the native read takes "slots" the same way: one per pass, only where the guest made no disc
        // request of its own (the streams stay on the guest path, wCdRead sees them), oldest read first.
        std::vector<std::pair<uint32_t, uint64_t>> g_slotQueue; // native reads waiting for disc slots, in issue order
                                                                 // (handle, generation)
        uint64_t g_gen = 0;
        uint64_t g_busySlot = ~0ull;       // the last slot (g_passes value) in which the guest read the disc
        uint64_t g_yielded = 0;            // slots a native read wanted but a guest stream had

        // ADXF_ReadNw (adxf_ReadNw32 0x15D4D8 + 0x15D228) for a handle the host can serve: the same checks and the same
        // handle fields, without a stream joint and without starting the ADXSTM stream. Returns false to leave the
        // call to the guest (an error to report, a busy handle, a file the host does not know or cannot confirm).
        bool nativeRead(R5900Context *c, uint32_t h, Shadow &s)
        {
            const int32_t n = (int32_t)GPR_U32(c, 5);
            const uint32_t dst = GPR_U32(c, 6);
            const uint32_t size = h ? u32(h + 0x0Cu) : 0u, pos = h ? u32(h + 0x14u) : 0u;
            const char *why = nullptr;
            if (h == 0u || n < 0 || dst == 0u || (dst & 63u) != 0u)
                why = "invalid arguments (the guest reports them)";
            else if (!s.range.ok)
                why = "file not known to the host";
            else if (u32(h + 0x30u) != s.range.rel || size != s.range.sectors || baseName(str(u32(h + 0x38u))) != s.file)
                why = "handle does not match the file the host resolved"; // (matched by call order, and wrongly)
            else if ((int8_t)g_ram[(h + 1u) & 0x1FFFFFFu] == 2 || u32(h + 0x08u) != 0u)
                why = "handle busy or with a joint (the guest reports it)";
            else if (pos > size || !ramDest(dst, (uint64_t)(uint32_t)n * kSector))
                why = "position or destination out of range";
            if (why != nullptr)
            {
                if (g_refused++ < 20u)
                    std::fprintf(stderr, "[filesvc] vb%llu %s 0x%x: left to the guest: %s\n", (unsigned long long)vb(),
                                 s.what.c_str(), h, why);
                return false;
            }
            const uint32_t acc = std::min<uint32_t>((uint32_t)n, size - pos);
            put32(h + 0x24u, dst);                    // buffer
            put32(h + 0x28u, (uint32_t)n << 11);      // buffer bytes
            put32(h + 0x20u, 0u);                     // transferred
            put32(h + 0x18u, u32(h + 0x30u) + pos);   // absolute sector in the backing file
            put32(h + 0x1Cu, acc);                    // requested
            put8(h + 0x02u, 0u);                      // the joint is not the handle's own
            s.native = acc != 0u;
            s.accepted = acc;
            s.copied = 0u;
            s.chunksLeft = (acc + 511u) / 512u;
            s.firstSlot = g_passes + 1u;
            s.gen = ++g_gen;
            if (acc == 0u)
                put8(h + 0x01u, 3u); // nothing left: complete at once, as the guest does
            else
            {
                put8(h + 0x01u, 2u);
                put8(h + 0x03u, 0u);
                g_slotQueue.emplace_back(h, s.gen);
            }
            ++g_nativeReads;
            ret(c, (int32_t)acc);
            return true;
        }

        // ends a native read without completing it (a stop): the handle keeps what was transferred, as 0x15D738 does
        // with the stream's cursor; its queue entry goes stale with the generation
        void cancelNative(uint32_t h, Shadow &s)
        {
            put32(h + 0x20u, s.copied);
            put8(h + 0x01u, 1u);
            put8(h + 0x03u, 0u);
            s.native = false;
            s.chunksLeft = 0u;
            s.gen = ++g_gen;
            if (g_verbose)
                std::fprintf(stderr, "[filesvc] vb%llu %s 0x%x: native read stopped after %u of %u sectors\n",
                             (unsigned long long)vb(), s.what.c_str(), h, s.copied, s.accepted);
        }

        // adxf_ExecOne for a native read: each pass, the sectors of the disc slots it has had are copied into EE RAM
        // and counted in +0x20 (what the guest publishes from the stream's cursor, one 512-sector request at a
        // time); after the last one the handle turns complete with the cursor advanced, as 0x15D928 does when the
        // stream reports done.
        void wExecOne(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4);
            auto it = g_native ? g_handles.find(h) : g_handles.end();
            if (it == g_handles.end() || !it->second.native || (int8_t)g_ram[(h + 1u) & 0x1FFFFFFu] != 2)
            {
                g_orig[kExecOne](r, c, rt);
                return;
            }
            Shadow &s = it->second;
            if ((int8_t)g_ram[(h + 3u) & 0x1FFFFFFu] == 1) // a stop asked for (0x15D860; unused by this game)
            {
                cancelNative(h, s);
                c->pc = GPR_U32(c, 31);
                return;
            }
            const uint32_t total = (s.accepted + 511u) / 512u;
            const uint32_t due = std::min<uint32_t>((total - s.chunksLeft) * 512u, s.accepted);
            const uint32_t pos = u32(h + 0x14u), dst = u32(h + 0x24u);
            bool ok = true;
            if (due > s.copied)
            {
                ok = (uint64_t)pos + due <= s.range.sectors && ramDest(dst, (uint64_t)due * kSector) &&
                     g_backend.read(s.range.lsn + pos + s.copied, due - s.copied,
                                    g_ram + ((dst & 0x1FFFFFFu) + s.copied * kSector));
                if (ok)
                {
                    g_nativeSectors += due - s.copied;
                    s.copied = due;
                }
            }
            put32(h + 0x20u, s.copied);
            if (!ok)
            {
                std::fprintf(stderr, "[filesvc] vb%llu %s 0x%x: native read of %u sectors at %u failed\n",
                             (unsigned long long)vb(), s.what.c_str(), h, s.accepted, pos + s.copied);
                put8(h + 0x01u, 4u); // error, cursor not advanced
                s.native = false;
                s.chunksLeft = 0u;
            }
            else if (s.chunksLeft == 0u)
            {
                put32(h + 0x14u, pos + s.accepted);
                put8(h + 0x01u, 3u);
                s.native = false;
            }
            c->pc = GPR_U32(c, 31);
        }

        // the synchronous stop (0x15D738, from Seek, Close and the partition loader) on a native read
        void wStopSync(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4);
            auto it = g_native ? g_handles.find(h) : g_handles.end();
            if (it == g_handles.end() || !it->second.native || (int8_t)g_ram[(h + 1u) & 0x1FFFFFFu] != 2)
            {
                g_orig[kStopSync](r, c, rt);
                return;
            }
            cancelNative(h, it->second);
            ret(c, (int32_t)u32(h + 0x14u));
        }

        void wRead(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4);
            auto it = g_handles.find(h);
            if (it == g_handles.end())
            {
                it = g_handles.emplace(h, g_pendingOpen).first;
                it->second.byOrder = true;
            }
            Shadow &s = it->second;
            s.readVb = vb();
            s.pos = u32(h + 0x14u);
            s.sectors = GPR_U32(c, 5);
            s.dst = GPR_U32(c, 6);
            s.readPass = g_passes;
            s.readPhase = u32(0x37AC70u);
            logOpen("read", s.what);
            s.flipped = false;
            // the guest's own idea of the file's size, against the native one
            const uint32_t guestSize = u32(h + 0x0Cu);
            if (s.range.ok && guestSize != s.range.sectors)
            {
                ++g_sizeDiff;
                std::fprintf(stderr, "[filesvc] vb%llu %s%s 0x%x: size %u sectors, native %u\n", (unsigned long long)vb(),
                             s.what.c_str(), s.byOrder ? "?" : "", h, guestSize, s.range.sectors);
            }
            if (g_native && nativeRead(c, h, s))
                return;
            g_orig[kRead](r, c, rt);
        }
        void wStat(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            g_orig[kStat](r, c, rt);
            if (!returned(c, ra, sp) || h == 0u || (int32_t)GPR_U32(c, 2) != 3)
                return;
            auto it = g_handles.find(h);
            if (it == g_handles.end() || it->second.readVb == 0u)
                return;
            Shadow &s = it->second;
            s.readVb = 0u;
            if (g_native)
                return; // the host wrote these bytes itself
            const uint32_t trans = u32(h + 0x20u);
            ++g_checked;
            if (!s.range.ok || (uint64_t)s.pos + trans > s.range.sectors || !ramDest(s.dst, (uint64_t)trans * kSector))
            {
                ++g_unresolved;
                std::fprintf(stderr, "[filesvc] vb%llu %s%s 0x%x: %u sectors at %u not resolved natively (file %s, %u sectors)\n",
                             (unsigned long long)vb(), s.what.c_str(), s.byOrder ? "?" : "", h, trans, s.pos,
                             s.range.ok ? "found" : "not found", s.range.sectors);
                return;
            }
            g_buf.resize((size_t)trans * kSector);
            if (trans != 0u && !g_backend.read(s.range.lsn + s.pos, trans, g_buf.data()))
            {
                ++g_unresolved;
                std::fprintf(stderr, "[filesvc] vb%llu %s 0x%x: native read of lsn %u failed\n", (unsigned long long)vb(),
                             s.what.c_str(), h, s.range.lsn + s.pos);
                return;
            }
            g_sectors += trans;
            const uint8_t *guest = g_ram + (s.dst & 0x1FFFFFFu);
            if (std::memcmp(guest, g_buf.data(), g_buf.size()) == 0)
            {
                ++g_same;
                return;
            }
            ++g_diff;
            size_t first = 0, count = 0;
            for (size_t i = 0; i < g_buf.size(); ++i)
                if (guest[i] != g_buf[i])
                {
                    if (count++ == 0)
                        first = i;
                }
            std::fprintf(stderr, "[filesvc] vb%llu DIFF %s%s 0x%x: %u sectors at %u -> 0x%x, %zu bytes differ, first at +0x%zx\n",
                         (unsigned long long)vb(), s.what.c_str(), s.byOrder ? "?" : "", h, trans, s.pos, s.dst, count, first);
        }
        // At the start of a pass, before it is counted: the previous pass's phase 8 is over, so its disc slot (the
        // current g_passes) is decided. It goes to the oldest native read still waiting, unless the guest used the disc
        // in it. Called once per pass (the count moves on right after), so no slot is given out twice.
        void settleSlot()
        {
            const uint64_t q = g_passes;
            while (!g_slotQueue.empty())
            {
                const auto [h, gen] = g_slotQueue.front();
                auto it = g_handles.find(h);
                if (it == g_handles.end() || it->second.gen != gen || !it->second.native || it->second.chunksLeft == 0u)
                {
                    g_slotQueue.erase(g_slotQueue.begin()); // closed, stopped, reused or done
                    continue;
                }
                Shadow &s = it->second;
                if (q < s.firstSlot)
                    return;
                if (g_busySlot == q)
                {
                    ++g_yielded;
                    if (g_verbose)
                        std::fprintf(stderr, "[filesvc] vb%llu %s: slot %llu taken by the guest, waits\n", (unsigned long long)vb(),
                                     s.what.c_str(), (unsigned long long)q);
                    return;
                }
                if (--s.chunksLeft == 0u)
                    g_slotQueue.erase(g_slotQueue.begin());
                return;
            }
        }
        // one pass of adxf_ExecServer: counted on entry, so a pass that is preempted and finishes on another dispatch
        // still counts (the scan for terminal reads, a statistic, needs the call to come back in one piece)
        void wServer(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            if (g_native)
                settleSlot();
            ++g_passes;
            g_orig[kServer](r, c, rt);
            if (!returned(c, ra, sp))
                return;
            for (auto &[h, s] : g_handles)
            {
                if (s.readVb == 0u || s.flipped)
                    continue;
                const int8_t st = (int8_t)(g_ram ? g_ram[(h + 1u) & 0x1FFFFFFu] : 0);
                if (st != 3 && st != 4)
                    continue;
                s.flipped = true;
                const uint64_t n = g_passes - s.readPass;
                ++g_timing[{u32(h + 0x20u), n}];
                if (g_verbose)
                    std::fprintf(stderr, "[filesvc] vb%llu %s 0x%x: terminal (%d) at pass %llu after the read, %u sectors, phase %u, read at pass %llu\n",
                                 (unsigned long long)vb(), s.what.c_str(), h, st, (unsigned long long)n, u32(h + 0x20u),
                                 s.readPhase, (unsigned long long)s.readPass);
            }
        }
        // sceCdRead (0x1147B0, the runtime's HLE): with PES6_FILE_SERVICE_LOG, every disc read with the server pass it
        // falls in, and whose it is (a pending ADXF read's file range, or something else: the audio streams)
        void wCdRead(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            g_busySlot = g_passes;
            if (g_verbose)
            {
                const uint32_t lsn = GPR_U32(c, 4), n = GPR_U32(c, 5);
                std::string who = "other";
                for (const auto &[h, s] : g_handles)
                    if (s.readVb != 0u && s.range.ok && lsn >= s.range.lsn && lsn < s.range.lsn + s.range.sectors)
                        who = s.what;
                std::fprintf(stderr, "[filesvc] vb%llu pass %llu fspass %llu phase %u cdread lsn %u, %u sectors: %s\n", (unsigned long long)vb(),
                             (unsigned long long)g_passes, (unsigned long long)g_fsPass, u32(0x37AC70u), lsn, n, who.c_str());
            }
            g_orig[kCdRead](r, c, rt);
        }
        // PES6_FILE_SERVICE_LOG, the audio streams (docs/FILE_SERVICE_PLAN.md, stream section): the file server's own
        // passes (0x15E3C8, counted on entry: g_passes moves only at its phase 5) and every change an ADXSTM stream
        // execution (0x163890) makes to an ADXT stream record (slots 0-23 of the pool 0x383D20, 0x60 bytes each)
        void wFsPass(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            ++g_fsPass;
            g_orig[kFsPass](r, c, rt);
        }
        struct StmView
        {
            int8_t state, busy;
            uint32_t accepted, ckPtr, ckLen, committed, cursor, boundary;
            bool operator!=(const StmView &o) const
            {
                return state != o.state || busy != o.busy || accepted != o.accepted || ckPtr != o.ckPtr || ckLen != o.ckLen ||
                       committed != o.committed || cursor != o.cursor || boundary != o.boundary;
            }
        };
        StmView stmView(uint32_t s)
        {
            const uint8_t *b = g_ram + (s & 0x1FFFFFFu);
            return {(int8_t)b[1], (int8_t)b[2], u32(s + 0x20u), u32(s + 0x24u), u32(s + 0x28u), u32(s + 0x34u), u32(s + 0x58u), u32(s + 0x30u)};
        }
        void wStmExec(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t s = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            const uint32_t slot = (s - 0x383D20u) / 0x60u;
            const bool watch = g_verbose && s >= 0x383D20u && slot < 24u && (s - 0x383D20u) % 0x60u == 0u;
            const StmView before = watch ? stmView(s) : StmView{};
            g_orig[kStmExec](r, c, rt);
            if (!watch)
                return;
            const StmView a = stmView(s);
            if (a != before)
                std::fprintf(stderr, "[filesvc] vb%llu fspass %llu phase %u stm %u%s: state %d->%d busy %d->%d accepted %u ck 0x%x+%u->0x%x+%u cursor %u->%u committed %u boundary %u\n",
                             (unsigned long long)vb(), (unsigned long long)g_fsPass, u32(0x37AC70u), slot,
                             returned(c, ra, sp) ? "" : " (preempted)", before.state, a.state, before.busy, a.busy, a.accepted,
                             before.ckPtr, before.ckLen, a.ckPtr, a.ckLen, before.cursor, a.cursor, a.committed, a.boundary);
        }
        // ---- native stream reads (PES6_FILE_SERVICE_STREAMS, docs/FILE_SERVICE_PLAN.md "stream reads") ----
        // ADXSTM (0x163890) keeps all its logic (SJ ring, boundary callbacks, EOF); only the disc read below it changes.
        // On the original path a stream's CVFS read (0x16B118) takes the disc's single request record (SRD, 0x385098)
        // at phase 4 or 6 of file server pass P, the disc is read at P's phase 8 (0x16D138), the DVD server turns it
        // complete at P+1's phase 3 and ADXSTM publishes it at P+1's phase 4 (measured: 207 of 207 reads). Here the read
        // takes a virtual slot for pass P instead (refused, as the original is, when the record or the slot is taken),
        // the host copies the sectors at P's phase 8, the CVFS status says complete from pass P+1 on, and while the
        // slot is held any guest allocation of the record (0x16C690) is refused as the busy record would refuse it.
        struct StmRead
        {
            uint32_t stm = 0, lsn = 0, n = 0, dst = 0;
            uint64_t pass = 0;
            bool copied = false;
            std::string what;
        };
        std::map<uint32_t, StmRead> g_stmReads; // by CVFS handle
        uint64_t g_tokenPass = ~0ull;           // the file server pass whose disc slot a native stream read holds
        uint64_t g_stmServed = 0, g_stmSectors = 0, g_stmRefusedBusy = 0, g_stmGuest = 0, g_stmLate = 0, g_srdBlocked = 0;
        uint32_t streamOf(uint32_t cvfs)
        {
            for (uint32_t i = 0; i < 24u; ++i)
            {
                const uint32_t stm = 0x383D20u + i * 0x60u;
                if (g_ram[stm & 0x1FFFFFFu] != 0 && u32(stm + 0x08u) == cvfs)
                    return stm;
            }
            return 0;
        }
        void copyStream(StmRead &q)
        {
            if (q.copied)
                return;
            q.copied = true;
            g_buf.resize((size_t)q.n * kSector);
            if (!g_backend.read(q.lsn, q.n, g_buf.data()))
            {
                std::fprintf(stderr, "[filesvc] vb%llu stream %s: host read of %u sectors at lsn %u failed\n", (unsigned long long)vb(),
                             q.what.c_str(), q.n, q.lsn);
                return;
            }
            std::memcpy(g_ram + (q.dst & 0x1FFFFFFu), g_buf.data(), g_buf.size());
        }
        void wCvfsRead(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4), n = GPR_U32(c, 5), dst = GPR_U32(c, 6);
            const uint32_t stm = (g_streams && h != 0u && (int32_t)n > 0) ? streamOf(h) : 0u;
            if (stm == 0u)
            {
                g_orig[kCvfsRead](r, c, rt);
                return;
            }
            const std::string name = str(u32(stm + 0x50u));
            const FileBackend::Range f = g_backend.file(name);
            const uint32_t pos = u32(stm + 0x0Cu) + u32(stm + 0x58u);
            const uint32_t seg = dst & ~0x1FFFFFFu;
            const bool ramOk = (seg == 0u || seg == 0x20000000u || seg == 0x30000000u || seg == 0x80000000u || seg == 0xA0000000u) &&
                               (uint64_t)(dst & 0x1FFFFFFu) + (uint64_t)n * kSector <= 0x2000000u;
            if (!f.ok || (uint64_t)pos + n > f.sectors || !ramOk)
            {
                ++g_stmGuest;
                if (g_verbose)
                    std::fprintf(stderr, "[filesvc] vb%llu stream \"%s\" read of %u at %u left to the guest (%s)\n", (unsigned long long)vb(),
                                 name.c_str(), n, pos, !f.ok ? "file unknown" : !ramOk ? "destination" : "past the end");
                g_orig[kCvfsRead](r, c, rt);
                return;
            }
            if (g_tokenPass == g_fsPass || g_ram[0x385098u] != 0)
            {
                ++g_stmRefusedBusy; // the disc's request record is taken in this pass: the original's read returns 0 too
                ret(c, 0);
                return;
            }
            g_tokenPass = g_fsPass;
            StmRead &q = g_stmReads[h];
            q = StmRead{stm, f.lsn + pos, n, dst, g_fsPass, false, name};
            ++g_stmServed;
            g_stmSectors += n;
            if (g_verbose)
                std::fprintf(stderr, "[filesvc] vb%llu fspass %llu phase %u stream %s: native read of %u sectors at %u -> 0x%x\n",
                             (unsigned long long)vb(), (unsigned long long)g_fsPass, u32(0x37AC70u), name.c_str(), n, pos, dst);
            ret(c, (int32_t)n);
        }
        void wCvfsStat(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            auto it = g_stmReads.find(GPR_U32(c, 4));
            if (it == g_stmReads.end())
            {
                g_orig[kCvfsStat](r, c, rt);
                return;
            }
            StmRead &q = it->second;
            if (g_fsPass <= q.pass)
            {
                ret(c, 2); // still reading (any status but 1 complete and 3 error)
                return;
            }
            if (g_fsPass > q.pass + 1u)
                ++g_stmLate;
            copyStream(q); // (normally done at phase 8 already)
            g_stmReads.erase(it);
            ret(c, 1);
        }
        void wSrdServer(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            if (g_streams && u32(0x37AC70u) == 8u)
                for (auto &[h, q] : g_stmReads)
                    if (q.pass == g_fsPass && !q.copied)
                    {
                        copyStream(q);
                        g_busySlot = g_passes; // the disc slot of this pass is used, as the guest's sceCdRead would mark it
                    }
            g_orig[kSrdServer](r, c, rt);
        }
        void wSrdAlloc(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            if (g_streams && g_tokenPass == g_fsPass)
            {
                ++g_srdBlocked; // a native stream read holds this pass's slot: the record would be busy
                ret(c, 0);
                return;
            }
            g_orig[kSrdAlloc](r, c, rt);
        }
        void wClose(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            auto it = g_handles.find(GPR_U32(c, 4));
            if (it != g_handles.end() && it->second.native)
                cancelNative(it->first, it->second); // then the guest's close finds a handle at rest
            if (it != g_handles.end())
                g_handles.erase(it);
            g_orig[kClose](r, c, rt);
        }

        void report()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            std::fprintf(stderr,
                         "[filesvc] === shadow: %llu reads checked, %llu identical, %llu different, %llu not resolved; "
                         "%llu sectors (%.1f MiB) compared; %llu size mismatches ===\n",
                         (unsigned long long)g_checked, (unsigned long long)g_same, (unsigned long long)g_diff,
                         (unsigned long long)g_unresolved, (unsigned long long)g_sectors, double(g_sectors) * kSector / 1048576.0,
                         (unsigned long long)g_sizeDiff);
            if (g_native)
                std::fprintf(stderr, "[filesvc] === native: %llu reads served by the host, %llu sectors (%.1f MiB); "
                             "%llu disc slots yielded to the guest's streams; %llu reads left to the guest ===\n",
                             (unsigned long long)g_nativeReads, (unsigned long long)g_nativeSectors,
                             double(g_nativeSectors) * kSector / 1048576.0, (unsigned long long)g_yielded,
                             (unsigned long long)g_refused);
            if (g_streams)
                std::fprintf(stderr, "[filesvc] === streams: %llu reads served by the host, %llu sectors (%.1f MiB); %llu refused (disc busy, "
                             "as the original), %llu guest record allocations refused, %llu left to the guest, %llu completed late ===\n",
                             (unsigned long long)g_stmServed, (unsigned long long)g_stmSectors, double(g_stmSectors) * kSector / 1048576.0,
                             (unsigned long long)g_stmRefusedBusy, (unsigned long long)g_srdBlocked, (unsigned long long)g_stmGuest,
                             (unsigned long long)g_stmLate);
            // per size: how many server passes it took (one line per size, "passes:reads ...")
            uint32_t cur = ~0u;
            std::string line;
            for (const auto &[k, n] : g_timing)
            {
                if (k.first != cur)
                {
                    if (!line.empty())
                        std::fprintf(stderr, "%s\n", line.c_str());
                    cur = k.first;
                    line = "[filesvc] " + std::to_string(cur) + " sectors: passes";
                }
                line += " " + std::to_string(k.second) + ":" + std::to_string(n);
            }
            if (!line.empty())
                std::fprintf(stderr, "%s\n", line.c_str());
        }

        struct Hook { uint32_t addr; Slot slot; PS2Runtime::RecompiledFunction fn; };
        const Hook k_hooks[] = {
            {0x0015CF60u, kOpenAfs, wOpenAfs}, {0x0015CBF8u, kOpen, wOpen}, {0x0015D668u, kRead, wRead},
            {0x0015DE78u, kStat, wStat},       {0x0015D0B8u, kClose, wClose},
            {0x0015DA18u, kServer, wServer},   {0x0015D928u, kExecOne, wExecOne},
            {0x001147B0u, kCdRead, wCdRead},   {0x0015D738u, kStopSync, wStopSync},
            {0x0015E3C8u, kFsPass, wFsPass},   {0x00163890u, kStmExec, wStmExec},
            {0x0016B118u, kCvfsRead, wCvfsRead}, {0x0016B2A0u, kCvfsStat, wCvfsStat},
            {0x0016D138u, kSrdServer, wSrdServer}, {0x0016C690u, kSrdAlloc, wSrdAlloc},
        };
    }

    void installFileService(PS2Runtime &runtime)
    {
        const char *env = std::getenv("PES6_FILE_SERVICE");
        if (env == nullptr || *env == '\0' || std::strcmp(env, "0") == 0 || std::strcmp(env, "off") == 0)
            return;
        g_verbose = std::getenv("PES6_FILE_SERVICE_LOG") != nullptr;
        g_native = std::strcmp(env, "native") == 0;
        { const char *st = std::getenv("PES6_FILE_SERVICE_STREAMS"); g_streams = g_native && st && *st && std::strcmp(st, "0") != 0; }
        if (!g_native && std::strcmp(env, "shadow") != 0)
        {
            std::fprintf(stderr, "[filesvc] PES6_FILE_SERVICE=%s unknown (shadow or native), off\n", env);
            return;
        }
        const std::string image = PS2Runtime::getIoPaths().cdImage.string();
        if (image.empty() || !g_backend.open(image))
        {
            std::fprintf(stderr, "[filesvc] no disc image, off\n");
            return;
        }
        g_rt = &runtime;
        g_ram = runtime.memory().getRDRAM();
        for (const Hook &h : k_hooks)
        {
            if (!runtime.hasFunction(h.addr))
            {
                std::fprintf(stderr, "[filesvc] 0x%x has no function, not wrapped\n", h.addr);
                continue;
            }
            g_orig[h.slot] = runtime.lookupFunction(h.addr);
            runtime.replaceFunction(h.addr, h.fn);
        }
        std::atexit(report);
        std::fprintf(stderr, g_native ? "[filesvc] native on: ADXF reads of known files are served by the host from the disc image\n"
                                      : "[filesvc] shadow on: every completed ADXF read is compared with a native read of the disc image\n");
    }

    void dumpFileService() { report(); }
}
