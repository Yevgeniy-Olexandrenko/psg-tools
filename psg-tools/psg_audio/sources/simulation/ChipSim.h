#pragma once

#include "stream/Frame.h"
#include "stream/Chip.h"

class ChipSim
{
public:
	enum class Type { RP2A03, SN76489, LR35902, AY8910, Hybrid };

	ChipSim(Type type);
	virtual ~ChipSim() = default;

	Type type() const
	{
		return m_type;
	}

	virtual void ConfigureClock(int srcClock, int dstClock)
	{
		m_srcClock = srcClock;
		m_dstClock = dstClock;
	}

	// The simulator of a chip type, or null. The decoder sends the writes to it.
	virtual ChipSim* Find(Type type)
	{
		return (type == m_type ? this : nullptr);
	}

public:
	virtual void Reset() = 0;
	virtual void Write(int chip, Register reg, uint8_t data) = 0;
	// Used by the machines. A chip without readable registers gives 0xFF.
	virtual uint8_t Read(int chip, Register reg) { return 0xFF; }
	virtual void WriteMemory(uint16_t addr, const uint8_t* data, uint32_t size) {}
	virtual void Simulate(int samples) = 0;
	virtual void Convert(Frame& frame) = 0;

protected:
	// period * dstClock / srcClock / divider, rounded once
	uint16_t ConvertPeriod(uint32_t period, uint32_t divider = 1) const
	{
		uint64_t num = uint64_t(period) * m_dstClock;
		uint64_t den = uint64_t(m_srcClock) * divider;
		uint64_t converted = (num + den / 2) / den;
		return uint16_t(converted > 0xFFFF ? 0xFFFF : converted);
	}

	void EnableTone(uint8_t& mixer, int chan) const
	{
		mixer &= ~(1 << chan);
	}

	void EnableNoise(uint8_t& mixer, int chan) const
	{
		mixer &= ~(1 << (3 + chan));
	}

	static float Decibels(float ratio);

	// The output levels of the PSG volumes, full scale 1. The AY8930 uses the levels
	// of the YM2149; its expanded mode has 32 volumes, the other modes 16.
	void ConfigureLevels(Chip::Model model, bool expMode);
	float   VolumeToLevel(uint8_t volume) const;
	uint8_t LevelToVolume(float level) const;
	void    UpdateVolumes(Frame::Registers& regs, const uint8_t* volumes) const;

	// The duties of the NES and Game Boy pulses: 12.5, 25, 50 and 75% (index 0-3).
	// One PSG plays all of them as a 50% square of the same power (k_squareGains).
	// Two PSGs add a square an octave up (k_dutyGains: the square, the octave).
	// The AY8930 has the same duties, with the codes 2-5.
	static const float k_dutyRatios[4];
	static const float k_squareGains[4];
	static const float k_dutyGains[4][2];
	static const uint8_t k_ay8930DutyOffset = 0x02;

	// In the expanded mode the AY8930 noise toggles after (LFSR & AND | OR) periods.
	// The AND mask 13, with a period of half the source shift, is the closest by ear
	// to the white noise of the NES and the Game Boy.
	static const uint8_t k_ay8930NoiseAndMask = 0x0D;

	// The noise of the source chip:
	// shift: the source clocks between two shifts of the LFSR.
	// steps: the length of the sequence that a short LFSR repeats. This periodic
	// noise is a buzz with the pitch srcClock / (steps * shift).
	uint16_t NoisePeriod(uint32_t shift) const;
	bool     PeriodicNoiseAsTone(int steps, uint32_t shift) const;
	uint16_t PeriodicNoisePeriod(int steps, uint32_t shift) const;
	float    PeriodicNoiseGain(int steps, uint32_t shift) const;
	void     UpdateAY8930Noise(Frame::Registers& regs, uint32_t shift, int steps) const;

	// Mixes the noise into the pulses A and C when no channel is free for it.
	// levels, duties: of the two pulses. target: the level of the noise.
	// age: the frames since the noise started. last: the mask of the last frame.
	// orMixing: tone OR noise (AY8930), else tone AND noise.
	// Returns the mask of the channels to use, and the gain for their volumes.
	// A noise more than maskingDb under the pulses plays only while age < attackFrames.
	uint8_t  ShareNoise(const float* levels, const float* duties, float target, int age, uint8_t last, bool orMixing, float& gain,
		float maskingDb = 12.f, int attackFrames = 2) const;

protected:
	Type     m_type;
	uint32_t m_srcClock;
	uint32_t m_dstClock;

	const float* m_levels;
	int m_levelsCount;
	int m_levelsStep;
};
