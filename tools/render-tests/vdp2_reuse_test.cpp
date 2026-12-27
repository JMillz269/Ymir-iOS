// Checks that leaving out the lines that come out the same (see "Using lines drawn in the frames before again" in
// vdp_renderer_hw_metal.cpp) never leaves an old line in the picture.
//
// Two copies of the Metal renderer get the same random activity of a console (registers, memory, resolutions, VDP1
// drawing, settings, save states), one with the reuse of lines and one without. The stand-in for the GPU doesn't draw
// anything: for every line of every output it keeps a hash of everything the shaders could have read for it. The images
// of the two have to be the same after every frame.
//
// Usage: vdp2_reuse_test [runs] [frames per run]
//
// Environment variables:
//   SEED=<run>  only does this run
//   FAIL=1      has the GPU fail to do some of the frames, as it does while the app is in the background
//
// Build with the include paths and libraries of the core library (see build.sh) and
// -DRENDERER_CPP='"<path>/libs/ymir-core/src/ymir/hw/vdp/renderer/vdp_renderer_hw_metal.cpp"'.
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <thread>
#include <variant>
#include <vector>
#define private public
#include RENDERER_CPP
#undef private
#include <cstdarg>
using namespace ymir;
using namespace ymir::vdp;
namespace ymir::vdp::metal {
void LogMessage(const char *, ...) {}
bool DiagnosticSwitch(const char *) {
    return false;
}
} // namespace ymir::vdp::metal
namespace cmrc::ymir_core_shaders {
cmrc::embedded_filesystem get_filesystem() {
    static cmrc::detail::index_type i;
    return cmrc::embedded_filesystem(i);
}
} // namespace cmrc::ymir_core_shaders
using H = uint64;
static H mix(H h, const void *p, size_t n) {
    XXH128Hash x = CalcHash128(p, n, h);
    H r;
    memcpy(&r, x.data(), 8);
    return r;
}
template <class T>
static H mixv(H h, const T &v) {
    return mix(h, &v, sizeof v);
}
struct FakeGpu final : metal::Gpu {
    std::vector<uint8> vram = std::vector<uint8>(kVDP2VRAMSize, 0xAA), vram1 = std::vector<uint8>(kVDP1VRAMSize, 0xAA);
    H vramHash = 0;
    bool vramStale = true;
    std::array<H, 2> fb{1, 2}, fbhr{3, 4};
    H lncl = 0;
    uint32 commonStartOff = 0;
    std::array<H, 512> layer{}, comp{}, hr{};
    std::array<uint32, 512> layerW{}, compW{};
    // what is on the "display": hash of the image lines
    std::vector<H> image;
    uint32 iw = 0, ih = 0, is = 0;
    bool shown = false;
    uint64 layerLines = 0, compLines = 0, hrLines = 0, uploads = 0, uploadBytes = 0, same = 0, frames = 0;
    bool failed = false, failNow = false;
    bool lnFail = false;
    H VH() {
        if (vramStale) {
            vramHash = mix(7, vram.data(), vram.size());
            vramStale = false;
        }
        return vramHash;
    }
    void UploadVRAM(uint32 o, const void *d, uint32 n) override {
        if (failNow)
            return;
        memcpy(&vram[o], d, n);
        vramStale = true;
        ++uploads;
        uploadBytes += n;
    }
    void UploadSpriteFB(uint32 o, const void *d, uint32 n) override {
        if (failNow)
            return;
        for (uint32 i = 0; i < 2; i++)
            if (o < (i + 1) * kVDP1FBRAMSize && o + n > i * kVDP1FBRAMSize)
                fb[i] = mix(mixv(5, o), d, n);
    }
    bool EnableVdp1(std::string &) override {
        return true;
    }
    void Vdp1UploadVRAM(uint32 o, const void *d, uint32 n) override {
        if (failNow)
            return;
        memcpy(&vram1[o], d, n);
    }
    void Vdp1UploadFBRAM(uint32 o, const void *d, uint32 n) override {
        if (failNow)
            return;
        for (uint32 k = 0; k < 8; k++) {
            if (o < (k + 1) * kVDP1FBRAMSize && o + n > k * kVDP1FBRAMSize) {
                fb[k & 1] = mixv(mix(mixv(fb[k & 1], o), d, n), k);
            }
        }
    }
    void Vdp1ClearFBRAM(bool h, uint32 o, uint32 n) override {
        if (failNow)
            return;
        if (!h) {
            for (uint32 k = 0; k < 8; k++)
                if (o < (k + 1) * kVDP1FBRAMSize && o + n > k * kVDP1FBRAMSize)
                    fb[k & 1] = mixv(mixv(fb[k & 1], o), n);
        } else {
            uint32 sz = n;
            uint32 k = o / sz;
            fbhr[k & 1] = mixv(mixv(fbhr[k & 1], o), n);
        }
    }
    static uint32 drawFB(const void *c) {
        VDP1CommonRenderParams p;
        memcpy(&p, c, sizeof p);
        return p.displayParams.drawFB;
    }
    void Vdp1Draw(const metal::Vdp1DrawParams &p) override {
        if (failNow)
            return;
        H h = mix(9, p.constants, p.constantsSize);
        h = mix(h, p.spans, p.spansSize);
        h = mix(h, p.commands, p.commandsSize);
        auto &f = (p.hr ? fbhr : fb)[drawFB(p.constants)];
        f = mixv(f, h);
    }
    void Vdp1Erase(const metal::Vdp1ErasePassParams &p) override {
        if (failNow)
            return;
        auto &f = (p.hr ? fbhr : fb)[drawFB(p.constants) ^ 1];
        f = mix(mixv(f, 11), p.constants, p.constantsSize);
    }
    void Vdp1WriteFB(const metal::Vdp1FBWritePassParams &p) override {
        if (failNow)
            return;
        auto &f = (p.hr ? fbhr : fb)[drawFB(p.constants)];
        f = mix(mix(f, p.constants, p.constantsSize), p.writes, p.writesSize);
    }
    bool Vdp1EnableHR(uint32 s, std::string &) override {
        if (s > hrCap) {
            hrCap = s;
            fbhr[0] = mixv(mixv(77, s), ++garbage);
            fbhr[1] = mixv(fbhr[0], 1);
        }
        return true;
    }
    uint32 hrCap = 0;
    H garbage = 0;
    void Vdp1ResyncHR(const metal::Vdp1ResyncPassParams &p) override {
        if (failNow)
            return;
        uint32 i = drawFB(p.constants);
        fbhr[i] = mix(mixv(13, fb[i]), p.constants, p.constantsSize);
    }
    void Vdp1DownsampleHR(const metal::Vdp1ResyncPassParams &p) override {
        if (failNow)
            return;
        uint32 i = drawFB(p.constants);
        fb[i] = mix(mixv(17, fbhr[i]), p.constants, p.constantsSize);
    }
    void Vdp1DownloadHRFBRAM(void *, uint32) override {}
    void Vdp1DebugPixelBuffers(uint32 &, uint32 &, uint32 &, uint32 &) override {}
    void Vdp1DownloadVRAM(void *, uint32) override {}
    void Vdp1DownloadFBRAM(void *d, uint32 n) override {
        memset(d, (int)(fb[0] & 0xFF), n / 2);
        memset((char *)d + n / 2, (int)(fb[1] & 0xFF), n / 2);
    }
    static VDP2CommonRenderParams common0(const void *c) {
        VDP2CommonRenderParams p;
        memcpy(&p, c, sizeof p);
        return p;
    }
    H inputs(const metal::LayerPassParams &p, VDP2CommonRenderParams c) {
        c.startY = 0;
        H h = mixv(19, c);
        h = mix(h, p.layerParams, p.layerParamsSize);
        h = mix(h, p.cramColors, p.cramColorsSize);
        h = mix(h, p.cramRotCoeffs, p.cramRotCoeffsSize);
        h = mixv(h, VH());
        h = mixv(h, p.hres);
        h = mixv(h, p.meshLayer);
        return h;
    }
    H rot(const metal::LayerPassParams &p, uint32 y) {
        auto *b = (const VDP2RotParamBase *)p.rotParamBases;
        H h = 23;
        for (int i = 0; i < 2; i++)
            h = mix(h, b + i * kMaxNormalResV, sizeof(*b) * (std::min<uint32>(y, kMaxNormalResV - 1) + 1));
        return h;
    }
    static uint32 outY(const VDP2CommonRenderParams &c, uint32 y) {
        const bool il = c.displayParams.interlaceMode >= 2 && !c.displayParams.exclusiveMonitor;
        if (!c.enhancements.deinterlace && il)
            return (y << 1 | c.displayParams.oddField) & 511;
        return y & 511;
    }
    void RenderLayers(const metal::LayerPassParams &p) override {
        if (failNow)
            return;
        auto c = common0(p.common);
        H in = mixv(inputs(p, c), fb[c.spriteParams.displayFB]);
        layerLines += p.numLines;
        const bool r = c.layerParams.bgEnabled >> 4;
        for (uint32 y = c.startY; y < c.startY + p.numLines && y < 512; y++) {
            H h = mixv(in, y);
            if (r)
                h = mixv(h, rot(p, y));
            layer[outY(c, y)] = h;
            layerW[outY(c, y)] = p.hres;
        }
    }
    void Compose(const metal::ComposePassParams &p) override {
        if (failNow)
            return;
        auto c = common0(p.common);
        uint32 s = c.startY;
        c.startY = 0;
        H in = mix(mixv(mixv(29, c), p.hres), p.composeParams, p.composeParamsSize);
        compLines += p.numLines;
        auto *l = (const uint32 *)p.lnclBack;
        for (uint32 y = s; y < s + p.numLines && y < 512; y++) {
            uint32 o = outY(c, y);
            uint32 ly = (c.displayParams.interlaceMode >= 2 && !c.displayParams.exclusiveMonitor) ? o >> 1 : o;
            ly &= 255;
            comp[o] = mixv(mixv(mixv(mixv(in, y), l[ly]), l[ly + 256]), layer[o]);
        }
    }
    void ComposeHR(const metal::LayerPassParams &p, const metal::ComposePassParams &q, uint32 scale, uint32, uint32,
                   uint32 ps, uint32 pn) override {
        if (failNow)
            return;
        auto c = common0(q.common);
        H in = mixv(inputs(p, c), fbhr[c.spriteParams.displayFB]);
        in = mixv(in, fb[c.spriteParams.displayFB]);
        in = mix(mixv(in, scale), q.composeParams, q.composeParamsSize);
        hrLines += q.numLines;
        auto *l = (const uint32 *)q.lnclBack;
        for (uint32 y = c.startY; y < c.startY + q.numLines && y < 256; y++) {
            bool plane = y >= ps && y < ps + pn;
            H h = mixv(41, comp[y]);
            if (plane) {
                h = mixv(mixv(mixv(mixv(mixv(h, in), y), l[y]), l[y + 256]), layer[y]);
                if (c.layerParams.bgEnabled >> 4)
                    h = mixv(h, rot(p, y));
            }
            h = mixv(h, scale);
            hr[y] = h;
        }
    }
    metal::FinishedFrame FinishFrame(uint32 w, uint32 h, uint32 s, bool sameImage) override {
        ++frames;
        if (failNow) {
            failNow = false;
            failed = true;
            lnFail = true;
            shown = false;
        } else if (sameImage && shown) {
            ++same;
        } else {
            image.assign((s > 1 ? hr : comp).begin(), (s > 1 ? hr : comp).begin() + std::min<uint32>(h, 512));
            iw = w;
            ih = h;
            is = s;
            shown = true;
        }
        metal::FinishedFrame f;
        f.displayed = true;
        f.width = w;
        f.height = h;
        f.scale = s;
        return f;
    }
    bool TakeFailure() override {
        bool f = failed;
        failed = false;
        return f;
    }
    void SetDisplaySink(std::shared_ptr<MetalDisplaySink>) override {
        shown = false;
    }
};
static FakeGpu *g_last = nullptr;
std::unique_ptr<metal::Gpu> metal::Gpu::Create(void *, std::string &) {
    auto p = std::make_unique<FakeGpu>();
    g_last = p.get();
    return p;
}

struct Console {
    VDPState st;
    config::VDP2DebugRender dbg;
    config::VDP2AccessPatternsConfig ap;
    std::unique_ptr<MetalVDPRenderer> r;
    FakeGpu *g;
    uint32 HR = 320, VR = 224;
    bool ex = false;
    Console(bool reuse, bool gpuVdp1, const config::Enhancements &en) {
        st.Reset(true);
        st.mem1.VRAM.fill(0);
        st.mem2.VRAM.fill(0);
        st.mem2.CRAM.fill(0);
        for (auto &f : st.mem1.FBRAM)
            f.fill(0);
        auto o = MetalVDPRenderer::Create(st, dbg, ap, (void *)1, gpuVdp1);
        r = std::move(o.Value());
        g = g_last;
        r->m_impl->reuseLines = reuse;
        r->ConfigureEnhancements(en);
        r->Reset(true);
    }
    void reg2(uint32 a, uint16 v) {
        st.VDP2WriteReg<false>(a, v, [&](uint32 a, uint16 v) { r->VDP2WriteReg(a, v); });
    }
    void reg1(uint32 a, uint16 v) {
        st.VDP1WriteReg<false>(a, v, [&](uint32 a, uint16 v) { r->VDP1WriteReg(a, v); });
    }
    void vram2(uint32 a, uint16 v) {
        st.mem2.WriteVRAM<uint16>(a, v, [&](uint32 a, uint16 v) { r->VDP2WriteVRAM(a, v); });
    }
    void cram(uint32 a, uint16 v) {
        st.mem2.WriteCRAM<uint16>(a, v, [&](uint32 a, uint16 v) { r->VDP2WriteCRAM(a, v); });
    }
    void vram1(uint32 a, uint16 v) {
        st.mem1.WriteVRAM<uint16>(a, v, [&](uint32 a, uint16 v) { r->VDP1WriteVRAM(a, v); });
    }
    void fbw(uint32 a, uint16 v) {
        st.VDP1WriteFB<uint16>(a, v, [&](uint32 a, uint16 v) { r->VDP1WriteFB(a, v); });
    }
    void cmd(uint32 a) {
        const VDP1Command::Control c{.u16 = st.mem1.ReadVRAM<uint16>(a)};
        r->VDP1ExecuteCommand(a, c);
    }
    void res() {
        static constexpr uint32 h[] = {320, 352, 640, 704}, v[] = {224, 240, 256, 256};
        auto &t = st.regs2.TVMD;
        ex = t.HRESOn & 4;
        HR = h[t.HRESOn & 3];
        VR = ex ? 480 : v[t.VRESOn & (st.regs2.TVSTAT.PAL ? 3 : 1)];
        if (!ex && t.IsInterlaced())
            VR *= 2;
        r->VDP2SetResolution(HR, VR, ex);
    }
    void swap() {
        st.regs1.LatchEraseParameters();
        r->VDP1SwapFramebuffer();
        st.fbIndex.Flip();
    }
};
struct Op {
    int kind;
    uint32 a;
    uint16 v;
};
int main(int argc, char **argv) {
    const int runs = argc > 1 ? atoi(argv[1]) : 40, frames = argc > 2 ? atoi(argv[2]) : 120;
    const char *only = getenv("SEED");
    long bad = 0;
    uint64 L0 = 0, L1 = 0, C0 = 0, C1 = 0, HR0 = 0, HR1 = 0, same = 0, nf = 0, U0 = 0;
    for (int run = 0; run < runs; run++) {
        if (only && atoi(only) != run)
            continue;
        std::mt19937 r(run * 77 + 5);
        auto rnd = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(r); };
        auto chance = [&](int pct) { return rnd(0, 99) < pct; };
        config::Enhancements en;
        const bool gv = chance(85);
        if (gv) {
            en.internalResolution = rnd(1, 4);
            en.skipNativeVDP1 = chance(60);
            en.transparentMeshes = chance(30);
            en.deinterlace = chance(20);
        }
        auto A = std::make_unique<Console>(true, gv, en), B = std::make_unique<Console>(false, gv, en);
        Console *cs[2] = {A.get(), B.get()};
        auto each = [&](auto &&f) {
            for (auto *c : cs)
                f(*c);
        };
        static const uint16 regs[] = {0x0E,  0x10,  0x12,  0x14,  0x16,  0x18,  0x1A,  0x1C,  0x1E, 0x20, 0x22, 0x24,
                                      0x26,  0x28,  0x2A,  0x2C,  0x2E,  0x30,  0x32,  0x34,  0x36, 0x38, 0x3A, 0x3C,
                                      0x3E,  0x40,  0x50,  0x60,  0x70,  0x72,  0x74,  0x76,  0x80, 0x84, 0x90, 0x92,
                                      0x94,  0x96,  0x98,  0x9A,  0xA0,  0xA4,  0xA8,  0xAA,  0xAC, 0xAE, 0xB0, 0xB2,
                                      0xB4,  0xB6,  0xB8,  0xBC,  0xBE,  0xC0,  0xC2,  0xC4,  0xC6, 0xC8, 0xD0, 0xD6,
                                      0xD8,  0xE0,  0xE2,  0xE4,  0xE8,  0xEA,  0xEC,  0xEE,  0xF0, 0xF8, 0xFC, 0x100,
                                      0x108, 0x10C, 0x10E, 0x110, 0x112, 0x114, 0x116, 0x118, 0x11A};
        auto randomOp = [&] {
            int k = rnd(0, 99);
            if (k < 50)
                return Op{0, regs[rnd(0, std::size(regs) - 1)], (uint16)r()};
            if (k < 58)
                return Op{0, 0x114, (uint16)rnd(0, 3)};
            if (k < 75) { // vram, near the tables of the line, back and rotation screens too
                static const uint32 bases[] = {0, 0x100, 0x1000, 0x20000, 0x7FF00};
                return Op{1, (bases[rnd(0, 4)] + rnd(0, 300) * 2) & 0x7FFFE, (uint16)(chance(50) ? rnd(0, 3) : r())};
            }
            if (k < 88)
                return Op{2, (uint32)rnd(0, 0x7FF) * 2, (uint16)(chance(50) ? rnd(0, 3) : r())};
            if (k < 93)
                return Op{0, (uint16)(chance(50) ? 0xAE : 0xAA), (uint16)rnd(0, 0x200)};
            return Op{0, 0x92, (uint16)rnd(0, 64)};
        };
        auto apply = [&](const Op &o) {
            each([&](Console &c) {
                if (o.kind == 0)
                    c.reg2(o.a, o.v);
                else if (o.kind == 1)
                    c.vram2(o.a, o.v);
                else
                    c.cram(o.a, o.v);
            });
        };
        std::map<int, std::vector<Op>> script; // line (-1: vertical blank) -> writes done every frame
        each([&](Console &c) {
            c.reg2(0, 0x8000);
            c.reg2(0x20, 0x3F);
            c.reg2(0xAC, 0x8000 | 0);
            c.reg2(0xAE, 0x100);
            c.reg2(0xF0, 0x0706);
            c.reg2(0xF8, 0x0504);
            for (int i = 0; i < 200; i++)
                c.vram1(0x100 + i * 2, i * 777);
        });
        if (chance(60))
            each([&](Console &c) { c.reg2(0x20, 0x0F | (chance(50) ? 0x30 : 0x10)); });
        {
            uint16 v = chance(50) ? 0x0F : 0x1F;
            if (chance(20))
                v = 0x3F;
            each([&](Console &c) { c.reg2(0x20, v); });
        }
        const int swapEvery = rnd(1, 4);
        const bool lively = chance(15);
        int skipCheck = 0;
        for (int f = 0; f < frames; f++) {
            if (chance(lively ? 60 : 12)) {
                int line = chance(35) ? -1 : rnd(0, 239);
                auto &v = script[line];
                if (!v.empty() && chance(50))
                    v.pop_back();
                else
                    for (int i = rnd(1, 3); i--;)
                        v.push_back(randomOp());
            }
            if (script.size() > 6)
                script.erase(std::next(script.begin(), rnd(0, (int)script.size() - 1)));
            uint16 tvmd = 0x8000;
            static int cur;
            if (f == 0)
                cur = 0x8000;
            if (chance(3)) {
                int m = rnd(0, 9);
                cur = 0x8000 | (m < 4 ? 0 : m < 6 ? 0x10 : m == 6 ? 0x01 : m == 7 ? 0x02 : m == 8 ? 0xC0 : 0x80);
                if (chance(10))
                    cur &= 0x7FFF;
                if (chance(8))
                    cur = 0x8004;
            }
            (void)tvmd;
            if (f == 0 || chance(20) || (cur != (int)A->st.regs2.ReadTVMD()))
                each([&](Console &c) { c.reg2(0, cur); });
            if (chance(2)) { // settings changed
                if (gv) {
                    en.internalResolution = rnd(1, 4);
                    en.skipNativeVDP1 = chance(60);
                    en.transparentMeshes = chance(30);
                    en.deinterlace = chance(20);
                }
                each([&](Console &c) { c.r->ConfigureEnhancements(en); });
            }
            if (chance(2))
                each([&](Console &c) {
                    c.r->PreSaveStateSync();
                    c.r->PostLoadStateSync();
                });
            if (getenv("FAIL") && chance(3)) {
                each([&](Console &c) { c.g->failNow = true; });
                skipCheck = 2;
            }
            for (auto &o : script[-1])
                apply(o);
            const bool il = A->st.regs2.TVMD.IsInterlaced();
            each([&](Console &c) {
                c.st.regs2.TVSTAT.ODD = il ? f & 1 : 1;
                c.res();
                c.st.regs2.LatchTVMD();
                c.r->VDP2LatchTVMD();
                c.r->VDP2BeginFrame();
            });
            if (chance(30))
                for (auto &o : script[-1])
                    apply(o);
            const bool sw = f % swapEvery == 0;
            if (f == 0 || chance(3)) {
                uint16 col = r();
                each([&](Console &c) {
                    c.reg1(6, col);
                    c.reg1(8, 0);
                    c.reg1(0xA, (40 << 9) | 223);
                });
            }
            if (sw)
                each([&](Console &c) {
                    c.swap();
                    c.r->VDP1BeginFrame();
                });
            std::map<int, int> cmds;
            if (sw)
                for (int i = rnd(0, 4); i--;)
                    cmds[rnd(0, 250)] = 1;
            const int lines = il && !A->ex ? A->VR / 2 : A->VR;
            for (int y = 0; y < lines; y++) {
                if (auto it = script.find(y - 1); it != script.end() && y > 0)
                    for (auto &o : it->second)
                        apply(o);
                if (cmds.count(y)) {
                    uint16 x = rnd(0, 300), yy = rnd(0, 200), col = r() | 0x8000;
                    uint16 pm = chance(20) ? 0x100 : 0;
                    uint32 at = 0x200;
                    each([&](Console &c) {
                        const uint16 w[] = {4,
                                            0,
                                            (uint16)pm,
                                            col,
                                            0,
                                            0,
                                            x,
                                            yy,
                                            (uint16)(x + 20),
                                            yy,
                                            (uint16)(x + 20),
                                            (uint16)(yy + 20),
                                            x,
                                            (uint16)(yy + 20)};
                        const uint16 clip[] = {9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 319, 255};
                        for (int i = 0; i < 12; i++)
                            c.vram1(at + 0x20 + i * 2, clip[i]);
                        for (int i = 0; i < 14; i++)
                            c.vram1(at + i * 2, w[i]);
                        c.cmd(at + 0x20);
                        c.cmd(at);
                    });
                }
                if (chance(lively ? 2 : 0)) {
                    uint32 a = rnd(0, 0x1FFFF) * 2;
                    uint16 v = r();
                    each([&](Console &c) { c.fbw(a, v); });
                }
                if (chance(lively ? 1 : 0))
                    each([&](Console &c) { c.r->VDP1SyncFB(); });
                each([&](Console &c) {
                    c.st.regs2.VCNT = y;
                    c.r->VDP2RenderLine(y);
                });
            }
            each([&](Console &c) { c.r->VDP2EndFrame(); });
            if (((f + 1) % swapEvery == 0 && chance(80)) || chance(4)) {
                each([&](Console &c) { c.r->VDP1EraseFramebuffer(0); });
            }
            ++nf;
            if (skipCheck) {
                --skipCheck;
                continue;
            }
            const auto &a = *A->g;
            const auto &b = *B->g;
            if (a.image != b.image || a.iw != b.iw || a.ih != b.ih || a.is != b.is) {
                ++bad;
                if (bad <= 8) {
                    size_t i = 0;
                    while (i < a.image.size() && i < b.image.size() && a.image[i] == b.image[i])
                        ++i;
                    printf(
                        "run %d frame %d differs from line %zu (%ux%u @%u vs %ux%u @%u) gpuVDP1 %d scale %u rbg %x\n",
                        run, f, i, a.iw, a.ih, a.is, b.iw, b.ih, b.is, gv, en.internalResolution,
                        (unsigned)A->st.regs2.bgEnabled[4]);
                }
            }
        }
        L0 += B->g->layerLines;
        L1 += A->g->layerLines;
        C0 += B->g->compLines;
        C1 += A->g->compLines;
        HR0 += B->g->hrLines;
        HR1 += A->g->hrLines;
        same += A->g->same;
        U0 += A->g->uploads;
    }
    printf("%ld of %llu frames differ; layer lines %llu -> %llu, composed %llu -> %llu, scaled up %llu -> %llu, images "
           "not handed over again %llu\n",
           bad, (unsigned long long)nf, (unsigned long long)L0, (unsigned long long)L1, (unsigned long long)C0,
           (unsigned long long)C1, (unsigned long long)HR0, (unsigned long long)HR1, (unsigned long long)same);
    return bad != 0;
}
// (zeroed memory, so that both consoles start out the same)
void *operator new(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p)
        abort();
    return p;
}
void *operator new(size_t n, std::align_val_t a) {
    void *p = aligned_alloc((size_t)a, (n + (size_t)a - 1) & ~((size_t)a - 1));
    if (!p)
        abort();
    memset(p, 0, n);
    return p;
}
void operator delete(void *p) noexcept {
    free(p);
}
void operator delete(void *p, size_t) noexcept {
    free(p);
}
void operator delete(void *p, std::align_val_t) noexcept {
    free(p);
}
void operator delete(void *p, size_t, std::align_val_t) noexcept {
    free(p);
}
