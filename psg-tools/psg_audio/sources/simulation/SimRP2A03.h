#pragma once

#include <vector>
#include "ChipSim.h"
#include "stream/Chip.h"
#include "emulation/RP2A03Apu.h"

class SimRP2A03 : public ChipSim, public RP2A03Apu
{
public:
    enum class OutputType
    {
        SingleChip, DoubleChip, AY8930Chip,
        AY8930DoubleChip // the 1st AY8930 plays the APU, the 2nd one the DMC
    };

    SimRP2A03();

    void ConfigureClock(int srcClock, int dstClock) override;
    void ConfigureOutput(OutputType outputType, Chip::Model model);

    void Reset() override;
    void Write(int chip, Register reg, uint8_t data) override;
    uint8_t Read(int chip, Register reg) override;
    void WriteMemory(uint16_t addr, const uint8_t* data, uint32_t size) override;
    void Simulate(int samples) override;
    void Convert(Frame& frame) override;

private:
    struct State;

    void ConvertToSingleChip(const State& state, Frame& frame);
    void ConvertToDoubleChip(const State& state, Frame& frame);
    void ConvertToAY8930Chip(const State& state, Frame& frame);

    template<Register::Value shape_reg, Register::Period period_reg>
    void ConvertTriangle(const State& state, Frame& frame, uint8_t& mixer, uint8_t* volumes);

    void    PlaceNoise(State& state);
    uint8_t SharedNoiseChannels(const State& state, float& gain) const;
    void    MixNoise(const State& state, uint8_t& mixer, uint8_t* volumes) const;
    bool    ShortNoiseAsTone(const State& state) const;

    struct DmcTone;

    void StartDmcSample();
    bool DmcWindow(std::vector<float>& x, double& rate, float& rms, float& levelScale, int frames);
    void FindDmcTones(const std::vector<float>& x, double rate, DmcTone* tones, double& noiseShare, double& shiftRate) const;
    void TrackDmcTones(DmcTone* tones);
    int  DmcDuty(const DmcTone& tone, double rate, int index);
    void ConvertDmcChip(Frame::Registers& regs);

    float   PulseLevel   (const State& state, int index) const;
    uint8_t PulseVolume  (const State& state, int index) const;
    float   NoiseLevel   (const State& state) const;
    uint8_t NoiseVolume  (const State& state) const;

private:
    OutputType m_outputType;
    int m_triangleHold;      // frames left to hold the level of a stopped triangle
    bool m_trianglePlayed;      // in the last frame
    bool m_triangleInterrupted; // by a noise hit in the last frame
    int m_noiseHead;            // frames left of a noise hit in channel B

    uint8_t m_noiseChannels; // mask of the noise channels in the last frame
    int m_noiseAge;          // frames since the last hit of the noise
    uint8_t m_noiseVolume;   // NES volume of the noise in the last frame
    bool m_noiseRestarted;   // by a write of the length since the last frame

    bool m_dmcChip;                 // the 2nd AY8930 plays the DMC
    int m_dmcDuty[2];               // codes of the duties of its tones in the last frame
    double m_dmcPitch[2];           // of its tones in the last frame, Hz, 0 for none
    std::vector<uint8_t> m_dmcWave; // the DMC counter after each bit of the current sample
    double m_dmcRate;               // bits per second
    bool m_dmcLoop;
    int m_dmcElapsed;               // output samples since the sample started
    int m_frameSamples;             // output samples of a frame

    float m_psgTriangleRms; // AC RMS of the envelope triangle of the PSG
};
