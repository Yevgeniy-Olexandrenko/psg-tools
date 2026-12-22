#include "SimRP2A03.h"
#include "stream/Frame.h"
#include "stream/Stream.h"
#include <algorithm>
#include <cmath>

struct SimRP2A03::State
{
    struct Pulse
    {
        uint16_t period;
        uint8_t  volume;
        uint8_t  duty;
        bool     enable;
    }
    pulse[2];

    uint16_t triangle_period;
    bool     triangle_enable;  // plays
    bool     triangle_hold;    // silent, channel B holds its level
    bool     triangle_restart; // starts after a pause, the envelope restarts

    uint16_t noise_period;
    uint8_t  noise_volume;
    bool     noise_mode;
    bool     noise_enable;
    uint8_t  noise_channels;   // mask of the channels that play the noise
    bool     noise_shared;     // mixed into the pulses of these channels
    float    noise_gain;       // for the volumes of these channels

    // the triangle has channel B
    bool TriangleOn() const { return (triangle_enable || triangle_hold); }
};

namespace
{
    // the pulses go to the side channels, the triangle to the middle one
    const int c_pulseChannels[2] = { Frame::Channel::A, Frame::Channel::C };

    // The AC RMS of the triangle: at the output of the NES mixer, and of the PSG envelope.
    // The envelope has no volume, so the other channels are scaled to it by the ratio.
    const float c_nesTriangleRms = 0.0756f;
    const float c_ymTriangleRms  = 0.2712f;
    const float c_ayTriangleRms  = 0.3044f;

    // The frames that a stopped triangle holds its level. This is less than one envelope
    // step at the longest period (8 * 0xFFFF clocks, 0.26 s at 2 MHz), also at 50 Hz.
    const int c_triangleHoldFrames = 12;

    // A noise hit is the start of a noise sound. If a hit and a triangle note start
    // together and no channel is free, the hit takes channel B for this many frames
    // and the note waits.
    const int c_noiseHeadFrames = 2;

    // the length of the sequence of the short mode noise
    const int c_shortNoiseSteps = 93;

    // The rate of the analysis of a DMC sample (Hz, about), and the RMS below which it is
    // silent, in steps of the DMC counter.
    const double c_dmcAnalysisRate = 16000;
    const float  c_dmcMinRms = 1.f;

    // The 2nd AY8930 plays the two strongest tones of a DMC sample as pulses and the rest
    // as noise. The search of the tones (see FindDmcTones):
    // - MinPitch, MaxPitch: the range of the pitch, Hz.
    // - Harmonics: the number of harmonics that belong to a tone.
    // - Divisors: the fundamental is the peak / 1 to the peak / Divisors.
    // - HarmonicScore: the part of the best sum of harmonics that a fundamental needs.
    // - FundamentalPower: the part of the power of the peak that a fundamental needs.
    // The duty of a tone (see DmcDuty):
    // - WideDutyPitch: below it only 25% and 50%, MediumDutyPitch: below it from 12.5%.
    // - DutyBias: a duty other than 50% needs an error less than this part of that of 50%.
    // - DutyHysteresis: the last duty stays up to this ratio to the least error.
    const float  c_dmcMinPitch = 40, c_dmcMaxPitch = 4000;
    const int    c_dmcHarmonics = 8;
    const int    c_dmcDivisors = 4;
    const double c_dmcHarmonicScore = 0.8;
    const double c_dmcFundamentalPower = 0.1;
    const double c_dutyCycles[5] = { 0.03125, 0.0625, 0.125, 0.25, 0.5 };
    const double c_dmcWideDutyPitch = 150, c_dmcMediumDutyPitch = 400;
    const double c_dmcDutyBias = 0.75;
    const double c_dmcDutyHysteresis = 1.2;

    // The pitch from frame to frame (see TrackDmcTones):
    // - RefinePitch: a lower pitch is refined by autocorrelation, over LongWindow frames,
    //   within the ratio RefineRange.
    // - PitchHold: the last pitch stays if the new one differs by less than this part.
    // - PitchKeep: it also stays if its correlation is at least this part of the best one.
    const double c_dmcRefinePitch = 300;
    const int    c_dmcLongWindow = 4;
    const double c_dmcRefineRange = 1.2;
    const double c_dmcPitchHold = 0.03;
    const double c_dmcPitchKeep = 0.9;

    // a tone needs at least this share of the power
    const double c_dmcMinToneShare = 0.05;

    const double c_pi = 3.14159265358979;

    uint8_t ChannelMask(int chan)
    {
        return uint8_t(1 << chan);
    }

    void Fft(std::vector<double>& re, std::vector<double>& im)
    {
        // in place, radix 2; the size must be a power of 2
        size_t n = re.size();
        for (size_t i = 1, j = 0; i < n; ++i)
        {
            size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
        }
        for (size_t len = 2; len <= n; len <<= 1)
        {
            double angle = -2 * c_pi / len;
            for (size_t i = 0; i < n; i += len)
            {
                for (size_t k = 0; k < len / 2; ++k)
                {
                    double wr = std::cos(angle * k), wi = std::sin(angle * k);
                    size_t u = i + k, v = i + k + len / 2;
                    double vr = re[v] * wr - im[v] * wi, vi = re[v] * wi + im[v] * wr;
                    re[v] = re[u] - vr; im[v] = im[u] - vi;
                    re[u] += vr; im[u] += vi;
                }
            }
        }
    }
}

SimRP2A03::SimRP2A03()
    : ChipSim(Type::RP2A03)
    , m_triangleHold(0)
    , m_trianglePlayed(false)
    , m_triangleInterrupted(false)
    , m_noiseHead(0)
    , m_noiseChannels(0)
    , m_noiseAge(0)
    , m_noiseVolume(0)
    , m_noiseRestarted(false)
    , m_dmcDuty{ 4, 4 }
    , m_dmcPitch{ 0, 0 }
    , m_dmcRate(0)
    , m_dmcLoop(false)
    , m_dmcElapsed(0)
    , m_frameSamples(735)
{
    ConfigureOutput(OutputType::SingleChip, Chip::Model::YM2149);
}

void SimRP2A03::ConfigureClock(int srcClock, int dstClock)
{
    RP2A03Apu::Init(44100, srcClock);
    ChipSim::ConfigureClock(srcClock, dstClock);

    // PAL and Dendy run at 50 Hz
    m_frameSamples = (srcClock / 1000 == 1662 || srcClock / 1000 == 1773 ? 882 : 735);
}

void SimRP2A03::ConfigureOutput(OutputType outputType, Chip::Model model)
{
    // with two AY8930 the 1st one plays the APU as a single one does, the 2nd one the DMC
    m_dmcChip = (outputType == OutputType::AY8930DoubleChip);
    if (m_dmcChip) outputType = OutputType::AY8930Chip;
    m_outputType = outputType;

    bool expMode = (outputType == OutputType::AY8930Chip);
    bool ay8910 = (!expMode && model == Chip::Model::AY8910);
    ConfigureLevels(model, expMode);
    m_psgTriangleRms = (ay8910 ? c_ayTriangleRms : c_ymTriangleRms);
}

void SimRP2A03::Reset()
{
    RP2A03Apu::Reset();
    m_triangleHold = 0;
    m_trianglePlayed = false;
    m_triangleInterrupted = false;
    m_noiseHead = 0;
    m_noiseChannels = 0;
    m_noiseAge = 0;
    m_noiseVolume = 0;
    m_noiseRestarted = false;
    m_dmcDuty[0] = m_dmcDuty[1] = 4;
    m_dmcPitch[0] = m_dmcPitch[1] = 0;
    m_dmcWave.clear();
}

void SimRP2A03::Write(int chip, Register reg, uint8_t data)
{
    if (chip == 0)
    {
        bool dmcIdle = (m_dmc.bytesleft == 0);
        RP2A03Apu::Write(0x4000 | reg, data);
        if (reg == (NOISELCL & 0x1F)) m_noiseRestarted = true;

        if (reg == (STATUS & 0x1F))
        {
            if (m_dmcChip && dmcIdle && m_dmc.bytesleft) StartDmcSample();
            if (!(data & 0x10)) m_dmcWave.clear();
        }
    }
}

uint8_t SimRP2A03::Read(int chip, Register reg)
{
    // only the status register (0x4015) can be read
    return (chip == 0 ? RP2A03Apu::Read(0x4000 | reg) : 0xFF);
}

void SimRP2A03::WriteMemory(uint16_t addr, const uint8_t* data, uint32_t size)
{
    RP2A03Apu::WriteMemory(addr, data, size);
}

void SimRP2A03::Simulate(int samples)
{
    m_dmcElapsed += samples;
    while (samples--)
    {
        m_cpuCycles += m_cpuCyclesPerSample;
        RP2A03Apu::Process(m_cpuCycles >> 16);
        m_cpuCycles &= 0xFFFF;
    }
}

void SimRP2A03::Convert(Frame& frame)
{
    State state{};

    // The APU restarts a decay (from 15) and reloads the linear counter of the triangle
    // only at the next quarter frame, up to 4 ms after the write. The frame is converted
    // right after the writes, so take the new values now.
    const auto EnvelopeOut = [](const auto& envelope)
    {
        return uint8_t(envelope.start && !envelope.const_vol ? 0x0F : envelope.out);
    };

    // pulse channels
    const auto GetPulse = [&](const auto& pulse, State::Pulse& out)
    {
        out.period = pulse.timer_period;
        out.volume = EnvelopeOut(pulse.envelope);
        out.duty   = pulse.duty;
        out.enable = (pulse.len_counter && !pulse.sweep.silence && out.volume);
    };
    GetPulse(m_pulse1, state.pulse[0]);
    GetPulse(m_pulse2, state.pulse[1]);

    // triangle channel
    state.triangle_period = m_triangle.timer_period;
    uint8_t linCounter = (m_triangle.reload ? m_triangle.lin_reload : m_triangle.lin_counter);
    state.triangle_enable = (linCounter > 0 && m_triangle.len_counter > 0 && m_triangle.timer_period >= 2);

    // A stopped NES triangle holds its level. Hold the envelope too, because a cut at a
    // random level clicks. A note that starts during the hold continues from this level.
    bool holding = (m_triangleHold > 0);
    state.triangle_hold = (!state.triangle_enable && holding);
    state.triangle_restart = (state.triangle_enable && !holding);
    if (state.triangle_enable) m_triangleHold = c_triangleHoldFrames;
    else if (holding) --m_triangleHold;

    // noise channel
    state.noise_period = m_noise.timer_period;
    state.noise_volume = EnvelopeOut(m_noise.envelope);
    state.noise_mode   = m_noise.mode;
    state.noise_enable = (m_noise.len_counter && state.noise_volume);
    PlaceNoise(state);
    m_noiseRestarted = false;

    switch (m_outputType)
    {
    case OutputType::SingleChip: ConvertToSingleChip(state, frame); break;
    case OutputType::DoubleChip: ConvertToDoubleChip(state, frame); break;
    case OutputType::AY8930Chip: ConvertToAY8930Chip(state, frame); break;
    }
    if (m_dmcChip) ConvertDmcChip(frame[1]);
}

void SimRP2A03::ConvertToSingleChip(const State& state, Frame& frame)
{
    uint8_t mixer = 0x3F;
    uint8_t volumes[3]{};

    // Pulses -> Squares A and C
    for (int i = 0; i < 2; ++i)
    {
        const auto& pulse = state.pulse[i];
        if (pulse.enable)
        {
            // the NES timer counts period + 1 clocks
            int chan = c_pulseChannels[i];
            EnableTone(mixer, chan);
            frame[0].Update(Register::t_period[chan], ConvertPeriod(pulse.period + 1));
            volumes[chan] = PulseVolume(state, i);
        }
    }

    // Triangle -> Envelope B
    if (state.TriangleOn())
    {
        ConvertTriangle<Register::E_Shape, Register::Period::E>(state, frame, mixer, volumes);
    }

    // Noise -> the channels from PlaceNoise
    if (state.noise_channels)
    {
        frame[0].Update(Register::Period::N, NoisePeriod(state.noise_period));
        MixNoise(state, mixer, volumes);
    }

    // Mixer and volumes
    {
        frame[0].Update(Register::Mixer, mixer);
        UpdateVolumes(frame[0], volumes);
    }
}

void SimRP2A03::ConvertToDoubleChip(const State& state, Frame& frame)
{
    uint8_t mixer0 = 0x3F;
    uint8_t mixer1 = 0x3F;
    uint8_t volumes0[3]{};
    uint8_t volumes1[3]{};

    // Pulses -> Chip 0 Squares A and C + Chip 1 Squares A and C
    for (int i = 0; i < 2; ++i)
    {
        const auto& pulse = state.pulse[i];
        if (pulse.enable)
        {
            // The square an octave up adds the even harmonics of the duty: exact for 25%
            // and 75%, at any phase of the two squares.
            const auto& gains = k_dutyGains[pulse.duty];
            int   chan  = c_pulseChannels[i];
            float level = PulseLevel(state, i);

            EnableTone(mixer0, chan);
            frame[0].Update(Register::t_period[chan], ConvertPeriod(pulse.period + 1));
            volumes0[chan] = LevelToVolume(gains[0] * level);

            if (gains[1] > 0)
            {
                // the octave converts from the source period, not from the rounded one
                EnableTone(mixer1, chan);
                frame[1].Update(Register::t_period[chan], ConvertPeriod(pulse.period + 1, 2));
                volumes1[chan] = LevelToVolume(gains[1] * level);
            }
        }
    }

    // Triangle -> Chip 0 Envelope in Channel B
    if (state.TriangleOn())
    {
        ConvertTriangle<Register::E_Shape, Register::Period::E>(state, frame, mixer0, volumes0);
    }

    // Short noise -> Chip 1 Square in Channel B
    if (ShortNoiseAsTone(state))
    {
        EnableTone(mixer1, Frame::Channel::B);
        frame[1].Update(Register::Period::B, PeriodicNoisePeriod(c_shortNoiseSteps, state.noise_period));
        volumes1[Frame::Channel::B] = NoiseVolume(state);
    }

    // Noise -> Chip 1 Noise in Channel B
    else if (state.noise_enable)
    {
        EnableNoise(mixer1, Frame::Channel::B);
        frame[1].Update(Register::Period::N, NoisePeriod(state.noise_period));
        volumes1[Frame::Channel::B] = NoiseVolume(state);
    }

    // Mixers and volumes
    {
        frame[0].Update(Register::Mixer, mixer0);
        frame[1].Update(Register::Mixer, mixer1);
        UpdateVolumes(frame[0], volumes0);
        UpdateVolumes(frame[1], volumes1);
    }
}

void SimRP2A03::ConvertToAY8930Chip(const State& state, Frame& frame)
{
    uint8_t mixer = 0x3F;
    uint8_t volumes[3]{};

    // go to expanded mode
    if (!frame[0].IsExpMode()) frame[0].SetExpMode();

    // Pulses -> Squares A and C
    for (int i = 0; i < 2; ++i)
    {
        const auto& pulse = state.pulse[i];
        if (pulse.enable)
        {
            // the unit of the tone period is 8 clocks in the expanded mode, not 16
            int chan = c_pulseChannels[i];
            EnableTone(mixer, chan);
            frame[0].Update(Register::t_period[chan], ConvertPeriod((pulse.period + 1) << 1));
            frame[0].Update(Register::t_duty[chan], uint8_t(k_ay8930DutyOffset + pulse.duty));
            volumes[chan] = PulseVolume(state, i);
        }
    }

    // Triangle -> Envelope B
    if (state.TriangleOn())
    {
        ConvertTriangle<Register::EB_Shape, Register::Period::EB>(state, frame, mixer, volumes);
    }

    // Noise -> the channels from PlaceNoise
    if (state.noise_channels)
    {
        UpdateAY8930Noise(frame[0], state.noise_period, ShortNoiseAsTone(state) ? c_shortNoiseSteps : 0);
        MixNoise(state, mixer, volumes);
    }

    // Mixer and volumes
    {
        frame[0].Update(Register::Mixer, mixer);
        UpdateVolumes(frame[0], volumes);
    }
}

template<Register::Value shape_reg, Register::Period period_reg>
void SimRP2A03::ConvertTriangle(const State& state, Frame& frame, uint8_t& mixer, uint8_t* volumes)
{
    // The divider for the same pitch is 16. With 8 the envelope is an octave lower: it
    // sounds right, because its logarithmic steps give a strong 2nd harmonic. The longest
    // period holds the level.
    uint16_t period = (state.triangle_enable ? ConvertPeriod(state.triangle_period + 1, 8) : 0xFFFF);

    if (m_outputType == OutputType::AY8930Chip)
    {
        // The AY8930 is silent with the tone and the noise off. An ultrasonic tone with
        // the widest duty lets the envelope through.
        EnableTone(mixer, Frame::Channel::B);
        frame[0].Update(Register::Period::B, uint16_t(0));
        frame[0].Update(Register::B_Duty, 0x08);
    }

    // A write of the shape restarts the envelope, so write it only after a pause. This
    // triangle starts from 0, without a click.
    if (state.triangle_restart)
        frame[0].Update(shape_reg, 0x0E);

    frame[0].Update(period_reg, period);
    volumes[Frame::Channel::B] = frame[0].emask();
}

////////////////////////////////////////////////////////////////////////////////

void SimRP2A03::PlaceNoise(State& state)
{
    // A noise hit: the noise starts, gets louder or restarts its decay. A repeated write
    // of the same constant volume is not a hit.
    uint8_t volume = (state.noise_enable ? state.noise_volume : 0);
    bool restarted = (m_noiseRestarted && volume && !m_noise.envelope.const_vol);
    m_noiseAge = (volume > m_noiseVolume || restarted ? 0 : m_noiseAge + 1);
    m_noiseVolume = volume;

    // Two PSGs have a channel for the noise. One AY or YM does not play a short noise with
    // an audible pitch: it has no free tone for it.
    bool place = (state.noise_enable && m_outputType != OutputType::DoubleChip &&
        !(m_outputType == OutputType::SingleChip && ShortNoiseAsTone(state)));

    // a triangle note and a noise hit start together, see c_noiseHeadFrames
    bool pulsesOn = (state.pulse[0].enable && state.pulse[1].enable);
    bool noteStarts = (state.triangle_enable && !m_trianglePlayed);
    m_trianglePlayed = state.triangle_enable;
    if (!place || !state.triangle_enable) m_noiseHead = 0;
    else if (pulsesOn && noteStarts && m_noiseAge == 0) m_noiseHead = c_noiseHeadFrames;

    state.noise_channels = 0;
    if (place && !state.triangle_enable)
    {
        // The triangle is silent, channel B is free. Stop to hold its level: the next
        // note restarts the envelope.
        state.noise_channels = ChannelMask(Frame::Channel::B);
        state.triangle_hold = false;
        m_triangleHold = 0;
    }
    else if (place && m_noiseHead > 0)
    {
        --m_noiseHead;
        state.noise_channels = ChannelMask(Frame::Channel::B);
    }
    else if (place && !pulsesOn)
    {
        // the channel of a silent pulse; if both are silent, keep the last one
        uint8_t maskC = ChannelMask(c_pulseChannels[1]);
        bool useC = (state.pulse[0].enable || (!state.pulse[1].enable && m_noiseChannels == maskC));
        state.noise_channels = (useC ? maskC : ChannelMask(c_pulseChannels[0]));
    }
    else if (place)
    {
        // no free channel: mix the noise into the pulses
        state.noise_channels = SharedNoiseChannels(state, state.noise_gain);
        state.noise_shared = true;
    }
    m_noiseChannels = state.noise_channels;

    // After a hit in channel B restart the envelope from 0: it ran on during the hit, and
    // its level now would click. For the same reason do not hold a stopped triangle.
    bool interrupted = (state.triangle_enable && state.noise_channels == ChannelMask(Frame::Channel::B));
    if (m_triangleInterrupted && !interrupted)
    {
        if (state.triangle_enable) state.triangle_restart = true;
        state.triangle_hold = false;
        m_triangleHold = 0;
    }
    m_triangleInterrupted = interrupted;
}

uint8_t SimRP2A03::SharedNoiseChannels(const State& state, float& gain) const
{
    // only the AY8930 plays the duties, the others play 50%
    float levels[2], duties[2];
    for (int i = 0; i < 2; ++i)
    {
        levels[i] = VolumeToLevel(PulseVolume(state, i));
        duties[i] = (m_outputType == OutputType::AY8930Chip ? k_dutyRatios[state.pulse[i].duty] : 0.5f);
    }

    float target = NoiseLevel(state);
    bool orMixing = (m_outputType == OutputType::AY8930Chip);
    return ShareNoise(levels, duties, target, m_noiseAge, m_noiseChannels, orMixing, gain);
}

void SimRP2A03::MixNoise(const State& state, uint8_t& mixer, uint8_t* volumes) const
{
    for (int chan = 0; chan < 3; ++chan)
    {
        if (state.noise_channels & ChannelMask(chan))
        {
            // the AY8930 mixes with OR: the tone for the envelope would hide the noise
            if (chan == Frame::Channel::B && state.TriangleOn() && m_outputType == OutputType::AY8930Chip)
                mixer |= ChannelMask(chan);

            EnableNoise(mixer, chan);
            if (!state.noise_shared) volumes[chan] = NoiseVolume(state);
            else if (state.noise_gain > 1) volumes[chan] = LevelToVolume(state.noise_gain * VolumeToLevel(volumes[chan]));
        }
    }
}

bool SimRP2A03::ShortNoiseAsTone(const State& state) const
{
    // The short noise is a buzz with the pitch CPU clock / (93 * period). A pitch too low
    // for the 12-bit tone period is a rattle: it plays as noise.
    return (state.noise_enable && state.noise_mode &&
        PeriodicNoisePeriod(c_shortNoiseSteps, state.noise_period) <= 0x0FFF);
}

////////////////////////////////////////////////////////////////////////////////

struct SimRP2A03::DmcTone
{
    double hz;                    // 0 for none
    double share;                 // of the power of the window
    double bands[c_dmcHarmonics]; // the shares of its harmonics in its power
};

void SimRP2A03::StartDmcSample()
{
    // decode the whole sample: each bit moves the counter by 2 up or down
    m_dmcWave.clear();
    int counter = m_dmc.counter;
    uint16_t addr = m_dmc.address;
    for (int n = 0; n < m_dmc.length; ++n)
    {
        uint8_t bits = m_memory[addr & 0x7FFF];
        addr = (addr == 0xFFFF ? 0x8000 : addr + 1);
        for (int bit = 0; bit < 8; ++bit, bits >>= 1)
        {
            if ((bits & 1) && counter < 126) counter += 2;
            else if (!(bits & 1) && counter > 1) counter -= 2;
            m_dmcWave.push_back(uint8_t(counter));
        }
    }
    m_dmcRate = double(m_cpuClock) / m_dmc.rate_actual;
    m_dmcLoop = m_dmc.loop;
    m_dmcElapsed = 0;
    m_dmcPitch[0] = m_dmcPitch[1] = 0;
}

bool SimRP2A03::DmcWindow(std::vector<float>& x, double& rate, float& rms, float& levelScale, int frames)
{
    // the samples from the current time, averaged down to about the analysis rate
    if (m_dmcWave.empty()) return false;

    size_t size = m_dmcWave.size();
    double bitsPerSample = (m_dmcRate / 44100);
    size_t start = size_t(m_dmcElapsed * bitsPerSample);
    if (!m_dmcLoop && start >= size)
    {
        m_dmcWave.clear();
        return false;
    }

    int step = std::max(1, int(m_dmcRate / c_dmcAnalysisRate + 0.5));
    size_t frameLength = size_t(m_frameSamples * bitsPerSample / step);
    x.clear();
    for (size_t i = start; x.size() < frames * frameLength; i += step)
    {
        if (!m_dmcLoop && i + step > size) break;
        float sum = 0;
        for (int k = 0; k < step; ++k) sum += m_dmcWave[(i + k) % size];
        x.push_back(sum / step);
    }
    if (x.size() < 8) return false;
    rate = (m_dmcRate / step);

    // the RMS of the current frame, without the mean of the window
    float mean = 0, power = 0;
    for (float v : x) mean += v;
    mean /= x.size();
    for (float& v : x) v -= mean;
    size_t heard = std::min(x.size(), frameLength);
    for (size_t i = 0; i < heard; ++i) power += x[i] * x[i];
    rms = std::sqrt(power / heard);

    // From steps of the counter to a PSG level: the slope of the NES mixer at the mean of
    // the counter, relative to the triangle. A PSG square or noise of the level L has the
    // RMS L / 2, so the factor is 2.
    float slope = 159.79f / 22638 / ((1 + 100 * mean / 22638) * (1 + 100 * mean / 22638));
    levelScale = (2 * slope * m_psgTriangleRms / c_nesTriangleRms);
    return (rms >= c_dmcMinRms);
}

void SimRP2A03::FindDmcTones(const std::vector<float>& x, double rate, DmcTone* tones, double& noiseShare, double& shiftRate) const
{
    // the spectrum with a Hann window, zero padded 4 times for finer bins
    size_t n = 1;
    while (n < 4 * x.size()) n <<= 1;
    std::vector<double> re(n, 0), im(n, 0);
    for (size_t i = 0; i < x.size(); ++i)
    {
        re[i] = x[i] * (0.5 - 0.5 * std::cos(2 * c_pi * i / (x.size() - 1)));
    }
    Fft(re, im);

    std::vector<double> power(n / 2);
    double total = 0;
    for (size_t k = 1; k < n / 2; ++k)
    {
        power[k] = re[k] * re[k] + im[k] * im[k];
        total += power[k];
    }
    if (total <= 0) total = 1;

    // the power around a frequency, in the main lobe of the window; take: remove it
    const long lobe = long(2 * n / x.size());
    const auto Band = [&](double hz, bool take)
    {
        long center = std::lround(hz * n / rate);
        double sum = 0;
        for (long k = std::max(1L, center - lobe); k <= std::min(long(n / 2) - 1, center + lobe); ++k)
        {
            sum += power[k];
            if (take) power[k] = 0;
        }
        return sum;
    };
    const auto Harmonics = [&](double hz, bool take, double* bands)
    {
        double sum = 0;
        for (int h = 1; h <= c_dmcHarmonics; ++h)
        {
            double band = (h * hz < rate / 2 ? Band(h * hz, take) : 0);
            if (bands) bands[h - 1] = band;
            sum += band;
        }
        return sum;
    };

    // Find a tone at the strongest peak, remove it with its harmonics, find the next one.
    // The peak can be a harmonic, so try the fractions of its frequency. The fundamental is
    // the lowest one with power of its own and with a sum of harmonics near to the best sum.
    size_t minBin = std::max(size_t(lobe + 1), size_t(c_dmcMinPitch * n / rate) + 1);
    size_t maxBin = std::min(n / 2 - size_t(lobe) - 1, size_t(c_dmcMaxPitch * n / rate));
    for (int t = 0; t < 2; ++t)
    {
        DmcTone& tone = tones[t];
        tone.hz = tone.share = 0;
        std::fill(tone.bands, tone.bands + c_dmcHarmonics, 0.0);

        size_t best = 0;
        for (size_t k = minBin; k <= maxBin; ++k)
        {
            if (power[k] > power[k - 1] && power[k] >= power[k + 1] && (!best || power[k] > power[best])) best = k;
        }
        if (!best) continue;

        // the frequency between the bins, from a parabola through the log powers
        double a = std::log(power[best - 1] + 1e-12), b = std::log(power[best] + 1e-12), c = std::log(power[best + 1] + 1e-12);
        double d = (a - 2 * b + c != 0 ? 0.5 * (a - c) / (a - 2 * b + c) : 0);
        double peakHz = (best + d) * rate / n;
        double peakPower = Band(peakHz, false);

        double scores[c_dmcDivisors + 1]{}, top = 0;
        for (int div = 1; div <= c_dmcDivisors && peakHz / div >= c_dmcMinPitch; ++div)
        {
            scores[div] = Harmonics(peakHz / div, false, nullptr);
            top = std::max(top, scores[div]);
        }
        tone.hz = peakHz;
        for (int div = c_dmcDivisors; div >= 1; --div)
        {
            if (scores[div] >= c_dmcHarmonicScore * top && Band(peakHz / div, false) >= c_dmcFundamentalPower * peakPower)
            {
                tone.hz = peakHz / div;
                break;
            }
        }

        double sum = Harmonics(tone.hz, true, tone.bands);
        tone.share = sum / total;
        for (int h = 0; h < c_dmcHarmonics && sum > 0; ++h) tone.bands[h] /= sum;
    }
    for (int t = 0; t < 2; ++t)
    {
        if (tones[t].share < c_dmcMinToneShare) tones[t].hz = 0;
    }

    // The rest is noise. The centroid of the spectrum gives the shift rate: it is at R / 4
    // for a white noise with the rate R, if R is in the analysis band.
    double rest = 0, moment = 0;
    for (size_t k = 1; k < n / 2; ++k)
    {
        rest += power[k];
        moment += power[k] * k * rate / n;
    }
    noiseShare = rest / total;
    shiftRate = (rest > 0 ? 4 * moment / rest : 0);
}

void SimRP2A03::TrackDmcTones(DmcTone* tones)
{
    // A tone stays in the channel that had the nearest pitch in the last frame. Without
    // a last pitch the lower tone goes to A.
    const auto Distance = [](double hz, double last)
    {
        return (hz && last ? std::abs(std::log(hz / last)) : hz || last ? 1.0 : 0.0);
    };
    double keep = Distance(tones[0].hz, m_dmcPitch[0]) + Distance(tones[1].hz, m_dmcPitch[1]);
    double swap = Distance(tones[1].hz, m_dmcPitch[0]) + Distance(tones[0].hz, m_dmcPitch[1]);
    bool lowerFirst = (!m_dmcPitch[0] && !m_dmcPitch[1] && tones[1].hz && tones[1].hz < tones[0].hz);
    if (swap < keep || lowerFirst) std::swap(tones[0], tones[1]);

    // The window has only one or two periods of a low pitch. So refine it with the
    // autocorrelation over a longer window, interpolated between the lags.
    std::vector<float> y;
    double rate;
    float rms, levelScale;
    bool longWindow = DmcWindow(y, rate, rms, levelScale, c_dmcLongWindow);
    const auto Correlation = [&](int lag)
    {
        double xy = 0, xx = 0, yy = 0;
        for (size_t i = 0; i + lag < y.size(); ++i)
        {
            xy += y[i] * y[i + lag];
            xx += y[i] * y[i];
            yy += y[i + lag] * y[i + lag];
        }
        return xy / std::sqrt(xx * yy + 1e-9);
    };

    for (int t = 0; t < 2; ++t)
    {
        double& hz = tones[t].hz;
        double last = m_dmcPitch[t];
        if (hz && hz < c_dmcRefinePitch && longWindow)
        {
            int lo = std::max(2, int(rate / (hz * c_dmcRefineRange)));
            int hi = std::min(int(y.size() / 2), int(rate * c_dmcRefineRange / hz) + 1);
            int lag = 0;
            double best = 0;
            for (int l = lo; l <= hi; ++l)
            {
                double r = Correlation(l);
                if (r > best) { best = r; lag = l; }
            }
            if (lag > lo && lag < hi)
            {
                double a = Correlation(lag - 1), c = Correlation(lag + 1);
                double d = (a - 2 * best + c != 0 ? 0.5 * (a - c) / (a - 2 * best + c) : 0);
                hz = rate / (lag + d);
            }

            // keep the last pitch if it fits nearly as well
            int lastLag = (last ? int(rate / last + 0.5) : 0);
            if (lastLag > 1 && lastLag < int(y.size() / 2) && Correlation(lastLag) >= c_dmcPitchKeep * best) hz = last;
        }

        if (hz && last)
        {
            double ratio = hz / last;
            if (std::abs(ratio - 1) < c_dmcPitchHold || std::abs(ratio - 2) < 2 * c_dmcPitchHold ||
                std::abs(ratio - 0.5) < 0.5 * c_dmcPitchHold) hz = last;
        }
        m_dmcPitch[t] = hz;
    }
}

int SimRP2A03::DmcDuty(const DmcTone& tone, double rate, int index)
{
    // Compare the harmonics of the tone with those of a pulse with the duty d,
    // sin(pi h d)^2 / h^2, as amplitudes. Narrow pulses buzz at a low pitch, so a low tone
    // uses only the wide ones. The limits are at c_dmcWideDutyPitch.
    int minDuty = (tone.hz < c_dmcWideDutyPitch ? 3 : tone.hz < c_dmcMediumDutyPitch ? 2 : 0);
    double errors[5]{};
    for (int i = minDuty; i <= 4; ++i)
    {
        double model[c_dmcHarmonics], modelSum = 0;
        for (int h = 1; h <= c_dmcHarmonics; ++h)
        {
            double s = std::sin(c_pi * h * c_dutyCycles[i]);
            model[h - 1] = (h * tone.hz < rate / 2 ? s * s / (h * h) : 0);
            modelSum += model[h - 1];
        }
        for (int h = 0; h < c_dmcHarmonics; ++h)
        {
            double diff = std::sqrt(tone.bands[h]) - std::sqrt(model[h] / modelSum);
            errors[i] += diff * diff;
        }
    }

    int duty = 4;
    for (int i = minDuty; i < 4; ++i)
    {
        if (errors[i] < c_dmcDutyBias * errors[4] && errors[i] < errors[duty]) duty = i;
    }
    int last = m_dmcDuty[index];
    if (last >= minDuty && errors[last] <= c_dmcDutyHysteresis * errors[duty]) duty = last;
    return (m_dmcDuty[index] = duty);
}

void SimRP2A03::ConvertDmcChip(Frame::Registers& regs)
{
    uint8_t mixer = 0x3F;
    uint8_t volumes[3]{};
    if (!regs.IsExpMode()) regs.SetExpMode();

    std::vector<float> x;
    double rate;
    float rms, levelScale;
    if (DmcWindow(x, rate, rms, levelScale, 2))
    {
        DmcTone tones[2];
        double noiseShare, shiftRate;
        FindDmcTones(x, rate, tones, noiseShare, shiftRate);
        TrackDmcTones(tones);

        // Tones -> Pulses A and C. The unit of the tone period is 8 clocks. A pulse with the
        // level L and the duty d has the RMS L * sqrt(d * (1 - d)).
        const int chans[2] = { Frame::Channel::A, Frame::Channel::C };
        for (int t = 0; t < 2; ++t)
        {
            int duty = DmcDuty(tones[t], rate, t);
            double d = c_dutyCycles[duty];
            float level = float(rms * std::sqrt(tones[t].share) * levelScale / 2 / std::sqrt(d * (1 - d)));
            uint8_t volume = LevelToVolume(level);
            if (!tones[t].hz || !volume) continue;

            EnableTone(mixer, chans[t]);
            regs.Update(Register::t_period[chans[t]], uint16_t(std::clamp(m_dstClock / (8.0 * tones[t].hz) + 0.5, 1.0, 65535.0)));
            regs.Update(Register::t_duty[chans[t]], uint8_t(duty));
            volumes[chans[t]] = volume;
        }

        // Rest -> Noise B, as in UpdateAY8930Noise: a period (8 clocks) is half the shift
        uint8_t volume = LevelToVolume(float(rms * std::sqrt(noiseShare)) * levelScale);
        if (shiftRate > 0 && volume)
        {
            EnableNoise(mixer, Frame::Channel::B);
            regs.Update(Register::N_AndMask, k_ay8930NoiseAndMask);
            regs.Update(Register::N_OrMask, 0x00);
            regs.Update(Register::Period::N, uint16_t(std::clamp(m_dstClock / (16.0 * shiftRate) + 0.5, 1.0, 255.0)));
            volumes[Frame::Channel::B] = volume;
        }
    }

    regs.Update(Register::Mixer, mixer);
    UpdateVolumes(regs, volumes);
}

////////////////////////////////////////////////////////////////////////////////

float SimRP2A03::PulseLevel(const State& state, int index) const
{
    // The level of a pulse at the output of the NES mixer, relative to the triangle. The
    // mixer compresses the sum of the two pulses; each one gets its part of the result.
    const auto Volume = [&](int i) { return (state.pulse[i].enable ? state.pulse[i].volume : 0); };
    int volume = Volume(index), sum = Volume(0) + Volume(1);
    float level = (volume ? 95.88f / (8128.f / sum + 100.f) * volume / sum : 0.f);
    return (level * m_psgTriangleRms / c_nesTriangleRms);
}

uint8_t SimRP2A03::PulseVolume(const State& state, int index) const
{
    // one PSG plays all duties as 50%, with the same power
    float level = PulseLevel(state, index);
    if (m_outputType == OutputType::SingleChip) level *= k_squareGains[state.pulse[index].duty];
    return LevelToVolume(level);
}

float SimRP2A03::NoiseLevel(const State& state) const
{
    // the level of the noise at the output of the NES mixer, relative to the triangle
    uint8_t volume = (state.noise_enable ? state.noise_volume : 0);
    float level = (volume ? 159.79f / (12241.f / volume + 100.f) : 0.f);
    level *= (m_psgTriangleRms / c_nesTriangleRms);
    return (ShortNoiseAsTone(state) ? level * PeriodicNoiseGain(c_shortNoiseSteps, state.noise_period) : level);
}

uint8_t SimRP2A03::NoiseVolume(const State& state) const
{
    return LevelToVolume(NoiseLevel(state));
}
