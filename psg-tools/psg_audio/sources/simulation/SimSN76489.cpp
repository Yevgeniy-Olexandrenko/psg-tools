#include "SimSN76489.h"

namespace
{
    const float k_gainDefaultValue = 1.0f; // 1.75f;
    const float k_noiseVolumePower = std::sqrt(2.0f);
}

SimSN76489::SimSN76489()
	: ChipSim(Type::SN76489)
{
	Reset();
}

void SimSN76489::Reset()
{
    for (int chip = 0; chip < 2; ++chip)
    {
        for (int i = 0; i <= 3; i++)
        {
            SN76489[chip].Registers[2 * i] = 1; // tone period
            SN76489[chip].Registers[2 * i + 1] = 0xf; // attenuation: off
        }
        SN76489[chip].LatchedRegister = 0;
        SN76489[chip].NoiseFreq = 0x10;
    }
}

void SimSN76489::Write(int chip, Register reg, uint8_t data)
{
    unsigned int index;

    if (data & 0x80)
    {
        // latch byte: 1 cc t dddd (channel, type, data)
        SN76489[chip].LatchedRegister = index = (data >> 4) & 0x07;
    }
    else
    {
        // data byte: 0 x dddddd, for the latched register
        index = SN76489[chip].LatchedRegister;
    }

    switch (index)
    {
    case 0:
    case 2:
    case 4: // tone period, 10 bits
    {
        if (data & 0x80)
        {
            // the low 4 bits
            SN76489[chip].Registers[index] = (SN76489[chip].Registers[index] & 0x3f0) | (data & 0xf);
        }
        else
        {
            // the high 6 bits
            SN76489[chip].Registers[index] = (SN76489[chip].Registers[index] & 0x00f) | ((data & 0x3f) << 4);
        }

        // the period 0 works as 1
        if (SN76489[chip].Registers[index] == 0)
        {
            SN76489[chip].Registers[index] = 1;
        }
        break;
    }

    case 1:
    case 3:
    case 5: // tone attenuation
    {
        data &= 0x0f;
        SN76489[chip].Registers[index] = data;
        break;
    }

    case 6: // noise control
    {
        SN76489[chip].Registers[6] = data & 0x0f;

        // the noise period: 0x10, 0x20, 0x40, or 0x80 for the period of tone 3
        SN76489[chip].NoiseFreq = 0x10 << (data & 0x3);
        break;
    }

    case 7: // noise attenuation
    {
        data &= 0x0f;
        SN76489[chip].Registers[7] = data;
        break;
    }
    }
}

void SimSN76489::Simulate(int samples)
{
	// TODO
}

void SimSN76489::Convert(Frame& frame)
{
    for (int chip = 0; chip < 2; ++chip)
    {
        bool enable0 = (SN76489[chip].Registers[1] != 0x0F);
        bool enable1 = (SN76489[chip].Registers[3] != 0x0F);
        bool enable2 = (SN76489[chip].Registers[5] != 0x0F);
        bool enable3 = (SN76489[chip].Registers[7] != 0x0F && (SN76489[chip].Registers[6] & 0x04));

        uint8_t mixer = 0x3F;

        // Tone 1 -> Square A
        if (enable0)
        {
            uint16_t period = ConvertPeriod(SN76489[chip].Registers[0] << 1);
            uint8_t  volume = ConvertVolume(SN76489[chip].Registers[1]);

            EnableTone(mixer, Frame::Channel::A);
            frame[chip].Update(Register::Period::A, period);
            frame[chip].Update(Register::A_Volume, volume);
        }

        // Tone 2 -> Square B
        if (enable1)
        {
            uint16_t period = ConvertPeriod(SN76489[chip].Registers[2] << 1);
            uint8_t  volume = ConvertVolume(SN76489[chip].Registers[3]);

            EnableTone(mixer, Frame::Channel::B);
            frame[chip].Update(Register::Period::B, period);
            frame[chip].Update(Register::B_Volume, volume);
        }

        // Tone 3 -> Square C
        if (enable2)
        {
            uint16_t period = ConvertPeriod(SN76489[chip].Registers[4] << 1);
            uint8_t  volume = ConvertVolume(SN76489[chip].Registers[5]);

            EnableTone(mixer, Frame::Channel::C);
            frame[chip].Update(Register::Period::C, period);
            frame[chip].Update(Register::C_Volume, volume);
        }

        // White noise -> Noise A and/or C (the periodic noise is not played)
        if (enable3)
        {
            int NoiseFreq = SN76489[chip].NoiseFreq;
            if (NoiseFreq == 0x80)
                NoiseFreq = SN76489[chip].Registers[2 * 2];

            uint16_t period = ConvertPeriod(NoiseFreq);
            if (period > 0x1F) period = 0x1F;

            int volumeN = ConvertVolume(SN76489[chip].Registers[7]);
            int volumeA = frame[chip].Read(Register::A_Volume);
            int volumeC = frame[chip].Read(Register::C_Volume);

            frame[chip].Update(Register::Period::N, period);

            if (!enable0)
            {
                volumeA = int(0.5f * (volumeN * k_noiseVolumePower));
                frame[chip].Update(Register::A_Volume, uint8_t(volumeA));
            }
            if (!enable1)
            {
                volumeC = int(0.5f * (volumeN * k_noiseVolumePower));
                frame[chip].Update(Register::C_Volume, uint8_t(volumeC));
            }

            if (volumeA + volumeC <= volumeN * k_noiseVolumePower)
            {
                EnableNoise(mixer, Frame::Channel::A);
                EnableNoise(mixer, Frame::Channel::C);
            }
            else if (std::abs(volumeN - volumeA) < std::abs(volumeN - volumeC))
                EnableNoise(mixer, Frame::Channel::A);
            else
                EnableNoise(mixer, Frame::Channel::C);
        }

        {
            frame[chip].Update(Register::Mixer, mixer);
        }
    }
}

uint8_t SimSN76489::ConvertVolume(uint8_t volume) const
{
    return (0x0F - volume);
}
