#include "pch.h"
#include "NES/NesTurboAudioAnalysis.h"
#include "NES/NesConsole.h"
#include "NES/NesCpu.h"
#include "Shared/MessageManager.h"
#include "Utilities/HexUtilities.h"

NesTurboAudioAnalysis::NesTurboAudioAnalysis(NesConsole& console, string imageHash, string programHash)
	: _console(console), _imageHash(std::move(imageHash)), _programHash(std::move(programHash))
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
	_calls.push_back({ entry, static_cast<uint16_t>(address + 3), cpu.SP });
	if(entry == _entry) {
		if(++_callsInFrame != 1) {
			_frameInvalid = true;
			return;
		}
		std::copy_n(memory->GetInternalRam(), _frame.Ram.size(), _frame.Ram.begin());
		_frame.Cpu = cpu;
		_returnAddress = _calls.back().Return;
		_insideRoutine = true;
	}
}

void NesTurboAudioAnalysis::OnRead(uint16_t address, uint8_t value, MemoryOperationType operation)
{
	if(_frames.size() == MaxFrames) {
		return;
	}
	if(operation == MemoryOperationType::ExecOpCode) {
		ObserveInstruction(address, value);
	} else if(_insideRoutine && address < 0x2000) {
		address &= 0x7FF;
		if(operation != MemoryOperationType::DummyRead && (address < 0x100 || address >= 0x200) && !_written[address]) {
			_readBeforeWrite.set(address);
		}
	} else if(_insideRoutine && address < 0x8000 && !NesTurboAudio::IsApuDummyRead(address, operation)) {
		_frameInvalid = true;
		_outsideAccess = address;
	}
}

void NesTurboAudioAnalysis::OnWrite(uint16_t address, uint8_t value)
{
	if(_frames.size() == MaxFrames) {
		return;
	}
	if(_entry != 0) {
		if(address < 0x2000) {
			address &= 0x7FF;
			if(_insideRoutine) {
				_written.set(address);
				if(value == 0) {
					_cleared.set(address);
				}
			} else {
				_external.set(address);
			}
		} else if(NesTurboAudio::IsApuWrite(address)) {
			if(!_insideRoutine || (address == 0x4015 && (value & 0x10)) || _frame.Writes.size() >= 512) {
				_frameInvalid = true;
				_outsideAccess = address;
			} else {
				_frame.Writes.push_back((static_cast<uint32_t>(address) << 8) | value);
			}
		} else if(_insideRoutine) {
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
		_frameCandidates.erase(std::remove_if(_frameCandidates.begin(), _frameCandidates.end(), [&](uint16_t entry) {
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
	_candidates.erase(std::remove_if(_candidates.begin(), _candidates.end(), [&](uint16_t entry) {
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
			_lastEntry = _entry;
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
	if(_frames.size() == MaxFrames) {
		return;
	}
	if(_entry == 0) {
		DiscoverEntry();
	} else if(_frameInvalid || _insideRoutine || _callsInFrame != 1) {
		ClearSamples();
		_discardedFrames++;
		_entry = 0;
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
	_readBeforeWrite.reset();
	_written.reset();
	_cleared.reset();
	_external.reset();
}

TurboAudioResult NesTurboAudioAnalysis::Finish(NesTurboAudioProfile& profile)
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
	profile.Entry = _entry;
	profile.ProgramHash = _programHash;
	MessageManager::Log("[Turbo audio] Verifying sound routine at $" + HexUtilities::ToHex(_entry, true));
	for(uint16_t address = 0; address < inputs.size(); address++) {
		if(inputs[address] && (address < 0x100 || address >= 0x200)) {
			profile.Inputs.push_back(address);
			if(queues[address]) {
				profile.Queues.push_back(address);
			}
		}
	}
	if(!NesTurboAudio::Verify(_console, profile, _frames)) {
		return TurboAudioResult::VerificationFailed;
	}
	return profile.Save(_imageHash) ? TurboAudioResult::Registered : TurboAudioResult::SaveFailed;
}
