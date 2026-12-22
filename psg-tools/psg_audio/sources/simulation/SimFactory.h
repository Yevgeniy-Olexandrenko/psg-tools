#pragma once

#include <memory>
#include <vector>
#include "ChipSim.h"
#include "stream/Stream.h"

// Creates the simulators for the chips of a file. They give frames for one or two
// PSGs, which Create describes in stream.schip. The user selects the destination
// chips in stream.dchip.
//
// The clock of the PSGs is the first of these that Chip::Clock supports:
// 1. the clock that the user selects;
// 2. the clock of a source chip;
// 3. half of that clock if it is too high, twice that clock if it is too low;
// 4. Chip::Clock::Default.
//
// The PSGs for the source chips:
// - One AY8910 or SN76489: a PSG of the model in the file, or an AY8910 for the
//   SN76489. A dual chip takes two PSGs. The selected model is not used here.
// - One chip of the NES or the Game Boy: one PSG, or two if the user selects two.
// - Two different chips: one PSG for each (SimHybrid).
// In the last two cases the PSGs have the selected model and output. The defaults
// are YM2149 (NES, Game Boy), AY8910 (SN76489), the model in the file (AY8910)
// and mono.
namespace SimFactory
{
	struct Source
	{
		ChipSim::Type type;
		int clock; // Hz, after the clock divider of the chip
		Chip::Model model = Chip::Model::Unknown; // of an AY8910, if the file has it
		bool dual = false; // two chips of this type; only for one source, AY8910 or SN76489
	};

	// Returns null, and does not change the stream, for more than two chips, or for
	// two chips when the user selects one PSG.
	std::shared_ptr<ChipSim> Create(const std::vector<Source>& sources, Stream& stream);
}
