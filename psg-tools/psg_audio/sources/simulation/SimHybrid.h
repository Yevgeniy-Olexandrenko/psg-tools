#pragma once

#include <memory>
#include "ChipSim.h"

// Two different source chips on two PSGs. Each simulator works as for one PSG:
// it uses chip 0 of its own frame. The result of simulator i goes to chip i.
class SimHybrid : public ChipSim
{
public:
	SimHybrid(std::shared_ptr<ChipSim> sim0, std::shared_ptr<ChipSim> sim1);

	ChipSim* Find(Type type) override;

	void Reset() override;
	// The writes and the reads of chip i go to chip 0 of simulator i.
	void Write(int chip, Register reg, uint8_t data) override;
	uint8_t Read(int chip, Register reg) override;
	void Simulate(int samples) override;
	void Convert(Frame& frame) override;

private:
	std::shared_ptr<ChipSim> m_sims[2];
	Frame m_frames[2]; // of the simulators; they keep the registers between the frames
};
