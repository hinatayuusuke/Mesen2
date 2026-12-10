#include "pch.h"
#include "NES/NesTurboAudioAnalysis.h"
#include "NES/NesConsole.h"
#include "NES/NesCpu.h"
#include "Shared/MessageManager.h"
#include "Utilities/HexUtilities.h"

NesTurboAudioAnalysis::NesTurboAudioAnalysis(NesConsole& console, string imageHash, string programHash, MMC1* mapper)
	: _console(console), _imageHash(std::move(imageHash)), _programHash(std::move(programHash)), _mapper(mapper),
		_maxFrames(mapper ? MaxBankedFrames : MaxFrames)
{
}

void NesTurboAudioAnalysis::ObserveInstruction(uint16_t address, uint8_t opcode)
{
	const NesCpuState& cpu = _console.GetCpu()->GetState();
	if(_insideRoutine && address == _returnAddress && cpu.SP == _frame.Cpu.SP) {
		_insideRoutine = false;
	}

	while(!_calls.empty() && cpu.SP >= _calls.back().StackPointer) {
		_calls.pop_back();
	}
	if(opcode != 0x20 || address < 0x8000 || address > 0xFFFC || cpu.SP < 2) {
		return;
	}

	NesMemoryManager* memory = _console.GetMemoryManager();
	uint16_t entry = memory->DebugReadWord(address + 1);
	if(entry < 0x8000) {
		return;
	}
	EntryPoint point{ entry, 0 };
	if(_mapper) {
		int32_t offset = _mapper->GetAbsoluteAddress(entry).Address;
		if(offset < 0) {
			return;
		}
		point.PrgOffset = static_cast<uint32_t>(offset);
	}
	_calls.push_back({ point, static_cast<uint16_t>(address + 3), cpu.SP });
	if(point == _entry) {
		if(++_callsInFrame != 1) {
			_frameInvalid = true;
			return;
		}
		std::copy_n(memory->GetInternalRam(), NesTurboAudioFrame::InternalRamSize, _frame.Ram.begin());
		if(_mapper) {
			if(uint8_t* cartRam = _mapper->GetAudioWorkRam()) {
				std::copy_n(cartRam, NesTurboAudioFrame::CartRamSize, _frame.Ram.begin() + NesTurboAudioFrame::InternalRamSize);
			}
			_frame.Mapper = _mapper->GetAudioState();
			_frame.Banks = NesTurboAudio::GetPrgBanks(*_mapper);
			_frame.ApuWritesBeforeCall = _frame.ExternalApuWrites.size();
		}
		_frame.Cpu = cpu;
		_returnAddress = _calls.back().Return;
		_insideRoutine = true;
	}
}

void NesTurboAudioAnalysis::OnRead(uint16_t address, uint8_t value, MemoryOperationType operation)
{
	if(_frames.size() == _maxFrames) {
		return;
	}
	if(operation == MemoryOperationType::ExecOpCode) {
		ObserveInstruction(address, value);
	} else if(_insideRoutine && (address < 0x2000 || (_mapper && address >= 0x6000 && address < 0x8000 &&
		_mapper->GetAbsoluteAddress(address).Address >= 0))) {
		size_t input = NesTurboAudioFrame::InputIndex(address);
		if(operation != MemoryOperationType::DummyRead && (input < 0x100 || input >= 0x200) && !_written[input]) {
			_readBeforeWrite.set(input);
		}
	} else if(_insideRoutine && address < 0x8000 && !NesTurboAudio::IsApuDummyRead(address, operation)) {
		_frameInvalid = true;
		_outsideAccess = address;
	}
}

void NesTurboAudioAnalysis::OnWrite(uint16_t address, uint8_t value)
{
	if(_frames.size() == _maxFrames) {
		return;
	}
	if(_entry.Address != 0) {
		if(address < 0x2000 || (_mapper && address >= 0x6000 && address < 0x8000 &&
			_mapper->GetAbsoluteAddress(address).Address >= 0)) {
			size_t input = NesTurboAudioFrame::InputIndex(address);
			if(_insideRoutine) {
				_written.set(input);
				if(value == 0) {
					_cleared.set(input);
				}
			} else {
				_external.set(input);
			}
		} else if(NesTurboAudio::IsApuWrite(address)) {
			if((!_insideRoutine && !_mapper) || (address == 0x4015 && (value & 0x10)) ||
				_frame.Writes.size() + _frame.ExternalApuWrites.size() >= 512) {
				_frameInvalid = true;
				_outsideAccess = address;
			} else if(_insideRoutine) {
				_frame.Writes.push_back((static_cast<uint32_t>(address) << 8) | value);
			} else {
				_frame.ExternalApuWrites.push_back((static_cast<uint32_t>(address) << 8) | value);
			}
		} else if(_insideRoutine && (!_mapper || address < 0x8000)) {
			_frameInvalid = true;
			_outsideAccess = address;
		}
		return;
	}

	if(!NesTurboAudio::IsApuWrite(address)) {
		return;
	}

	if(!_frameHasSound) {
		for(const Call& call : _calls) {
			_frameCandidates.push_back(call.Entry);
		}
	} else {
		_frameCandidates.erase(std::remove_if(_frameCandidates.begin(), _frameCandidates.end(), [&](EntryPoint entry) {
			return std::none_of(_calls.begin(), _calls.end(), [=](const Call& call) { return call.Entry == entry; });
		}), _frameCandidates.end());
	}
	_frameHasSound = true;
	_frameHasTone |= address >= 0x4000 && address <= 0x400F;
}

void NesTurboAudioAnalysis::DiscoverEntry()
{
	if(!_frameHasSound) {
		return;
	}
	_candidates.erase(std::remove_if(_candidates.begin(), _candidates.end(), [&](EntryPoint entry) {
		return std::find(_frameCandidates.begin(), _frameCandidates.end(), entry) == _frameCandidates.end();
	}), _candidates.end());
	if(_candidates.empty()) {
		_candidates = _frameCandidates;
		_soundFrames = 0;
		_tonalFrames = 0;
	}
	if(!_candidates.empty()) {
		_soundFrames++;
		_tonalFrames += _frameHasTone;
		if(_soundFrames >= 8 && _tonalFrames >= 2) {
			_entry = _candidates.back();
			_lastEntry = _entry.Address;
		}
	}
}

void NesTurboAudioAnalysis::ClearSamples()
{
	_frames.clear();
	_inputsRead.reset();
	_inputsWritten.reset();
	_inputsCleared.reset();
	_outsideWrites.reset();
}

void NesTurboAudioAnalysis::EndFrame()
{
	if(_frames.size() == _maxFrames) {
		return;
	}
	if(_entry.Address == 0) {
		DiscoverEntry();
	} else if(_frameInvalid || _insideRoutine || _callsInFrame != 1) {
		ClearSamples();
		_discardedFrames++;
		_entry = {};
		_candidates.clear();
	} else {
		_frames.push_back(_frame);
		_inputsRead |= _readBeforeWrite;
		_inputsWritten |= _written;
		_inputsCleared |= _cleared;
		_outsideWrites |= _external;
	}

	_frameCandidates.clear();
	_frameHasSound = false;
	_frameHasTone = false;
	_frameInvalid = false;
	_insideRoutine = false;
	_callsInFrame = 0;
	_frame.Writes.clear();
	_frame.ExternalApuWrites.clear();
	_frame.ApuWritesBeforeCall = 0;
	_readBeforeWrite.reset();
	_written.reset();
	_cleared.reset();
	_external.reset();
}

TurboAudioResult NesTurboAudioAnalysis::Finish(NesTurboAudioProfile& profile, const NesTurboAudioProfile* existing)
{
	if(_frames.size() < MinFrames) {
		MessageManager::Log("[Turbo audio] Captured " + std::to_string(_frames.size()) + " consecutive sound updates");
		if(_lastEntry != 0) {
			MessageManager::Log("[Turbo audio] Last candidate $" + HexUtilities::ToHex(_lastEntry, true) +
				", rejected updates " + std::to_string(_discardedFrames) +
				", last unrelated access $" + HexUtilities::ToHex(_outsideAccess, true));
		}
		return TurboAudioResult::InsufficientTrace;
	}
	RamAddresses inputs = _inputsRead & _outsideWrites;
	RamAddresses queues = inputs & _inputsWritten & _inputsCleared;
	profile = {};
	profile.Entry = _entry.Address;
	profile.ProgramHash = _programHash;
	if(_mapper) {
		profile.EntryOffset = _entry.PrgOffset;
		for(const auto& frame : _frames) {
			profile.Banks.push_back(frame.Banks);
		}
		std::sort(profile.Banks.begin(), profile.Banks.end());
		profile.Banks.erase(std::unique(profile.Banks.begin(), profile.Banks.end()), profile.Banks.end());
		if(profile.Banks.size() > NesTurboAudioProfile::MaxBankConfigurations) {
			return TurboAudioResult::VerificationFailed;
		}
	}
	MessageManager::Log("[Turbo audio] Verifying sound routine at $" + HexUtilities::ToHex(_entry.Address, true));
	for(size_t input = 0; input < inputs.size(); input++) {
		if(inputs[input] && (input < 0x100 || input >= 0x200)) {
			uint16_t address = static_cast<uint16_t>(input < 0x800 ? input : 0x6000 + input - 0x800);
			profile.Inputs.push_back(address);
			if(queues[input]) {
				profile.Queues.push_back(address);
			}
		}
	}
	if(!NesTurboAudio::Verify(_console, profile, _frames)) {
		return TurboAudioResult::VerificationFailed;
	}
	if(existing && profile.Banked() && profile.Entry == existing->Entry && profile.EntryOffset == existing->EntryOffset &&
		profile.ProgramHash == existing->ProgramHash && profile.Inputs == existing->Inputs && profile.Queues == existing->Queues) {
		vector<NesTurboAudioProfile::PrgBanks> banks;
		std::set_union(profile.Banks.begin(), profile.Banks.end(), existing->Banks.begin(), existing->Banks.end(),
			std::back_inserter(banks));
		if(banks.size() <= NesTurboAudioProfile::MaxBankConfigurations) {
			profile.Banks = std::move(banks);
		}
	}
	return profile.Save(_imageHash) ? TurboAudioResult::Registered : TurboAudioResult::SaveFailed;
}
