#pragma once

#include <memory>
#include <complex>
#include "ChipSim.h"
#include "stream/Chip.h"
#include "processing/ChipClockRateConvert.h"

// The AY8910 of a VGM or a machine. A frame keeps the last write of a register.
// The volumes are different: some players write a volume many times in a frame to
// make a sound, a tone with a gate or a digital sound. Then the frame gets one
// volume of the same loudness: the level of the fundamental of the gated tone,
// or the mean level when the tone is off.
class SimAY8910 : public ChipSim
{
public:
	SimAY8910();

	void ConfigureClock(int srcClock, int dstClock) override;
	void Reset() override;
	void Write(int chip, Register reg, uint8_t data) override;
	uint8_t Read(int chip, Register reg) override;
	void Simulate(int samples) override;
	void Convert(Frame& frame) override;

private:
	struct Channel
	{
		uint32_t phase; // of the tone, clocks from the start of its period
		int  writes;    // of the volume in this frame
		bool envelope;  // one of these writes selects the envelope
		float firstWrite, lastWrite; // the times of these writes, clocks from the start of the frame

		// The sums over the frame. output: the fundamental of the tone at the
		// levels written. reference: the same at the full level. levelSum: the
		// level x clocks. time: the clocks.
		std::complex<float> output;
		std::complex<float> reference;
		float levelSum;
		float time;
	};

	void ResetFrame();
	uint8_t FrameVolume(int chip, int chan) const;

	Frame m_frame;
	ChipDecoder m_decoder;
	std::unique_ptr<ChipClockRateConvert> m_convert;
	bool     m_bankB[2]{}; // the AY8930 bank B is selected, for the reads
	Channel  m_channels[2][3];
	uint64_t m_clockRest; // the remainder of the samples to clocks conversion
};
