#include "pch.h"
#include "PCE/CdRom/PceCdAudioPlayer.h"
#include "PCE/CdRom/PceCdRom.h"
#include "PCE/CdRom/PceCdSeekDelay.h"
#include "PCE/PceTypes.h"
#include "Shared/Emulator.h"
#include "Shared/EmuSettings.h"
#include "Shared/CdReader.h"
#include "Utilities/Serializer.h"

PceCdAudioPlayer::PceCdAudioPlayer(Emulator* emu, PceCdRom* cdrom, DiscInfo& disc)
{
	_emu = emu;
	_cdrom = cdrom;
	_disc = &disc;
	_state.Status = CdAudioStatus::Inactive;
}

void PceCdAudioPlayer::Play(uint32_t startSector, bool pause)
{
	int32_t track = _disc->GetTrack(startSector);
	if(track >= 0) {
		uint32_t startLba = _cdrom->GetCurrentSector();
		_seekDelay = (uint32_t)((PceCdSeekDelay::GetSeekTimeMs(startLba, startSector) / 1000.0) * _emu->GetMasterClockRate());

		_state.StartSector = startSector;
		_state.Status = pause ? CdAudioStatus::Paused : CdAudioStatus::Playing;

		_state.EndSector = _disc->GetTrackLastSector(track);
		_state.EndBehavior = CdPlayEndBehavior::Stop;

		_state.CurrentSample = 0;
		_state.CurrentSector = startSector;

		_clockCounter = 0;
#ifdef LIBRETRO
		_sector = startSector;
		_sample = _phase = 0;
		_separate = _outputSpeed > 100;
		_samplesToPlay.clear();
		_resampler = HermiteResampler();
#endif
	}
}

void PceCdAudioPlayer::SetEndPosition(uint32_t endSector, CdPlayEndBehavior endBehavior)
{
	if(endSector >= _disc->DiscSectorCount) {
		endSector = _disc->DiscSectorCount - 1;
	}

	_state.EndSector = endSector;
	_state.EndBehavior = endBehavior;
	_state.Status = CdAudioStatus::Playing;
}

void PceCdAudioPlayer::SetIdle()
{
	_state.Status = CdAudioStatus::Inactive;

	//Games can start playing a track and then start loading data on the disk instead, which should cancel
	//any incomplete seek operation. Without this, a "good" status gets sent, which breaks the SCSI bus'
	//current state (and can break games, e.g Spriggan Mark 2)
	_seekDelay = 0;
}

#ifdef LIBRETRO
void PceCdAudioPlayer::SetOutputSpeed(unsigned speed)
{
	if(!speed) {
		// Explicitly disabling compensation returns to the drive position.
		if(_separate) {
			_resampler = HermiteResampler();
			_samplesToPlay.clear();
		}
		_separate = false;
		speed = 100;
	}
	if(speed != _outputSpeed) _phase = 0;
	_outputSpeed = speed;
	if(speed > 100 && !_separate) {
		_sector = _state.CurrentSector;
		_sample = _state.CurrentSample;
		_separate = true;
	}
	// Keep the cursor after toggling back to 1x to avoid skipping ahead.
}

void PceCdAudioPlayer::QueueOutput()
{
	_phase += 100;
	if(_phase < _outputSpeed) return;
	_phase -= _outputSpeed;
	if(_sector > _state.EndSector || _sector >= _disc->DiscSectorCount) {
		if(_state.EndBehavior != CdPlayEndBehavior::Loop) return;
		_sector = _state.StartSector;
		_sample = 0;
	}
	_samplesToPlay.push_back(_disc->ReadLeftSample(_sector, _sample));
	_samplesToPlay.push_back(_disc->ReadRightSample(_sector, _sample));
	if(++_sample == 588) {
		_sample = 0;
		_sector++;
	}
}
#endif

void PceCdAudioPlayer::PlaySample()
{
	if(_state.Status == CdAudioStatus::Playing) {
		_state.LeftSample = _disc->ReadLeftSample(_state.CurrentSector, _state.CurrentSample);
		_state.RightSample = _disc->ReadRightSample(_state.CurrentSector, _state.CurrentSample);
#ifdef LIBRETRO
		if(_separate) {
			QueueOutput();
		} else
#endif
		{
			_samplesToPlay.push_back(_state.LeftSample);
			_samplesToPlay.push_back(_state.RightSample);
		}
		_state.CurrentSample++;
		if(_state.CurrentSample == 588) {
			//588 samples per 2352-byte sector
			_state.CurrentSample = 0;
			_state.CurrentSector++;

			if(_state.CurrentSector > _state.EndSector) {
				if(_state.CurrentSector >= _disc->DiscSectorCount) {
					_state.CurrentSector = _disc->DiscSectorCount - 1;
				}
				switch(_state.EndBehavior) {
					case CdPlayEndBehavior::Stop: _state.Status = CdAudioStatus::Stopped; break;
					case CdPlayEndBehavior::Loop: _state.CurrentSector = _state.StartSector; break;

					case CdPlayEndBehavior::Irq:
						_state.Status = CdAudioStatus::Stopped;
						_cdrom->SetScsiGoodStatus();
						break;
				}
			}
		}
	} else {
		_state.LeftSample = 0;
		_state.RightSample = 0;
	}
}

void PceCdAudioPlayer::ProcessAudioPlaybackStart()
{
	_cdrom->SetScsiGoodStatus();
}

void PceCdAudioPlayer::ProcessSubcodeIrq()
{
	//Every 6 samples, trigger an IRQ and increment the current subcode position
	_cdrom->SetIrqSource(PceCdRomIrqSource::SubCode);
	_irqCounter = 0;
	_subcodePosition++;
	if(_subcodePosition >= 98) {
		_subcodePosition = 0;
		if(!_seekDelay) {
			//While seeking, the subcode seems to repeat the previous sector's data until seeking is over
			//After seeking is over, the previous sector's data appears to be repeated completely at least
			//one more time before the new sector's data is sent. (based on the CD+G player requiring this
			//behavior to avoid freezes when stopping playback while on track 2+)
			_subcodeSector = _nextSubcodeSector;
			_nextSubcodeSector = _cdrom->GetCurrentSector();
		}
	}
}

void PceCdAudioPlayer::MixAudio(int16_t* out, uint32_t sampleCount, uint32_t sampleRate)
{
	double volume = _cdrom->GetAudioFader().GetVolume(PceAudioFaderTarget::CdAudio);
	_resampler.SetVolume(_emu->GetSettings()->GetPcEngineConfig().CdAudioVolume / 100.0 * volume);
	_resampler.SetSampleRates(44100, sampleRate);
	_resampler.Resample<true>(_samplesToPlay.data(), (uint32_t)_samplesToPlay.size() / 2, out, sampleCount, !_seekDelay && _state.Status == CdAudioStatus::Playing);
	_samplesToPlay.clear();
}

void PceCdAudioPlayer::Serialize(Serializer& s)
{
	SV(_state.Status);
	SV(_state.StartSector);
	SV(_state.EndSector);
	SV(_state.EndBehavior);
	SV(_state.CurrentSector);
	SV(_state.CurrentSample);
	SV(_state.LeftSample);
	SV(_state.RightSample);

	SV(_irqCounter);
	SV(_subcodePosition);
	SV(_subcodeSector);
	SV(_nextSubcodeSector);
	SV(_seekDelay);
	SV(_clockCounter);
#ifdef LIBRETRO
	if(!s.IsSaving()) {
		SetOutputSpeed(0);
		_samplesToPlay.clear();
		_resampler = HermiteResampler();
	}
#endif
}
