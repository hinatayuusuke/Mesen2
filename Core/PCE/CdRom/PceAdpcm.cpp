#include "pch.h"
#include "PCE/CdRom/PceAdpcm.h"
#include "PCE/CdRom/PceScsiBus.h"
#include "PCE/CdRom/PceCdRom.h"
#include "PCE/PceConsole.h"
#include "PCE/PceTypes.h"
#include "PCE/PceConstants.h"
#include "Shared/Emulator.h"
#include "Shared/EmuSettings.h"
#include "Shared/MessageManager.h"
#include "Utilities/HexUtilities.h"
#include "Utilities/Serializer.h"

using namespace ScsiSignal;

PceAdpcm::PceAdpcm(PceConsole* console, Emulator* emu, PceCdRom* cdrom, PceScsiBus* scsi)
{
	_state = {};
	_console = console;
	_cdrom = cdrom;
	_scsi = scsi;
	_emu = emu;

	_ram = new uint8_t[0x10000];
	console->InitializeRam(_ram, 0x10000);
	emu->RegisterMemory(MemoryType::PceAdpcmRam, _ram, 0x10000);
}

PceAdpcm::~PceAdpcm()
{
	delete[] _ram;
}

#ifdef LIBRETRO
void PceAdpcm::ClearVoice()
{
	_blockEndClock = _blockLength = _resumeSample = 0;
	_repeating = false;
	_voice.clear();
	_primeVoice = true;
	_samplesToPlay.clear();
	_resampler = HermiteResampler();
}

void PceAdpcm::ReleaseClip()
{
	if(_privateClip) ClearVoice();
	_privateClip = false;
}

// A verified companion routine plays percussion from resident ADPCM RAM.
// Decode into the output queue only. Never change DMA, length or IRQ state.
void PceAdpcm::PlayClip(uint16_t address, uint16_t length, uint8_t rate)
{
	ClearVoice();
	_privateClip = true;
	_clipRate = rate;
	int16_t output = 2048;
	uint8_t magnitude = 0;
	for(unsigned i = 0; i < length; i++) {
		uint8_t data = _ram[uint16_t(address + i)];
		_voice.push_back(Decode(data >> 4, output, magnitude));
		_voice.push_back(Decode(data & 15, output, magnitude));
	}
}

void PceAdpcm::StartVoice()
{
	if(_privateClip) return;
	// Some games restart the same ADPCM block from the end IRQ. Keep
	// its unplayed tail, but let a new line or a RAM upload supersede it.
	// After a state load only the remaining part of the block is known.
	bool repeat = !_voice.empty() && _blockEndClock &&
		_console->GetMasterClock() - _blockEndClock < PceConstants::ClockPerScanline * PceConstants::ScanlineCount &&
		_state.PlaybackRate == _blockRate && !_state.Nibble &&
		_state.AdpcmLength && _state.AdpcmLength <= 0x10000 &&
		(!_blockLength || _blockLength == _state.AdpcmLength) &&
		uint16_t(_state.ReadAddress + _state.AdpcmLength) == _blockEnd;
	if(!repeat && (_console->CdSpeed() > 100 || !_voice.empty())) ClearVoice();
	_repeating = repeat;
	_blockEndClock = 0;
	_blockLength = _state.AdpcmLength;
}
#endif

void PceAdpcm::Reset()
{
	_state.PlayRequest = false;
	_state.WriteClockCounter = 0;
	_state.ReadClockCounter = 0;
	_state.ReadAddress = 0;
	_state.WriteAddress = 0;
	_state.AddressPort = 0;
	SetEndReached(false);
	SetHalfReached(false);
	_state.AdpcmLength = 0;
	_state.Nibble = false;
	_currentOutput = 2048;
	_magnitude = 0;
}

void PceAdpcm::SetHalfReached(bool value)
{
	if(_state.HalfReached != value) {
		_state.HalfReached = value;

		if(value) {
			_cdrom->SetIrqSource(PceCdRomIrqSource::Adpcm);
		} else {
			_cdrom->ClearIrqSource(PceCdRomIrqSource::Adpcm);
		}
	}
}

void PceAdpcm::SetEndReached(bool value)
{
	if(_state.EndReached != value) {
		_state.EndReached = value;

		if(value) {
			_cdrom->SetIrqSource(PceCdRomIrqSource::Stop);
		} else {
			_cdrom->ClearIrqSource(PceCdRomIrqSource::Stop);
		}
	}
}

bool PceAdpcm::IsLengthLatchEnabled()
{
	return (_state.Control & 0x10) != 0;
}

void PceAdpcm::ProcessFlags()
{
	if(IsLengthLatchEnabled()) {
		_state.AdpcmLength = _state.AddressPort;
		SetEndReached(false);
	}

	if(_state.Control & 0x80) {
		Reset();
	}

	if(_state.Control & 0x20) {
		_needExec = true;
	}
}

void PceAdpcm::SetControl(uint8_t value)
{
#ifdef LIBRETRO
	if(!_driverWrite && (value & 0xA0)) ReleaseClip();
	bool stopped = (_state.Control & 0x20) && !(value & 0x20) && _state.Playing;
	if(!_privateClip && ((value & 0x80) || (stopped && !_blockEndClock))) {
		ClearVoice();
	}
#endif
	if((value & 0x02) && !(_state.Control & 0x02)) {
		_state.WriteAddress = _state.AddressPort - ((value & 0x01) ? 0 : 1);
		LogDebug("[ADPCM] Update write addr");
	}

	if((value & 0x08) && !(_state.Control & 0x08)) {
		_state.ReadAddress = _state.AddressPort - ((value & 0x04) ? 0 : 1);
		LogDebug("[ADPCM] Update read addr");
	}

	if(!_state.Playing && (value & 0x20)) {
		_state.PlayRequest = true;
	}

	_state.Control = value;
	ProcessFlags();
}

void PceAdpcm::ProcessReadOperation()
{
	_state.ReadClockCounter--;
	if(_state.ReadClockCounter == 0) {
		_state.ReadBuffer = _ram[_state.ReadAddress];
		_emu->ProcessMemoryAccess<CpuType::Pce, MemoryType::PceAdpcmRam, MemoryOperationType::Read>(_state.ReadAddress, _state.ReadBuffer);
		_state.ReadAddress++;

		if(!IsLengthLatchEnabled()) {
			if(_state.AdpcmLength > 0) {
				_state.AdpcmLength--;
				SetHalfReached(_state.AdpcmLength < 0x8000);
			} else {
				SetEndReached(true);
				SetHalfReached(false);
			}
		}
	}
}

void PceAdpcm::ProcessWriteOperation()
{
	_state.WriteClockCounter--;
	if(_state.WriteClockCounter == 0) {
		_emu->ProcessMemoryAccess<CpuType::Pce, MemoryType::PceAdpcmRam, MemoryOperationType::Write>(_state.WriteAddress, _state.WriteBuffer);
#ifdef LIBRETRO
		_blockEndClock = 0;
		_repeating = false;
		_resumeSample = 0;
#endif
		_ram[_state.WriteAddress] = _state.WriteBuffer;
		_state.WriteAddress++;

		if(_state.AdpcmLength == 0) {
			SetEndReached(true);
		}
		SetHalfReached(_state.AdpcmLength < 0x8000);

		if(!IsLengthLatchEnabled()) {
			_state.AdpcmLength = (_state.AdpcmLength + 1) & 0x1FFFF;
		}
	}
}

void PceAdpcm::ProcessDmaRequest()
{
	if(_dmaWriteCounter) {
		if(--_dmaWriteCounter == 0) {
			if(!_state.WriteClockCounter) {
				_state.WriteClockCounter = GetClocksToNextSlot(false);
				_state.WriteBuffer = _scsi->GetDataPort();
				_scsi->SetAckWithAutoClear();

				if(!_scsi->IsDataBlockReady()) {
					//Reset bit 0 only
					//Resetting bit 1 breaks Record of Lodoss War (freezes when start is pressed)
					//Not resetting bit 0 breaks Seiya Monogatari - Anearth (freezes on logo)
					_state.DmaControl &= ~0x01;
				}
			} else {
				_dmaWriteCounter++;
			}
		}
	} else if(!_scsi->CheckSignal(Ack) && !_scsi->CheckSignal(Cd) && _scsi->CheckSignal(Io) && _scsi->CheckSignal(Req)) {
		//Some delay is required here according to "verificator" test rom ("cdd dma timings" test)
		//Values between 18 to 22 pass the test (higher or lower fails)
		_dmaWriteCounter = 20;
	}
}

uint8_t PceAdpcm::GetClocksToNextSlot(bool forRead)
{
	//TODOPCE - what's the actual delay for this? 27 master clocks per slot breaks test roms, so that's too slow.
	//Reads apparently require a minimum delay of 30 cpu cycles (90 master clocks), but this is unstable and 32 cpu cycles (96 master clocks) is safe
	//Writes apparently are 22 cpu cycles min (66), but 24 cpu cycles is safe (72 master clocks)
	//This might imply each slot takes ~24 master clocks, but using 18 master clock per slot to be safe for now
	uint64_t slotIndex = _console->GetMasterClock() / 18;
	uint8_t slotType = slotIndex & 0x03;
	uint8_t gap;
	switch(slotType) {
		default:
		case 0: gap = forRead ? 3 : 1; break; //Refresh slot (ADPCM uses DRAM - needs periodic refresh)
		case 1: gap = forRead ? 2 : 1; break; //Write slot
		case 2: gap = forRead ? 1 : 3; break; //Write slot
		case 3: gap = forRead ? 4 : 2; break; //Read slot
	}

	uint64_t nextSlotClock = (slotIndex + gap) * 18;
	return (nextSlotClock - _console->GetMasterClock()) / 3;
}

void PceAdpcm::Exec()
{
	//Called every 3 master clocks
	ProcessFlags();

	if(_state.Playing || _state.PlayRequest || (_state.Control & 0x20)) {
		_nextSampleCounter += 3;
		if(_nextSampleCounter >= _clocksPerSample) {
			PlaySample();
			_nextSampleCounter -= _clocksPerSample;
		}
	}

	if(_state.ReadClockCounter > 0) {
		ProcessReadOperation();
	}

	if(_state.WriteClockCounter > 0) {
		ProcessWriteOperation();
	}

	bool dmaRequested = (_state.DmaControl & 0x03) != 0;
	if(dmaRequested) {
		ProcessDmaRequest();
	}

	ProcessFlags();

	_needExec = _state.Playing || _state.PlayRequest || (_state.Control & 0x20) || _state.ReadClockCounter || _state.WriteClockCounter || dmaRequested || _dmaWriteCounter;
}

void PceAdpcm::Write(uint16_t addr, uint8_t value)
{
	switch(addr & 0x3FF) {
		case 0x08: _state.AddressPort = (_state.AddressPort & 0xFF00) | value; break;
		case 0x09: _state.AddressPort = (_state.AddressPort & 0xFF) | (value << 8); break;

		case 0x0A:
			_state.WriteClockCounter = GetClocksToNextSlot(false);
			_state.WriteBuffer = value;
			_needExec = true;
			break;

		case 0x0B:
			if(!_scsi->IsDataBlockReady()) {
				//Bit 0 can't be set if a transfer isn't already running
				value &= ~0x01;
			}

			_state.DmaControl = value;
			_needExec = true;
			LogDebugIf((value & 0x03), "[ADPCM] DMA");
			break;

		case 0x0D: SetControl(value); break;
		case 0x0E: {
			_state.PlaybackRate = value;
			double freq = 32000.0 / (16 - (_state.PlaybackRate & 0x0F));
			_clocksPerSample = PceConstants::MasterClockRate / freq;
			break;
		}

		default:
			LogDebug("Write unimplemented ADPCM register: " + HexUtilities::ToHex(addr) + " = " + HexUtilities::ToHex(value));
			break;
	}
}

uint8_t PceAdpcm::Read(uint16_t addr)
{
	switch(addr & 0x3FF) {
		case 0x0A:
			_state.ReadClockCounter = GetClocksToNextSlot(true);
			_needExec = true;
			return _state.ReadBuffer;

		case 0x0B: return _state.DmaControl;

		case 0x0C:
			return (
				(_state.EndReached ? 0x01 : 0) |
				(_state.WriteClockCounter ? 0x04 : 0) |
				(_state.Playing ? 0x08 : 0) |
				(_state.ReadClockCounter ? 0x80 : 0));

		case 0x0D:
			return _state.Control;

		case 0x0E: return _state.PlaybackRate;

		default:
			LogDebug("Read unimplemented ADPCM register: " + HexUtilities::ToHex(addr));
			return 0;
	}
}

int16_t PceAdpcm::Decode(uint8_t data, int16_t& output, uint8_t& magnitude)
{
	uint8_t value = data & 0x07;
	int8_t sign = data & 0x08 ? -1 : 1;

	int16_t adjustment = _stepSize[(magnitude << 3) | value] * sign;
	output = (output + adjustment) & 0xFFF;

	magnitude = std::clamp(magnitude + _stepFactor[value], 0, 48);

	return (output - 2048) * 10;
}

void PceAdpcm::PlaySample()
{
	if(_state.Control & 0x80) {
		//Reset flag is enabled
		_state.Playing = (_state.Control & 0x20) != 0;
		_state.PlayRequest = false;
		return;
	}

	if(((_state.Control & 0x40) && _state.AdpcmLength == 0) || !(_state.Control & 0x20) || (!_state.Playing && !_state.PlayRequest)) {
		_state.PlayRequest = false;
		_state.Playing = false;
		return;
	}

	if(_state.PlayRequest) {
#ifdef LIBRETRO
		StartVoice();
#endif
		_state.PlayRequest = false;
		_state.Playing = true;
		_currentOutput = 2048;
		_magnitude = 0;
	}

	uint8_t data;
	if(_state.Nibble) {
		_state.Nibble = false;
		data = _ram[_state.ReadAddress] & 0x0F;
		_state.ReadAddress++;
		_state.AdpcmLength = (_state.AdpcmLength - 1) & 0x1FFFF;
	} else {
		_state.Nibble = true;
		data = (_ram[_state.ReadAddress] >> 4) & 0x0F;
	}

	int16_t out = Decode(data, _currentOutput, _magnitude);

	SetHalfReached(_state.AdpcmLength <= 0x8000);
	if(_state.AdpcmLength == 0) {
		SetEndReached(true);
	}

#ifdef LIBRETRO
	if(_privateClip) return;
	if(_console->CdSpeed() > 100 || !_voice.empty()) {
		if(!_state.AdpcmLength && (_state.Control & 0x40)) {
			_blockEndClock = _console->GetMasterClock();
			_blockEnd = _state.ReadAddress;
			_blockRate = _state.PlaybackRate;
		}
		if(_repeating) {
			// Once full, skip duplicate input until the same nibble on
			// the next pass. Do not drop unplayed samples from the front.
			uint32_t remaining = _state.AdpcmLength * 2 - _state.Nibble + 1;
			if(_resumeSample && remaining != _resumeSample) return;
			if(_voice.size() >= 0x20000) {
				_resumeSample = remaining;
				return;
			}
			_resumeSample = 0;
		}
		// Streaming titles refill ADPCM RAM during playback. At 4x the
		// 44-second, 16 kHz Linda³ intro queues ~530k samples. Allow up
		// to 2 MiB of mono PCM on demand, keeping the tighter loop limit
		// above. DMA, RAM and end/half IRQs still follow game time.
		constexpr size_t maxStreamSamples = 1u << 20;
		if(_voice.size() >= maxStreamSamples) _voice.pop_front();
		_voice.push_back(out);
		return;
	}
#endif
	_samplesToPlay.push_back(out);
	_samplesToPlay.push_back(out);
}

void PceAdpcm::MixAudio(int16_t* out, uint32_t sampleCount, uint32_t sampleRate)
{
#ifdef LIBRETRO
	if(!_console->CdSpeed() && !_voice.empty()) ClearVoice();
#endif
	uint8_t rate = _state.PlaybackRate;
	bool fill = _state.Playing;
#ifdef LIBRETRO
	if(_privateClip) {
		rate = _clipRate;
		fill = false;
	}
#endif
	double freq = 32000.0 / (16 - (rate & 0x0F));
	double volume = _cdrom->GetAudioFader().GetVolume(PceAudioFaderTarget::Adpcm);
	_resampler.SetVolume(_emu->GetSettings()->GetPcEngineConfig().AdpcmVolume / 100.0 * volume);
	_resampler.SetSampleRates(freq, sampleRate);
#ifdef LIBRETRO
	// A frame boundary can produce a zero- or one-sample mixer call.
	// If pending output fills it, the resampler won't consume new input.
	// Keep any freshly decoded samples for the next call.
	if(!sampleCount) return;
	uint32_t pending = _resampler.GetPendingCount();
	if(pending >= sampleCount) {
		_resampler.Resample<true>(nullptr, 0, out, sampleCount, false);
		return;
	}
	if(!_voice.empty() && sampleRate) {
		// Leave a few resampled frames in reserve so short mixer callbacks
		// don't insert duplicate samples at fractional rates.
		size_t count = std::min(_voice.size(), size_t(std::ceil((sampleCount - pending + 4) * freq / sampleRate)));
		for(size_t i = 0; i < count; i++) {
			_samplesToPlay.push_back(_voice.front());
			_samplesToPlay.push_back(_voice.front());
			_voice.pop_front();
		}
	}
	if(_primeVoice && !_samplesToPlay.empty() && !_privateClip && sampleRate) {
		// A line may start partway through the first mixer buffer. Leave
		// its leading silence in place and keep the same four-sample
		// reserve at 1x as during accelerated playback.
		uint32_t available = uint32_t((_samplesToPlay.size() / 2) * double(sampleRate) / freq);
		if(available <= 4 && fill) return;
		if(available > 4 && available - 4 < sampleCount) {
			out += (sampleCount - (available - 4)) * 2;
			sampleCount = available - 4;
		}
		_primeVoice = false;
	}
#endif
	_resampler.Resample<true>(_samplesToPlay.data(), (uint32_t)_samplesToPlay.size() / 2, out, sampleCount, fill);
	_samplesToPlay.clear();
}

void PceAdpcm::Serialize(Serializer& s)
{
	SVArray(_ram, 0x10000);

	SV(_state.Nibble);
	SV(_state.ReadAddress);
	SV(_state.WriteAddress);
	SV(_state.AddressPort);
	SV(_state.DmaControl);
	SV(_state.Control);
	SV(_state.PlaybackRate);
	SV(_state.AdpcmLength);
	SV(_state.EndReached);
	SV(_state.HalfReached);
	SV(_state.Playing);
	SV(_state.ReadBuffer);
	SV(_state.ReadClockCounter);
	SV(_state.WriteBuffer);
	SV(_state.WriteClockCounter);

	SV(_currentOutput);
	SV(_magnitude);
	SV(_clocksPerSample);
	SV(_nextSampleCounter);
	SV(_dmaWriteCounter);
#ifdef LIBRETRO
	if(!s.IsSaving()) {
		_privateClip = _driverWrite = false;
		ClearVoice();
	}
#endif

	if(!s.IsSaving()) {
		_needExec = true;
	}
}
