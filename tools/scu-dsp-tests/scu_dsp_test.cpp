// Checks how the SCU DSP handles DMA transfers to its own program RAM and the flag that tells programs about transfers.
//
// Shining Force III draws the ring around the active character and the magic effects with DSP programs that rely on both.
// The effects come out as scattered slivers if the code ends up in the wrong place, and not at all if the program never
// sees that a transfer has started (T0).
//
// Usage: scu_dsp_test (prints the checks that fail, exits with 1 if there are any)
//
// Build with the include paths of the core library, along with scu_dsp.cpp (see build.sh).
#include <ymir/hw/scu/scu_dsp.hpp>

#include <array>
#include <cstdio>
#include <memory>
#include <vector>

using namespace ymir;

namespace {

constexpr uint32 kCodeAddress = 0x600'1000; // where the transfers read from

constexpr uint32 kNOP = 0x0000'0000;
constexpr uint32 kEND = 0xF000'0000;
constexpr uint32 kENDI = 0xF800'0000;

// MVI SImm,[d]
constexpr uint32 MVI(uint32 dst, uint32 imm) {
    return 0x8000'0000 | (dst << 26) | (imm & 0x1FF'FFFF);
}
// MVI SImm,[d],<cond>
constexpr uint32 MVICond(uint32 dst, uint32 cond, uint32 imm) {
    return 0x8200'0000 | (dst << 26) | (cond << 19) | (imm & 0x7'FFFF);
}
// DMA D0,PRG,SImm
constexpr uint32 LoadProgram(uint32 count) {
    return 0xC001'0400 | count;
}

constexpr uint32 MC0 = 0, RA0 = 6, WA0 = 7, PC = 12;
constexpr uint32 kCondZ = 0b100001;   // Z=1
constexpr uint32 kCondT0 = 0b101000;  // T0=1
constexpr uint32 kCondNT0 = 0b001000; // T0=0

constexpr uint32 kLoadBank1 = 0xC001'0103; // DMA D0,MC1,#3

// JMP <cond>,SImm
constexpr uint32 JMPCond(uint32 cond, uint32 target) {
    return 0xD200'0000 | (cond << 19) | target;
}

struct Machine {
    std::array<uint8, 0x100000> ram{};
    sys::SH2Bus bus;
    scu::SCUDSP dsp{bus};
    int interrupts = 0;

    // code is what the transfers bring in
    Machine(const std::vector<uint32> &program, const std::vector<uint32> &code) {
        bus.MapArray(0x600'0000, 0x7FF'FFFF, ram, true);
        for (size_t i = 0; i < code.size(); ++i) {
            bus.Write<uint32>(kCodeAddress + i * 4, code[i]);
        }
        dsp.SetTriggerDSPEndCallback({this, [](void *ctx) { ++static_cast<Machine *>(ctx)->interrupts; }});
        for (size_t i = 0; i < program.size(); ++i) {
            dsp.programRAM[i].u32 = program[i];
        }
        dsp.WritePC<false>(0);
        dsp.programExecuting = true;
    }

    void Run(uint32 instructions = 100) {
        dsp.Run<false>(instructions * 2);
    }

    // The values the program has written to data RAM bank 0
    std::vector<uint32> Output() const {
        return {dsp.dataRAM[0].begin(), dsp.dataRAM[0].begin() + dsp.CT.array[0]};
    }
};

int failures = 0;

void Check(const char *what, bool ok) {
    if (!ok) {
        std::printf("FAILED: %s\n", what);
        ++failures;
    }
}

} // namespace

int main() {
    const std::vector<uint32> code{MVI(MC0, 11), MVI(MC0, 22), kEND};

    {
        // The way games do it: the MVI to PC sets where the code goes and TOP, where the program continues
        auto m = std::make_unique<Machine>(
            std::vector<uint32>{MVI(RA0, kCodeAddress >> 2), LoadProgram(3), MVI(PC, 0x40), MVI(MC0, 1), MVI(PC, 0x40),
                                MVI(MC0, 2)},
            code);
        m->Run();
        Check("MVI to PC: the code goes to its destination", m->dsp.programRAM[0x40].u32 == code[0] &&
                                                                 m->dsp.programRAM[0x41].u32 == code[1] &&
                                                                 m->dsp.programRAM[0x42].u32 == code[2]);
        Check("MVI to PC: the program isn't overwritten", m->dsp.programRAM[3].u32 == MVI(MC0, 1) &&
                                                              m->dsp.programRAM[4].u32 == MVI(PC, 0x40) &&
                                                              m->dsp.programRAM[5].u32 == MVI(MC0, 2));
        Check("MVI to PC: the program continues and runs the new code", m->Output() == std::vector<uint32>{1, 2, 11, 22});
        Check("MVI to PC: the program ends", !m->dsp.programExecuting && !m->dsp.dmaRun);
        Check("MVI to PC: RA0 is updated", m->dsp.dmaReadAddr == kCodeAddress + 12);
    }
    for (const uint32 reg : {RA0, WA0}) {
        // Writes to RA0 and WA0 wait for the transfer, which goes to the address that follows. TOP is 0x10 here.
        auto m = std::make_unique<Machine>(std::vector<uint32>{MVI(RA0, kCodeAddress >> 2), 0x0000'1B10, LoadProgram(3),
                                                               MVI(reg, 0x600'2000 >> 2), kNOP, kNOP, kNOP},
                                           code);
        m->dsp.programRAM[0x10].u32 = MVI(MC0, 3);
        m->dsp.programRAM[0x11].u32 = kEND;
        m->Run();
        Check("MVI to RA0/WA0: the code follows the instruction", m->dsp.programRAM[4].u32 == code[0] &&
                                                                      m->dsp.programRAM[6].u32 == code[2]);
        Check("MVI to RA0/WA0: the program continues from TOP", m->Output() == std::vector<uint32>{3});
        Check("MVI to RA0/WA0: the new address stays",
              (reg == RA0 ? m->dsp.dmaReadAddr : m->dsp.dmaWriteAddr) == 0x600'2000);
    }
    {
        // Ending the program with a transfer waiting continues from TOP instead
        auto m = std::make_unique<Machine>(
            std::vector<uint32>{MVI(RA0, kCodeAddress >> 2), 0x0000'1B10, LoadProgram(3), kENDI}, code);
        m->dsp.programRAM[0x10].u32 = MVI(MC0, 4);
        m->dsp.programRAM[0x11].u32 = kEND;
        m->Run();
        Check("ENDI: the program continues from TOP", m->Output() == std::vector<uint32>{4});
        Check("ENDI: the interrupt is triggered", m->interrupts == 1);
    }
    {
        // No bus at the address: nothing is transferred and the program goes on
        auto m = std::make_unique<Machine>(
            std::vector<uint32>{MVI(RA0, 0x100'0000 >> 2), LoadProgram(3), MVI(MC0, 5), kEND}, code);
        m->Run();
        Check("Invalid address: the program goes on", m->Output() == std::vector<uint32>{5} && !m->dsp.programExecuting);
    }
    {
        // A waiting transfer doesn't stall the SH-2s, and setting PC from outside drops it
        auto m = std::make_unique<Machine>(std::vector<uint32>{MVI(RA0, kCodeAddress >> 2), LoadProgram(3), kNOP}, code);
        m->Run(4);
        Check("Waiting: the transfer waits", m->dsp.IsProgramDMAPending());
        Check("Waiting: not reported as active", !m->dsp.IsDMAActive());
        m->dsp.programExecuting = false;
        m->dsp.WritePC<false>(0x40);
        Check("Waiting: dropped when PC is set", !m->dsp.dmaRun);
    }
    {
        // A conditional MVI to PC that isn't done is still an instruction like any other
        auto m = std::make_unique<Machine>(std::vector<uint32>{MVICond(PC, kCondZ, 0x40), MVI(MC0, 6), kEND}, code);
        m->Run();
        Check("Conditional MVI to PC, not done: the next instruction runs once", m->Output() == std::vector<uint32>{6});
    }
    {
        // Shining Force III waits for a transfer to start and then for it to end
        const std::vector<uint32> program{MVI(RA0, kCodeAddress >> 2), kLoadBank1, JMPCond(kCondNT0, 2), JMPCond(kCondT0, 3),
                                          kNOP, MVI(MC0, 7), kEND};
        auto m = std::make_unique<Machine>(program, code);
        m->Run(4);
        Check("T0: set after a transfer starts", m->dsp.IsDMABusy());
        Check("T0: doesn't stall the SH-2s", !m->dsp.IsDMAActive());
        Check("T0: the data is there already", m->dsp.dataRAM[1][0] == code[0] && m->dsp.dataRAM[1][2] == code[2]);
        m->Run();
        Check("T0: the program goes on once the transfer ends",
              m->Output() == std::vector<uint32>{7} && !m->dsp.programExecuting && !m->dsp.IsDMABusy());

        // Save states don't have the flag: a program that was about to wait for it, or got stuck there, has to go on
        for (uint32 instructions = 2; instructions < 12; ++instructions) {
            auto before = std::make_unique<Machine>(program, code);
            before->Run(instructions);
            savestate::SCUDSPState state{};
            before->dsp.SaveState(state);
            auto after = std::make_unique<Machine>(program, code);
            after->dsp.LoadState(state);
            after->Run();
            Check("T0: the program goes on after loading a save state",
                  after->Output() == std::vector<uint32>{7} && !after->dsp.programExecuting);
        }
    }
    {
        // MOV MC0,X with MOV #-1,MC0: the write is ignored, CT0 only moves for the read
        auto m = std::make_unique<Machine>(std::vector<uint32>{0x0240'10FF, 0x0240'10FF, kEND}, code);
        m->Run();
        Check("Read and write of the same bank: CT moves by one", m->dsp.CT.array[0] == 2);
        Check("Read and write of the same bank: nothing is written", m->dsp.dataRAM[0][0] == 0);
    }

    std::printf(failures == 0 ? "All checks passed\n" : "%d checks failed\n", failures);
    return failures != 0;
}
