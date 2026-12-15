#include "pch.h"
#include "NES/NesTurboAudioAnalysis.h"
#include "NES/APU/NesApu.h"
#include "NES/NesConsole.h"
#include "NES/NesCpu.h"
#include "NES/NesSoundMixer.h"
#include "Shared/Emulator.h"
#include "Shared/EmuSettings.h"
#include "Shared/MessageManager.h"
#include "Utilities/HexUtilities.h"
#include <map>
#include <set>

NesTurboAudioAnalysis::NesTurboAudioAnalysis(NesConsole& console, string imageHash, string programHash, BaseMapper* mapper,
	const std::atomic_bool* cancelled)
	: _console(console), _imageHash(std::move(imageHash)), _programHash(std::move(programHash)), _mapper(mapper),
	_cancelled(cancelled),
		_internalRam(console.GetMemoryManager()->GetInternalRam()), _cartRam(NesTurboAudio::GetAudioWorkRam(mapper))
{
}

void NesTurboAudioAnalysis::BeginFrame()
{
	if(_atLimit) {
		return;
	}
	Emulator* emu = _console.GetEmulator();
	if(_console.GetRegion() != ConsoleRegion::Ntsc || emu->IsRunAheadFrame() || emu->GetSettings()->GetEmulationSpeed() != 100) {
		MarkDiscontinuity();
		return;
	}
	_frame = {};
	_frame.Number = emu->GetFrameCount();
	_frame.StartCycle = _console.GetMasterClock();
	_videoIrq = {};
	_frame.NewSegment = _newSegment;
	_frame.Audio = NesTurboAudio::SaveAudioState(_console);
	if(_console.GetApu()->IsDmcSamplePlaying()) {
		Record(AccessType::DmcActive, 0x4015);
	}
	NesTurboAudio::CopyDriverRam(_console, _mapper, _frame.StartRam);
	_stack.clear();
	_inlineStart.reset();
	_nextEntry = 0;
	_instruction = 0;
	_previousOpcode = 0;
	_unsupported = 0;
	_apuWrites = 0;
	_tonalWrites = 0;
	_recording = true;
}

void NesTurboAudioAnalysis::EndFrame()
{
	if(!_recording) {
		return;
	}
	_recording = false;
	uint64_t cycles = _console.GetMasterClock() - _frame.StartCycle;
	if(cycles > 0xFFFF) {
		MarkDiscontinuity();
		return;
	}
	_frame.Cycles = static_cast<uint16_t>(cycles);
	_frame.Channels = NesTurboAudio::GetChannels(_console);
	_frame.Accesses.shrink_to_fit();
	_frame.Calls.shrink_to_fit();
	_frame.Blocks.shrink_to_fit();
	_traceBytes += TraceSize(_frame);
	_frames.push_back(std::move(_frame));
	_newSegment = false;
	_atLimit = _frames.size() >= MaxFrames || _traceBytes >= MaxTraceBytes;
}

void NesTurboAudioAnalysis::MarkDiscontinuity()
{
	_recording = false;
	_newSegment = true;
	_stack.clear();
}

void NesTurboAudioAnalysis::CloseCall(Call& call, bool cleanExit)
{
	uint64_t cycle = _console.GetMasterClock() - _frame.StartCycle;
	call.ReturnOpcode = _instruction;
	call.EndCycle = static_cast<uint16_t>(cycle);
	call.EndAccess = static_cast<uint32_t>(_frame.Accesses.size());
	call.Safe = cleanExit && _unsupported == call.Unsupported && cycle >= call.Cycle && cycle - call.Cycle <=
		(_console.HasVrc6Audio() ? NesTurboAudio::Vrc6RoutineCycles : NesTurboAudio::MaxRoutineCycles);
	call.ApuWrites = _apuWrites - call.ApuWrites;
	call.TonalWrites = _tonalWrites - call.TonalWrites;
}

NesTurboAudioAnalysis::Call NesTurboAudioAnalysis::StartCall(Routine entry, const NesCpuState& cpu)
{
	Call call = {};
	call.Entry = entry;
	call.Cycle = static_cast<uint16_t>(_console.GetMasterClock() - _frame.StartCycle);
	call.BeginAccess = static_cast<uint32_t>(_frame.Accesses.size());
	call.Unsupported = _unsupported;
	call.ApuWrites = _apuWrites;
	call.TonalWrites = _tonalWrites;
	call.Cpu = cpu;
	if(_mapper) {
		call.Mapper = NesTurboAudio::GetMapperState(*_mapper);
		call.Banks = NesTurboAudio::GetPrgBanks(*_mapper);
	}
	return call;
}

void NesTurboAudioAnalysis::ObserveLoopExit(uint16_t address, const NesCpuState& cpu)
{
	// An interrupt can flush a sound buffer between two loops without calling
	// a subroutine. Record loop fall-throughs as possible block boundaries.
	if(_inlineStart && (cpu.SP > _inlineStart->Cpu.SP || _unsupported != _inlineStart->Unsupported)) {
		_inlineStart.reset();
	}
	if(address < 0x8000 || cpu.SP > 0xFD || (_previousOpcode & 0x1F) != 0x10 ||
		address != static_cast<uint16_t>(_instruction + 2) ||
		!(_console.GetMemoryManager()->DebugRead(_instruction + 1) & 0x80) ||
		(_inlineStart && _inlineStart->Cpu.SP != cpu.SP)) {
		return;
	}
	int32_t offset = _console.GetMapper()->GetAbsoluteAddress(address).Address;
	if(offset < 0) {
		return;
	}
	Routine boundary{ address, static_cast<uint32_t>(offset) };
	if(_inlineStart && _inlineStart->Entry.first != address) {
		Call& block = *_inlineStart;
		CloseCall(block, true);
		if(block.Safe && block.BeginAccess < block.EndAccess && _frame.Blocks.size() < MaxFrameCalls) {
			block.Stop = boundary;
			_frame.Blocks.push_back(block);
		}
	}
	_inlineStart = StartCall(boundary, cpu);
}

void NesTurboAudioAnalysis::ObserveInstruction(uint16_t address, uint8_t opcode)
{
	const NesCpuState& cpu = _console.GetCpu()->GetState();
	while(!_stack.empty() && cpu.SP > _frame.Calls[_stack.back()].Cpu.SP) {
		CloseCall(_frame.Calls[_stack.back()], _previousOpcode == 0x60);
		_stack.pop_back();
	}
	if(opcode == 0x40 && NesTurboAudio::Uses8kBanks(_mapper)) {
		// A call spanning an interrupt cannot run with an isolated CPU.
		_unsupported++;
	}
	ObserveLoopExit(address, cpu);
	_instruction = address;

	bool jump = address == _nextEntry && (_previousOpcode == 0x4C || _previousOpcode == 0x6C);
	bool newCall = address == _nextEntry && _previousOpcode == 0x20;
	_previousOpcode = opcode;
	_nextEntry = 0;
	if(opcode == 0x20 || opcode == 0x4C || opcode == 0x6C) {
		auto* memory = _console.GetMemoryManager();
		uint16_t operand = memory->DebugReadWord(address + 1);
		if(opcode != 0x6C) {
			_nextEntry = operand;
		} else if(operand < 0x2000 || operand >= 0x6000) {
			uint16_t high = (operand & 0xFF00) | static_cast<uint8_t>(operand + 1);
			_nextEntry = memory->DebugRead(operand) | (memory->DebugRead(high) << 8);
		}
	}

	if(address < 0x8000) {
		// A cartridge RAM trampoline can lead to a ROM entry, but a call that
		// executes the trampoline itself cannot run in the isolated audio CPU.
		_unsupported++;
		return;
	}
	if((!newCall && !jump) || cpu.SP > 0xFD) {
		return;
	}
	if(_frame.Calls.size() >= MaxFrameCalls) {
		MarkDiscontinuity();
		return;
	}

	int32_t offset = _console.GetMapper()->GetAbsoluteAddress(address).Address;
	if(offset < 0) {
		return;
	}
	Routine entry{ address, static_cast<uint32_t>(offset) };
	if(jump && std::any_of(_stack.rbegin(), _stack.rend(), [&](size_t index) {
		const Call& call = _frame.Calls[index];
		return call.Cpu.SP == cpu.SP && call.Entry == entry;
	})) {
		return;
	}
	_stack.push_back(_frame.Calls.size());
	_frame.Calls.push_back(StartCall(entry, cpu));
}

void NesTurboAudioAnalysis::Record(AccessType type, uint16_t address, uint8_t value, uint8_t previous, uint32_t prgOffset)
{
	if(_frame.Accesses.size() >= MaxFrameAccesses) {
		MarkDiscontinuity();
		return;
	}
	_frame.Accesses.push_back({ static_cast<uint16_t>(_console.GetMasterClock() - _frame.StartCycle), address, type, value, previous, prgOffset });
}

bool NesTurboAudioAnalysis::IsMappedRam(uint16_t address, bool write) const
{
	return NesTurboAudio::IsDriverRam(address, _cartRam != nullptr) &&
		(address < 0x2000 || NesTurboAudio::CanAccessAudioRam(_mapper, address, write));
}

void NesTurboAudioAnalysis::OnRead(uint16_t address, uint8_t value, MemoryOperationType operation)
{
	if(!_recording || operation == MemoryOperationType::DmaRead) {
		return;
	}
	if(_console.HasVrc6Audio() && (_videoIrq.Active || (!_stack.empty() && address == 0xEACC))) {
		if(operation != MemoryOperationType::ExecOpCode) {
			if(_videoIrq.Active) return;
		} else {
			using Step = NesTurboAudio::VideoIrq::Step;
			auto step = _videoIrq.Observe(_console, _programHash, address, value);
			if(step == Step::Inside) return;
			if(step == Step::Unsafe) ++_unsupported;
			if(step == Step::Returned) {
				// Both clocks are opcode fetches. Include the seven IRQ entry cycles.
				uint32_t duration = _console.GetMasterClock() - _videoIrq.Entry.CycleCount + 7;
				Record(AccessType::InterruptDelay, address, 0, 0, duration);
			}
		}
	}
	if(operation == MemoryOperationType::ExecOpCode) {
		ObserveInstruction(address, value);
	} else if(address == 0x4015) {
		uint8_t mask = 0xDF;
		auto* memory = _console.GetMemoryManager();
		if(_instruction >= 0x8000 && _instruction <= 0xFFFB && memory->DebugRead(_instruction) == 0xAD &&
			memory->DebugReadWord(_instruction + 1) == address && memory->DebugRead(_instruction + 3) == 0x29) {
			// LDA $4015 followed by AND #imm can discard flags that the
			// isolated driver sees at a different DMA or frame-IRQ phase.
			mask &= memory->DebugRead(_instruction + 4);
		}
		if(NesTurboAudio::Uses8kBanks(_mapper) && _instruction >= 0x8000 && _instruction <= 0xFFF5 &&
			memory->DebugRead(_instruction) == 0xAD && memory->DebugReadWord(_instruction + 1) == address &&
			memory->DebugRead(_instruction + 3) == 0x09 && memory->DebugRead(_instruction + 5) == 0x8D &&
			memory->DebugReadWord(_instruction + 6) == address && memory->DebugRead(_instruction + 8) == 0x20) {
			const uint16_t next = memory->DebugReadWord(_instruction + 9);
			const auto load = next >= 0x8000 ? memory->DebugRead(next) : 0;
			if(load == 0xAD || load == 0xA5 || load == 0xA9) {
				// LDA $4015 / ORA #imm / STA $4015 / JSR to an LDA:
				// the write uses only the enable bits and the next load
				// replaces A and its flags before they can affect a branch.
				mask = 0x1F & ~memory->DebugRead(_instruction + 4);
			}
		}
		Record(AccessType::ReadApuStatus, address, value, mask);
	} else if(IsMappedRam(address)) {
		if(operation != MemoryOperationType::DummyRead) {
			Record(AccessType::ReadRam, NesTurboAudio::NormalizeRamAddress(address), value);
		}
	} else if(address >= 0x2000 && address < 0x8000 && !NesTurboAudio::IsApuDummyRead(address, operation)) {
		_unsupported++;
	}
}

void NesTurboAudioAnalysis::OnWrite(uint16_t address, uint8_t value)
{
	if(!_recording) {
		return;
	}
	if(_videoIrq.Active) {
		if(!_videoIrq.AllowsWrite(address)) ++_unsupported;
		return;
	}
	if(IsMappedRam(address, true)) {
		address = NesTurboAudio::NormalizeRamAddress(address);
		uint8_t previous = address < 0x800 ? _internalRam[address] : _cartRam[address - 0x6000];
		Record(AccessType::WriteRam, address, value, previous);
	} else if(NesTurboAudio::IsSoundWrite(address, _console.HasVrc6Audio())) {
		_apuWrites++;
		_tonalWrites += address <= 0x400F || address >= 0x9000;
		uint32_t offset = _instruction >= 0x8000 ? static_cast<uint32_t>(_console.GetMapper()->GetAbsoluteAddress(_instruction).Address) : UINT32_MAX;
		Record(AccessType::WriteApu, address, value, 0, offset);
	} else if(NesTurboAudio::Uses8kBanks(_mapper) && address >= 0x6000) {
		if(address >= 0x8000) {
			if(NesTurboAudio::IsAudioRegister(_mapper, address)) {
				Record(AccessType::MapperWrite, address, value);
			} else {
				_unsupported++;
			}
		}
	} else if(address >= 0x2000 && (!_mapper || address < 0x8000)) {
		_unsupported++;
	}
}

void NesTurboAudioAnalysis::OnDmcRead(uint16_t address, uint8_t)
{
	if(!_recording) {
		return;
	}
	auto source = _console.GetMapper()->GetAbsoluteAddress(address);
	if(address < (_console.HasVrc6Audio() ? 0xE000 : 0xC000) || source.Address < 0 || source.Type != MemoryType::NesPrgRom) {
		_unsupported++;
		Record(AccessType::Unsupported, address);
		return;
	}
	// The live CPU can momentarily read an I/O register instead of the
	// cartridge byte during a DMA bus conflict. Verify the selected ROM sample.
	uint8_t sample = _console.GetMemoryManager()->DebugRead(address);
	Record(AccessType::DmcRead, address, sample, 0, static_cast<uint32_t>(source.Address));
}

std::optional<uint32_t> NesTurboAudioAnalysis::FindDmcPrgBank() const
{
	std::optional<uint32_t> bank;
	for(const Frame& frame : _frames) {
		for(const Access& access : frame.Accesses) {
			if(access.Type == AccessType::DmcRead) {
				uint32_t offset = access.PrgOffset & ~(_console.HasVrc6Audio() ? 0x1FFFu : 0x3FFFu);
				if(bank && *bank != offset) {
					return {};
				}
				bank = offset;
			}
		}
	}
	return bank;
}

// Two periodic entry points can share an RTS. A common inner loop may
// appear more often than either entry, but misses the setup of each voice.
std::optional<NesTurboAudioAnalysis::Routine> NesTurboAudioAnalysis::FindSplitUpdate(NesTurboAudioProfile& profile) const
{
	struct Coverage
	{
		std::set<Routine> Entries;
		size_t Frames = 0, Tonal = 0, Switches = 0;
		Routine Last = {};
	};
	std::map<std::pair<uint32_t, uint16_t>, Coverage> groups;
	for(const auto& frame : _frames) {
		std::set<std::pair<uint32_t, uint16_t>> seen;
		for(const auto& call : frame.Calls) {
			if(!call.Safe || call.ReturnOpcode < 0x8000 || call.Entry.first / 0x2000 != call.ReturnOpcode / 0x2000) continue;
			auto key = std::make_pair(call.Entry.second / 0x2000, call.ReturnOpcode);
			// Keep the outermost entry, skipping tail jumps to the same return.
			if(!seen.insert(key).second) continue;
			auto& group = groups[key];
			group.Entries.insert(call.Entry);
			group.Frames++;
			group.Tonal += call.TonalWrites != 0;
			group.Switches += group.Last != call.Entry;
			group.Last = call.Entry;
		}
	}
	size_t best = 0;
	std::optional<Routine> entry;
	for(const auto& [key, group] : groups) {
		// Require both high frame coverage and frequent alternation, so a
		// sporadic command sharing the same return cannot become an update.
		if(group.Entries.size() != 2 || group.Frames < MinAudioFrames || group.Frames * 5 < _frames.size() * 4 ||
			group.Switches * 5 < group.Frames * 4 || group.Tonal < 4 || group.Tonal <= best) continue;
		best = group.Tonal;
		entry = *group.Entries.begin();
		profile.AlternateUpdate = *group.Entries.rbegin();
	}
	return entry;
}

std::optional<NesTurboAudioAnalysis::Routine> NesTurboAudioAnalysis::FindUpdate() const
{
	struct Coverage
	{
		uint32_t Frames = 0;
		uint32_t TonalFrames = 0;
		uint32_t Writes = 0;
		uint32_t LastFrame = 0;
		uint32_t ExtraCalls = 0;
	};
	std::map<Routine, Coverage> coverage;
	for(size_t i = 0; i < _frames.size(); i++) {
		for(const Call& call : _frames[i].Calls) {
			if(!call.Safe) {
				continue;
			}
			auto& stats = coverage[call.Entry];
			if(stats.LastFrame != i + 1) {
				stats.Frames++;
				stats.TonalFrames += call.TonalWrites > 0;
				stats.LastFrame = static_cast<uint32_t>(i + 1);
			} else {
				stats.ExtraCalls++;
			}
			stats.Writes += call.ApuWrites;
		}
	}
	std::optional<Routine> best;
	std::tuple<uint32_t, uint32_t, uint32_t> score = {};
	for(const auto& [entry, stats] : coverage) {
		if(stats.Frames < MinAudioFrames || stats.TonalFrames < 4 || stats.ExtraCalls > stats.Frames / 2) {
			continue;
		}
		auto candidate = std::make_tuple(stats.TonalFrames, stats.Writes, stats.Frames - stats.ExtraCalls);
		if(candidate > score) {
			best = entry;
			score = candidate;
		}
	}
	return best;
}

void NesTurboAudioAnalysis::GetRamDependencies(const Frame& frame, const Call& call, RamAddresses& inputs, RamAddresses& changed)
{
	RamAddresses written;
	Ram initial, values;
	vector<size_t> touched;
	for(uint32_t i = call.BeginAccess; i < call.EndAccess; i++) {
		const Access& access = frame.Accesses[i];
		if(access.Type == AccessType::ReadRam) {
			size_t index = NesTurboAudioRam::InputIndex(access.Address);
			if(!written[index]) {
				inputs.set(index);
			}
		} else if(access.Type == AccessType::WriteRam) {
			size_t index = NesTurboAudioRam::InputIndex(access.Address);
			if(!written[index]) {
				written.set(index);
				initial[index] = access.Previous;
				touched.push_back(index);
			}
			values[index] = access.Value;
		}
	}
	for(size_t index : touched) {
		if(initial[index] != values[index]) {
			changed.set(index);
		}
	}
}

std::optional<NesTurboAudioAnalysis::Routine> NesTurboAudioAnalysis::FindBufferedUpdate(NesTurboAudioProfile& profile) const
{
	struct Coverage
	{
		size_t LastFrame = 0;
		uint32_t Frames = 0;
		uint32_t TonalFrames = 0;
		uint32_t LinkedBytes = 0;
	};
	using Block = std::pair<Routine, Routine>;
	std::set<Block> tonalBlocks;
	for(const Frame& frame : _frames) {
		for(const Call& block : frame.Blocks) {
			if(block.TonalWrites) {
				tonalBlocks.emplace(block.Entry, block.Stop);
			}
		}
	}

	std::map<std::pair<Block, Routine>, Coverage> coverage;
	for(size_t i = 1; i < _frames.size(); i++) {
		const Frame& frame = _frames[i];
		const Frame& previous = _frames[i - 1];
		if(frame.NewSegment || frame.Blocks.empty()) {
			continue;
		}

		// Identify the last write before this frame to each buffered byte.
		std::array<uint32_t, NesTurboAudioRam::RamSize> lastWrite = {};
		for(uint32_t j = 0; j < previous.Accesses.size(); j++) {
			const Access& access = previous.Accesses[j];
			if(access.Type == AccessType::WriteRam) {
				lastWrite[NesTurboAudioRam::InputIndex(access.Address)] = j + 1;
			}
		}
		std::map<Routine, const Call*> updates;
		for(const Call& call : frame.Calls) {
			auto [it, inserted] = updates.emplace(call.Entry, call.Safe ? &call : nullptr);
			if(!inserted) {
				it->second = nullptr;
			}
		}

		uint32_t cursor = 0;
		RamAddresses written;
		for(const Call& block : frame.Blocks) {
			Block bounds{ block.Entry, block.Stop };
			if(!tonalBlocks.count(bounds)) {
				continue;
			}
			RamAddresses read;
			vector<uint32_t> writers;
			for(; cursor < block.EndAccess; cursor++) {
				const Access& access = frame.Accesses[cursor];
				if(access.Type == AccessType::WriteRam) {
					written.set(NesTurboAudioRam::InputIndex(access.Address));
				} else if(cursor >= block.BeginAccess && access.Type == AccessType::ReadRam) {
					size_t index = NesTurboAudioRam::InputIndex(access.Address);
					if(!written[index] && !read[index] && lastWrite[index]) {
						writers.push_back(lastWrite[index]);
						read.set(index);
					}
				}
			}
			if(writers.empty()) {
				continue;
			}
			for(const Call& producer : previous.Calls) {
				auto next = updates.find(producer.Entry);
				if(!producer.Safe || producer.Entry == block.Entry ||
					next == updates.end() || !next->second || next->second->Cycle < block.EndCycle) {
					continue;
				}
				auto links = std::count_if(writers.begin(), writers.end(), [&](uint32_t write) {
					return write > producer.BeginAccess && write <= producer.EndAccess;
				});
				if(!links) {
					continue;
				}
				auto& stats = coverage[{ bounds, producer.Entry }];
				if(stats.LastFrame != i) {
					stats.LastFrame = i;
					stats.Frames++;
					stats.TonalFrames += block.TonalWrites > 0;
					stats.LinkedBytes += static_cast<uint32_t>(links);
				}
			}
		}
	}

	std::optional<Routine> update;
	std::tuple<uint32_t, uint32_t, uint32_t> score = {};
	for(const auto& [pair, stats] : coverage) {
		auto candidate = std::make_tuple(stats.TonalFrames, stats.Frames, stats.LinkedBytes);
		if(stats.Frames >= MinAudioFrames && stats.TonalFrames >= 4 && candidate > score) {
			profile.OutputBlock = NesTurboAudioProfile::InlineBlock{ pair.first.first, pair.first.second };
			update = pair.second;
			score = candidate;
		}
	}
	return update;
}

vector<const NesTurboAudioAnalysis::Call*> NesTurboAudioAnalysis::SelectCalls(const Frame& frame, const NesTurboAudioProfile& profile) const
{
	vector<const Call*> selected;
	uint16_t endCycle = 0;
	for(const Call& call : frame.Calls) {
		if(call.Cycle >= endCycle && (profile.IsUpdate(call.Entry) || std::binary_search(profile.Commands.begin(), profile.Commands.end(), call.Entry))) {
			selected.push_back(&call);
			endCycle = call.EndCycle;
		}
	}
	if(profile.OutputBlock) {
		for(const Call& block : frame.Blocks) {
			if(block.Entry == profile.OutputBlock->Start && block.Stop == profile.OutputBlock->End) {
				selected.push_back(&block);
			}
		}
		std::stable_sort(selected.begin(), selected.end(), [](const Call* a, const Call* b) {
			return a->Cycle < b->Cycle;
		});
	}
	return selected;
}

vector<NesTurboAudioAnalysis::Routine> NesTurboAudioAnalysis::FindCommands(const RamAddresses& owned, const NesTurboAudioProfile& profile, bool soundBankOnly) const
{
	std::set<Routine> ineligible;
	for(const Frame& frame : _frames) {
		auto updates = SelectCalls(frame, profile);
		for(const Call& call : frame.Calls) {
			if(!call.Safe || std::any_of(updates.begin(), updates.end(), [&](const Call* update) {
				// A delayed request can call the same command from inside the
				// update. Replay that invocation as part of the enclosing call.
				if((profile.AlternateUpdate || profile.IsVrc6()) && call.Cycle > update->Cycle && call.EndCycle <= update->EndCycle) return false;
				return call.Cycle < update->EndCycle && call.EndCycle > update->Cycle;
			})) {
				ineligible.insert(call.Entry);
			}
		}
	}

	std::set<Routine> commands;
	for(const Frame& frame : _frames) {
		uint16_t endCycle = 0;
		for(const Call& call : frame.Calls) {
			if((profile.AlternateUpdate || profile.IsVrc6()) && profile.IsUpdate(call.Entry)) {
				endCycle = std::max(endCycle, call.EndCycle);
				continue;
			}
			if(call.Cycle < endCycle || call.BeginAccess == call.EndAccess || ineligible.count(call.Entry)) {
				continue;
			}
			const bool inSoundBank = call.Entry.second / profile.PrgBankSize() == profile.EntryOffset / profile.PrgBankSize();
			if(!inSoundBank && (soundBankOnly || profile.IsVrc() ||
				(profile.Uses8kBanks() && !call.ApuWrites))) {
				// Avoid capturing an entire VRC bank-switch wrapper as a command.
				// Game routines in other 8 KiB banks can write to sound RAM as a
				// side effect. Forward their writes without replaying the caller.
				continue;
			}
			if(!call.ApuWrites) {
				RamAddresses inputs, changed;
				GetRamDependencies(frame, call, inputs, changed);
				if((owned & changed).none() || (!soundBankOnly && (changed & ~owned).count() > 32)) {
					continue;
				}
			}
			commands.insert(call.Entry);
			endCycle = call.EndCycle;
		}
	}
	return { commands.begin(), commands.end() };
}

void NesTurboAudioAnalysis::FindInputs(NesTurboAudioProfile& profile) const
{
	RamAddresses reads, owned, external, streamed;
	std::array<RamAddresses, 3> consecutive;
	uint32_t lastFrame = 0;
	for(const Frame& frame : _frames) {
		auto calls = SelectCalls(frame, profile);
		RamAddresses written, frameReads, frameExternal;
		size_t entry = 0;
		for(size_t i = 0; i < frame.Accesses.size(); i++) {
			while(entry < calls.size() && calls[entry]->EndAccess <= i) {
				++entry;
				written.reset();
			}
			const Access& access = frame.Accesses[i];
			if(access.Type != AccessType::WriteRam && access.Type != AccessType::ReadRam) {
				continue;
			}
			size_t address = NesTurboAudioRam::InputIndex(access.Address);
			bool inside = entry < calls.size() && calls[entry]->BeginAccess <= i;
			if(access.Type == AccessType::WriteRam) {
				if(!inside) {
					frameExternal.set(address);
				} else if(calls[entry]->Safe) {
					written.set(address);
					// A write can change and restore a byte in the same call.
					if(access.Previous != access.Value) {
						owned.set(address);
					}
				}
			} else if(inside && calls[entry]->Safe && !written[address]) {
				frameReads.set(address);
			}
		}
		// A write during initialization or a song request should be delivered
		// once. Only a continuing feed from the game needs a per-call snapshot.
		if(frame.NewSegment || frame.Number != lastFrame + 1) {
			consecutive = {};
		}
		const auto supplied = frameReads & frameExternal;
		for(size_t i = consecutive.size() - 1; i > 0; i--) {
			consecutive[i] = consecutive[i - 1] & supplied;
		}
		consecutive[0] = supplied;
		streamed |= consecutive.back();
		reads |= frameReads;
		external |= frameExternal;
		lastFrame = frame.Number;
	}
	auto inputs = reads & external;
	for(size_t index = 0; index < inputs.size(); index++) {
		if(inputs[index]) {
			uint16_t address = static_cast<uint16_t>(index < 0x800 ? index : 0x6000 + index - 0x800);
			(streamed[index] && !owned[index] ? profile.Inputs : profile.SharedRam).push_back(address);
		}
	}
}

NesTurboAudio::DriverEvent NesTurboAudioAnalysis::MakeDriverEvent(const Call& call, const NesTurboAudioProfile& profile,
	const Ram& gameRam)
{
	NesTurboAudio::DriverEvent event{ call.Entry.first };
	event.Cpu = call.Cpu;
	event.Stop = call.Stop;
	event.Periodic = event.Stop.first || profile.IsUpdate(call.Entry);
	if(!event.Stop.first) {
		event.Cpu.SP += 2;
	}
	event.Mapper = call.Mapper;
	event.Banks = call.Banks;
	event.Inputs.reserve(profile.Inputs.size());
	for(uint16_t address : profile.Inputs) {
		event.Inputs.push_back(gameRam[NesTurboAudioRam::InputIndex(address)]);
	}
	return event;
}

bool NesTurboAudioAnalysis::RestoreAudio(NesTurboAudio& audio, const Frame& frame) const
{
	auto& shadow = *audio._audioConsole;
	shadow.GetCpu()->GetState().CycleCount = frame.StartCycle;
	if(!audio.LoadAudioState(frame.Audio)) {
		return false;
	}
	std::copy_n(frame.StartRam.begin(), NesTurboAudioRam::InternalRamSize, shadow.GetMemoryManager()->GetInternalRam());
	if(auto* cartRam = NesTurboAudio::GetAudioWorkRam(audio._audioMapper.get())) {
		std::copy_n(frame.StartRam.begin() + NesTurboAudioRam::InternalRamSize,
			NesTurboAudioRam::CartRamSize, cartRam);
	}
	return true;
}

bool NesTurboAudioAnalysis::VerifyMelody(const NesTurboAudioProfile& profile, size_t previousFrames) const
{
	struct PlaybackFrame
	{
		const Frame* Source;
		vector<NesTurboAudio::DriverEvent> Events;
		bool StartsWithRequest = false;
	};
	struct PulseWrites
	{
		std::array<std::array<std::optional<uint8_t>, 3>, 2> Registers = {};
		std::array<bool, 2> Sweeping = {};
		void Write(uint16_t address, uint8_t value)
		{
			unsigned reg = address - 0x4000;
			if(reg >= 8 || reg % 4 == 0) {
				return;
			}
			unsigned pulse = reg / 4;
			Registers[pulse][reg % 4 - 1] = value;
			if(reg % 4 == 1) {
				Sweeping[pulse] = (value & 0x80) && (value & 7);
			}
		}
	};
	vector<PlaybackFrame> passage;
	RamAddresses inputs, shared;
	for(uint16_t address : profile.Inputs) {
		inputs.set(NesTurboAudioRam::InputIndex(address));
	}
	for(uint16_t address : profile.SharedRam) {
		shared.set(NesTurboAudioRam::InputIndex(address));
	}
	using Notes = std::array<uint16_t, 6>;
	const auto notes = [](const NesTurboAudio::Channels& channels) {
		Notes result = {};
		for(size_t i = 0; i < result.size(); i++) {
			uint16_t tone = channels[i < 3 ? i : i + 2]; // Skip noise and DMC.
			uint16_t period = tone & 0x3FFF;
			if((tone & 0xC000) == 0xC000 && period >= (i >= 3 ? 1u : i == 2 ? 2u : 8u)) {
				result[i] = period;
			}
		}
		return result;
	};
	const auto checkPassage = [&]() {
		const size_t minPassageFrames = !passage.empty() && passage.front().StartsWithRequest ? 12 : 24;
		if(passage.size() < minPassageFrames) {
			return true;
		}
		for(size_t stride : { 2u, 3u, 4u }) {
			NesTurboAudio audio(_console, profile);
			if(!audio.StartAudio(false) || !RestoreAudio(audio, *passage.front().Source)) {
				return false;
			}
			vector<Notes> expected, observed;
			vector<PulseWrites> expectedWrites, observedWrites;
			vector<NesTurboAudio::TimedApuAccess> writes;
			auto start = audio._audioConsole->GetApu()->GetState();
			PulseWrites nativePulse, replayPulse;
			nativePulse.Sweeping = replayPulse.Sweeping = { start.Square1.SweepEnabled && start.Square1.SweepShift,
				start.Square2.SweepEnabled && start.Square2.SweepShift };
			if(profile.Uses8kBanks()) {
				audio._timedApuAccesses = &writes;
			}
			// A request made immediately after the first update must not be moved
			// ahead of it by grouping the first few game frames together.
			const size_t first = profile.IsVrc() && passage.front().StartsWithRequest ? 0 : stride - 1;
			for(size_t i = first; i < passage.size(); i += stride) {
				if(IsCancelled()) {
					return false;
				}
				if(profile.Uses8kBanks()) {
					// Requests keep their place relative to the periodic update
					// within this group, just as they do during live playback.
					for(size_t frame = i >= stride ? i + 1 - stride : 0; frame <= i; ++frame) {
						for(const auto& event : passage[frame].Events) {
							if(!audio.QueueDriverEvent(event)) {
								return false;
							}
						}
					}
				} else {
					audio._driverEvents = passage[i].Events;
				}
				writes.clear();
				audio._verificationStart = audio._audioConsole->GetMasterClock();
				if(!audio.RenderDriverFrame(false)) {
					return false;
				}
				if(profile.Uses8kBanks()) {
					nativePulse.Registers = replayPulse.Registers = {};
					for(const auto& access : passage[expected.size()].Source->Accesses) {
						if(access.Type == AccessType::WriteApu) {
							nativePulse.Write(access.Address, access.Value);
						}
					}
					for(const auto& access : writes) {
						if(!access.Read) {
							replayPulse.Write(access.Address, access.Value);
						}
					}
					expectedWrites.push_back(nativePulse);
					observedWrites.push_back(replayPulse);
				}
				expected.push_back(notes(passage[expected.size()].Source->Channels));
				observed.push_back(notes(NesTurboAudio::GetChannels(*audio._audioConsole)));
			}
			for(size_t i = 0; i < expected.size(); i++) {
				for(size_t channel = 0; channel < expected[i].size(); channel++) {
					if(profile.Uses8kBanks() && channel < 2 && (expectedWrites[i].Sweeping[channel] || observedWrites[i].Sweeping[channel])) {
						// Hardware sweep can advance between the timer write and the end
						// of the frame. Match the programmed sweep and timer instead.
						const auto matchesWrites = [&](const vector<PulseWrites>& sequence, const PulseWrites& pulse) {
							const auto matches = [&](size_t f) {
								return sequence[f].Registers[channel] == pulse.Registers[channel] &&
									sequence[f].Sweeping[channel] == pulse.Sweeping[channel];
							};
							return matches(i) || (i > 0 && matches(i - 1)) || (i + 1 < sequence.size() && matches(i + 1));
						};
						if(!matchesWrites(expectedWrites, observedWrites[i]) || !matchesWrites(observedWrites, expectedWrites[i])) {
							MessageManager::Log("[Turbo audio] Pulse sweep or timer writes differ at " + std::to_string(stride) +
								"x near recorded frame " + std::to_string(passage[i].Source->Number));
							return false;
						}
						continue;
					}
					// APU envelope/length counters and the placement of writes
					// can move a note boundary by one audio frame.
					const auto matchesNearby = [&](const vector<Notes>& sequence, uint16_t note) {
						return sequence[i][channel] == note ||
							(i > 0 && sequence[i - 1][channel] == note) ||
							(i + 1 < sequence.size() && sequence[i + 1][channel] == note);
					};
					if(!matchesNearby(expected, observed[i][channel]) || !matchesNearby(observed, expected[i][channel])) {
						const char* context = passage.front().StartsWithRequest ? "Sound after request differs at " : "Melody differs at ";
						MessageManager::Log("[Turbo audio] " + string(context) + std::to_string(stride) +
							"x on channel " + std::to_string(channel + 1) + " near recorded frame " +
							std::to_string(passage[i].Source->Number) + " (expected " +
							std::to_string(expected[i][channel]) + ", replayed " + std::to_string(observed[i][channel]) + ")");
						return false;
					}
				}
			}
		}
		return true;
	};
	const Routine update{ profile.Entry, profile.EntryOffset };
	for(size_t f = previousFrames; f < _frames.size(); f++) {
		if(IsCancelled()) {
			return false;
		}
		const Frame& frame = _frames[f];
		const auto calls = SelectCalls(frame, profile);
		bool expectedCalls = calls.size() == (profile.OutputBlock ? 2u : 1u) &&
			calls.back()->Entry == update && !calls.back()->Stop.first &&
			(!profile.OutputBlock || calls.front()->Stop == profile.OutputBlock->End);
		if(profile.Uses8kBanks() && !profile.OutputBlock) {
			expectedCalls = std::count_if(calls.begin(), calls.end(), [&](const Call* call) {
				return profile.IsUpdate(call->Entry);
			}) == 1;
		}
		bool steady = expectedCalls && std::all_of(calls.begin(), calls.end(), [](const Call* call) { return call->Safe; });
		PlaybackFrame playback{ &frame, {} };
		if(steady) {
			Ram gameRam = frame.StartRam;
			size_t entry = 0, coveredEnd = 0;
			for(size_t i = 0; i < frame.Accesses.size(); i++) {
				while(entry < calls.size() && calls[entry]->BeginAccess == i) {
					auto event = MakeDriverEvent(*calls[entry], profile, gameRam);
					playback.StartsWithRequest |= !event.Periodic;
					playback.Events.push_back(std::move(event));
					coveredEnd = calls[entry++]->EndAccess;
				}
				const Access& access = frame.Accesses[i];
				if(access.Type == AccessType::WriteRam) {
					size_t address = NesTurboAudioRam::InputIndex(access.Address);
					if(i >= coveredEnd && (shared[address] || (inputs[address] && access.Previous != access.Value))) {
						if(profile.Uses8kBanks()) {
							playback.StartsWithRequest = true;
							if(shared[address]) {
								playback.Events.push_back({ access.Address, access.Value });
							}
						} else {
							steady = false;
						}
					}
					gameRam[address] = access.Value;
				} else if(access.Type == AccessType::WriteApu) {
					if(!profile.IsVrc6() && access.Address == 0x4015 && (access.Value & 0x10)) {
						steady = false;
					} else if(i >= coveredEnd) {
						steady = profile.Uses8kBanks() && std::binary_search(profile.DirectWrites.begin(), profile.DirectWrites.end(),
							Routine{ access.Address, access.PrgOffset });
						if(steady) {
							playback.StartsWithRequest = true;
							playback.Events.push_back({ access.Address, access.Value });
						}
					}
				} else if(access.Type == AccessType::Unsupported || (!profile.IsVrc6() &&
					(access.Type == AccessType::DmcActive || access.Type == AccessType::DmcRead))) {
					steady = false;
				}
				if(!steady) {
					break;
				}
			}
			steady &= entry == calls.size();
		}
		// A requested effect can replace one BGM channel for many updates.
		// Keep its entire following passage aligned to the triggering write.
		if(!steady || frame.NewSegment || playback.StartsWithRequest ||
			(!passage.empty() && frame.Number != passage.back().Source->Number + 1)) {
			if(!checkPassage()) {
				return false;
			}
			passage.clear();
		}
		if(steady && (!passage.empty() || !frame.Audio.empty())) {
			passage.push_back(std::move(playback));
		}
	}
	return checkPassage();
}

bool NesTurboAudioAnalysis::Verify(NesTurboAudioProfile& profile, size_t previousFrames, Verification& result) const
{
	NesTurboAudio audio(_console, profile);
	if(!audio.StartAudio(false)) {
		MessageManager::Log("[Turbo audio] Could not start the isolated replay");
		return false;
	}
	auto* shadow = audio._audioConsole.get();
	auto* cpu = shadow->GetCpu();
	vector<NesTurboAudio::TimedApuAccess> observed, expected;
	audio._timedApuAccesses = &observed;
	vector<NesTurboAudio::DmcRead> dmcObserved, dmcExpected;
	audio._dmcReads = &dmcObserved;
	constexpr uint16_t jsrCycles = 6;
	// The live game and isolated driver can halt on different reads.
	// Allow a DMA halt in addition to the normal instruction alignment.
	const int cycleTolerance = profile.DmcPrgBank ? 7 : 3;
	std::set<NesTurboAudioProfile::PrgBanks> banks;
	std::set<Routine> writers;
	bool nextSegment = true;
	uint32_t updates = 0;
	uint32_t pairedFrames = 0;
	bool verifiedDmc = false;
	// An isolated CPU can stall for DMA on the other side of a video frame
	// boundary. Carry at most one byte, and compare its address and value
	// before accepting the next frame. Never carry across a new snapshot.
	vector<NesTurboAudio::DmcRead> pendingExpected, pendingObserved;

	profile.VerifiedFrames = 0;
	profile.VerifiedSegments = 0;
	result = {};
	for(size_t frameIndex = 0; frameIndex < _frames.size(); frameIndex++) {
		if(IsCancelled()) {
			return false;
		}
		const Frame& frame = _frames[frameIndex];
		bool previous = frameIndex < previousFrames;
		auto calls = SelectCalls(frame, profile);
		if(std::any_of(calls.begin(), calls.end(), [](const Call* call) { return !call->Safe; }) ||
			std::any_of(frame.Accesses.begin(), frame.Accesses.end(), [&](const Access& access) {
				const bool dmc = access.Type == AccessType::DmcActive || access.Type == AccessType::DmcRead ||
					(access.Type == AccessType::WriteApu && access.Address == 0x4015 && (access.Value & 0x10));
				const bool unsupportedMode = access.Type == AccessType::WriteApu && access.Address == 0x4010 && (access.Value & 0xC0);
				return access.Type == AccessType::Unsupported || (profile.DmcPrgBank ? unsupportedMode : dmc);
			})) {
			if(previous) {
				MessageManager::Log("[Turbo audio] Previously verified frame " + std::to_string(frame.Number) +
					" cannot run with this configuration");
				return false;
			}
			nextSegment = true;
			continue;
		}

		if(nextSegment || frame.NewSegment) {
			if(!pendingExpected.empty() || !pendingObserved.empty()) return false;
			profile.VerifiedSegments++;
			nextSegment = false;
			if(!RestoreAudio(audio, frame)) {
				return false;
			}
		}

		auto error = [&](const string& details) {
			MessageManager::Log("[Turbo audio] Segment " + std::to_string(profile.VerifiedSegments) +
				(previous ? " (previous)" : " (new)") + ", game frame " +
				std::to_string(frame.Number) + ": " + details);
			return false;
		};

		observed.clear();
		expected.clear();
		dmcObserved.clear();
		dmcExpected.clear();
		const bool hadPendingByte = !pendingExpected.empty() || !pendingObserved.empty();
		pendingExpected.swap(dmcExpected);
		pendingObserved.swap(dmcObserved);
		audio._unsupportedAccess = false;
		audio._verificationStart = cpu->GetCycleCount();
		auto advance = [&](uint16_t target) {
			uint64_t elapsed = cpu->GetCycleCount() - audio._verificationStart;
			if(elapsed < target) {
				audio.RunAudioIdle(static_cast<uint32_t>(target - elapsed));
			}
		};

		bool replayedOutput = false;
		bool replayedUpdate = false;
		Ram gameRam = frame.StartRam;
		size_t entry = 0;
		uint32_t coveredEnd = 0;
		for(size_t i = 0; i <= frame.Accesses.size(); i++) {
			while(entry < calls.size() && calls[entry]->BeginAccess == i) {
				const Call& call = *calls[entry++];
				auto event = MakeDriverEvent(call, profile, gameRam);
				uint16_t entryCycles = event.Stop.first ? 1 : jsrCycles;
				advance(call.Cycle > entryCycles ? call.Cycle - entryCycles : 0);
				audio._verificationDelays.clear();
				if(profile.IsVrc6()) {
					for(size_t j = i; j < call.EndAccess; ++j) {
						const auto& access = frame.Accesses[j];
						if(access.Type == AccessType::InterruptDelay) {
							if(access.Cycle <= access.PrgOffset) return false;
							audio._verificationDelays.push_back({ access.Address,
								uint16_t(access.Cycle - access.PrgOffset - 1), uint16_t(access.PrgOffset) });
						}
					}
				}
				if(!audio.ExecuteDriverEvent(event, profile.IsVrc6() ? NesTurboAudio::Vrc6RoutineCycles : NesTurboAudio::MaxRoutineCycles)) {
					return error("could not replay routine $" + HexUtilities::ToHex(event.Address, true));
				}
				if(_mapper) {
					banks.insert(call.Banks);
				}
				if(event.Stop.first) {
					replayedOutput = true;
				} else if(profile.IsUpdate(call.Entry)) {
					updates += !previous;
					replayedUpdate |= replayedOutput;
				} else {
					result.Commands.insert(call.Entry);
				}
				coveredEnd = call.EndAccess;
			}
			if(i == frame.Accesses.size()) {
				break;
			}
			const Access& access = frame.Accesses[i];
			if(access.Type == AccessType::ReadRam && i < coveredEnd) {
				result.Reads.set(NesTurboAudioRam::InputIndex(access.Address));
			} else if(access.Type == AccessType::WriteRam) {
				size_t address = NesTurboAudioRam::InputIndex(access.Address);
				gameRam[address] = access.Value;
				if(i >= coveredEnd && std::binary_search(profile.SharedRam.begin(), profile.SharedRam.end(), access.Address)) {
					result.SharedWrites.set(address);
					advance(access.Cycle);
					if(!audio.ExecuteDriverEvent({ access.Address, access.Value })) {
						return error("invalid cartridge RAM input");
					}
				}
			} else if(access.Type == AccessType::ReadApuStatus && i < coveredEnd) {
				// The runtime replays reads made by the selected audio routines.
				// Compare the status they see without injecting reads from game code.
				expected.push_back({ access.Cycle, access.Address, access.Value, true,
					static_cast<uint8_t>(((profile.DmcPrgBank || profile.Uses8kBanks()) && access.Previous) ? access.Previous : 0xDF) });
			} else if(access.Type == AccessType::MapperWrite && i < coveredEnd) {
				expected.push_back({ access.Cycle, access.Address, access.Value });
			} else if(access.Type == AccessType::DmcRead) {
				dmcExpected.push_back({ access.PrgOffset, access.Value });
			} else if(access.Type == AccessType::WriteApu) {
				auto mask = static_cast<uint8_t>(profile.Uses8kBanks() && access.Address == 0x4015 ? 0x1F : 0xFF);
				expected.push_back({ access.Cycle, access.Address, access.Value, false, mask });
				if(i >= coveredEnd) {
					if(access.PrgOffset == UINT32_MAX) {
						return error("APU write from unmapped program code");
					}
					writers.emplace(access.Address, access.PrgOffset);
					advance(access.Cycle);
					shadow->GetMemoryManager()->Write(access.Address, access.Value, MemoryOperationType::Write);
				}
			}
		}

		size_t index = 0;
		// APU status bit 5 comes from the CPU open bus, which differs outside the isolated driver.
		while(index < expected.size() && index < observed.size() &&
			expected[index].Address == observed[index].Address && expected[index].Read == observed[index].Read &&
			((expected[index].Value ^ observed[index].Value) & expected[index].CompareMask) == 0 &&
			std::abs(int(expected[index].Cycle) - observed[index].Cycle) <= cycleTolerance) {
			index++;
		}
		if(index != expected.size() || index != observed.size()) {
			const auto describe = [&](const vector<NesTurboAudio::TimedApuAccess>& accesses) {
				if(index == accesses.size()) {
					return string("none");
				}
				const auto& access = accesses[index];
				return string(access.Read ? "read $" : "write $") + HexUtilities::ToHex(access.Address, true) +
					"=$" + HexUtilities::ToHex(access.Value, true) + " at CPU cycle " + std::to_string(access.Cycle);
			};
			return error("APU access differs, expected " + describe(expected) + ", replayed " + describe(observed));
		}
		if(cpu->GetCycleCount() - audio._verificationStart > frame.Cycles) {
			return error("audio execution exceeded the recorded frame");
		}
		advance(frame.Cycles);
		shadow->GetApu()->EndFrame();
		shadow->GetSoundMixer()->DiscardBufferedAudio();
		if(audio._unsupportedAccess) {
			return error("unsupported DMC access");
		}
		auto channels = NesTurboAudio::GetChannels(*shadow);
		if(profile.IsVrc() && profile.DmcPrgBank && !hadPendingByte) {
			// The byte-count discrepancy must be exactly the opposite of
			// the difference in the two DMC remaining-length counters.
			if(dmcExpected.size() == dmcObserved.size() + 1 && channels[4] == frame.Channels[4] + 1) {
				pendingExpected.push_back(dmcExpected.back());
				dmcExpected.pop_back();
				channels[4]--;
			} else if(dmcObserved.size() == dmcExpected.size() + 1 && channels[4] + 1 == frame.Channels[4]) {
				pendingObserved.push_back(dmcObserved.back());
				dmcObserved.pop_back();
				channels[4]++;
			}
		}
		if(dmcExpected != dmcObserved) {
			const auto [recorded, replayed] = std::mismatch(dmcExpected.begin(), dmcExpected.end(),
				dmcObserved.begin(), dmcObserved.end());
			auto read = [](const auto& it, const auto& end) {
				return it == end ? string("none") : "$" + HexUtilities::ToHex(it->PrgOffset, true) +
					"=$" + HexUtilities::ToHex(it->Value, true);
			};
			return error("DMC sample differs, recorded " + read(recorded, dmcExpected.end()) +
				", replayed " + read(replayed, dmcObserved.end()));
		}
		verifiedDmc |= !dmcObserved.empty();
		if(channels != frame.Channels) {
			return error("APU channel state differs at end of frame");
		}
		profile.VerifiedFrames++;
		pairedFrames += replayedUpdate && !previous;
		if(!previous) {
			result.AddedFrames.push_back(frameIndex);
		}
	}
	profile.Banks.assign(banks.begin(), banks.end());
	profile.DirectWrites.assign(writers.begin(), writers.end());
	return pendingExpected.empty() && pendingObserved.empty() && updates >= MinAudioFrames && (!profile.OutputBlock || pairedFrames >= MinAudioFrames) &&
		(!profile.DmcPrgBank || verifiedDmc) &&
		banks.size() <= NesTurboAudioProfile::MaxBankConfigurations &&
		writers.size() <= NesTurboAudioProfile::MaxDirectWrites;
}

TurboAudioResult NesTurboAudioAnalysis::Finish(NesTurboAudioProfile& profile, const NesTurboAudioProfile* previous,
	const std::function<bool(const NesTurboAudioProfile&)>& validatePlayback, unique_ptr<NesTurboAudioEvidence>& stagedEvidence)
{
	if(IsCancelled() || _frames.size() < MinAudioFrames) {
		return TurboAudioResult::InsufficientTrace;
	}
	if(previous && (!previous->Analyzed() || previous->ProgramHash != _programHash)) {
		return TurboAudioResult::LegacyCoverageRequired;
	}

	NesTurboAudioProfile base;
	base.Mapper = NesTurboAudio::MapperKind(_mapper);
	std::optional<uint32_t> sampleBank;
	if(previous && previous->DmcPrgBank) {
		sampleBank = previous->DmcPrgBank;
	} else if(base.Mapper != NesAudioMapper::Mmc3) {
		sampleBank = FindDmcPrgBank();
		if((base.Mapper == NesAudioMapper::Vrc4 || base.IsVrc6()) && sampleBank &&
			*sampleBank + (base.IsVrc6() ? 0x2000 : 0x4000) != _console.GetEmulator()->GetMemory(MemoryType::NesPrgRom).Size) {
			sampleBank.reset();
		}
	}
	base.Driver = NesTurboAudioDriver::Analyzed;
	base.ProgramHash = _programHash;
	if(_mapper) {
		base.Banks.push_back(NesTurboAudio::GetPrgBanks(*_mapper));
	}

	size_t previousFrames = 0;
	if(previous) {
		base.Entry = previous->Entry;
		base.EntryOffset = previous->EntryOffset;
		base.AlternateUpdate = previous->AlternateUpdate;
		base.OutputBlock = previous->OutputBlock;
		vector<Frame> history;
		TurboAudioResult loaded = LoadEvidence(*previous, history);
		if(IsCancelled()) {
			return TurboAudioResult::InsufficientTrace;
		}
		if(loaded != TurboAudioResult::Registered) {
			MessageManager::Log("[Turbo audio] Could not use the existing recording history");
			return loaded;
		}
		previousFrames = history.size();
		if(previousFrames) {
			history.reserve(previousFrames + _frames.size());
			history.insert(history.end(), std::make_move_iterator(_frames.begin()), std::make_move_iterator(_frames.end()));
			_frames = std::move(history);
		}
	} else {
		std::optional<Routine> update;
		if(base.Mapper == NesAudioMapper::Vrc4) update = FindSplitUpdate(base);
		if(!update) update = FindUpdate();
		if(!update) {
			update = FindBufferedUpdate(base);
		}
		if(!update) {
			MessageManager::Log("[Turbo audio] No recurring audio update found in " + std::to_string(_frames.size()) + " recorded frames");
			return TurboAudioResult::InsufficientTrace;
		}
		base.Entry = update->first;
		base.EntryOffset = update->second;
	}
	if(base.IsVrc6()) {
		// A long update can straddle the video frame boundary. Neither
		// half is an independent command or a source of game RAM inputs.
		bool continuation = false;
		size_t keep = previousFrames;
		for(size_t i = previousFrames; i < _frames.size(); ++i) {
			auto& frame = _frames[i];
			bool partial = std::any_of(frame.Calls.begin(), frame.Calls.end(), [&](const Call& call) {
				return base.IsUpdate(call.Entry) && !call.EndCycle;
			});
			bool discard = partial || (continuation && !frame.NewSegment);
			continuation = partial;
			if(discard) continue;
			if(i > keep) {
				frame.NewSegment |= keep == previousFrames || _frames[keep - 1].Number + 1 != frame.Number;
				_frames[keep] = std::move(frame);
			}
			++keep;
		}
		if(keep == previousFrames) return TurboAudioResult::InsufficientTrace;
		_frames.resize(keep);
	}
	_frames[previousFrames].NewSegment = true;

	if(base.OutputBlock) {
		const auto& [start, stop] = *base.OutputBlock;
		MessageManager::Log("[Turbo audio] Buffered APU output $" + HexUtilities::ToHex(start.first, true) +
			" to $" + HexUtilities::ToHex(stop.first, true));
	}

	Verification verified;
	auto verify = [&]() {
		profile.DmcPrgBank = sampleBank;
		return Verify(profile, previousFrames, verified) && VerifyMelody(profile, previousFrames) &&
			validatePlayback(profile);
	};
	bool protectLegacy = previous && (previous->ProtectLegacy || previous->Evidence.empty());
	bool verifiedProfile = false;
	if(protectLegacy) {
		// Bootstrap an imported profile by verifying its current behavior first.
		// Retain its original runtime configuration while the old coverage is being rebuilt.
		profile = *previous;
		if(!Verify(profile, previousFrames, verified) ||
			!std::includes(previous->Banks.begin(), previous->Banks.end(), profile.Banks.begin(), profile.Banks.end()) ||
			!std::includes(previous->DirectWrites.begin(), previous->DirectWrites.end(), profile.DirectWrites.begin(), profile.DirectWrites.end())) {
			return TurboAudioResult::LegacyCoverageRequired;
		}
		auto coversRam = [](const vector<uint16_t>& addresses, const RamAddresses& observed) {
			return std::all_of(addresses.begin(), addresses.end(), [&](uint16_t address) {
				return observed[NesTurboAudioRam::InputIndex(address)];
			});
		};
		protectLegacy = profile.Banks != previous->Banks || profile.DirectWrites != previous->DirectWrites ||
			!std::includes(verified.Commands.begin(), verified.Commands.end(), previous->Commands.begin(), previous->Commands.end()) ||
			!coversRam(previous->Inputs, verified.Reads) || !coversRam(previous->SharedRam, verified.SharedWrites);
		profile.Banks = previous->Banks;
		profile.DirectWrites = previous->DirectWrites;
		verifiedProfile = VerifyMelody(profile, previousFrames) && validatePlayback(profile);
		if(!verifiedProfile) {
			return TurboAudioResult::LegacyCoverageRequired;
		}
	} else if(previous) {
		profile = *previous;
		// Prefer a newly observed VRC command to treating all its writes as
		// external effects. Keep it only if the combined history still verifies.
		if(profile.IsVrc()) {
			auto candidates = FindCommands({}, base, true);
			for(const auto& call : candidates) {
				auto pos = std::lower_bound(profile.Commands.begin(), profile.Commands.end(), call);
				if(pos == profile.Commands.end() || *pos != call) profile.Commands.insert(pos, call);
			}
		}
		// Reclassify across all recorded scenes before reusing the old settings.
		profile.Inputs.clear();
		profile.SharedRam.clear();
		FindInputs(profile);
		if(profile.Commands.size() <= NesTurboAudioProfile::MaxCommands &&
			profile.Inputs.size() <= NesTurboAudioProfile::MaxInputs &&
			profile.SharedRam.size() <= NesTurboAudioProfile::MaxInputs &&
			(profile.Commands != previous->Commands || profile.Inputs != previous->Inputs || profile.SharedRam != previous->SharedRam)) {
			verifiedProfile = verify();
		}
		if(!verifiedProfile) {
			profile = *previous;
			verifiedProfile = verify();
		}
	}
	if(!verifiedProfile) {
		RamAddresses reads, changed;
		for(const Frame& frame : _frames) {
			for(const Call* call : SelectCalls(frame, base)) {
				if(call->Safe) {
					GetRamDependencies(frame, *call, reads, changed);
				}
			}
		}
		auto buildAndVerify = [&](bool soundBankOnly) {
			profile = base;
			profile.Commands = FindCommands(soundBankOnly ? reads : reads & changed, profile, soundBankOnly);
			FindInputs(profile);
			MessageManager::Log("[Turbo audio] Update $" + HexUtilities::ToHex(profile.Entry, true) +
				", commands " + std::to_string(profile.Commands.size()) + ", inputs " + std::to_string(profile.Inputs.size()) +
				", shared RAM " + std::to_string(profile.SharedRam.size()));
			if(profile.Commands.size() > NesTurboAudioProfile::MaxCommands || profile.Inputs.size() > NesTurboAudioProfile::MaxInputs ||
				profile.SharedRam.size() > NesTurboAudioProfile::MaxInputs) {
				MessageManager::Log("[Turbo audio] The recording exceeds the supported number of audio routines or RAM inputs");
				return false;
			}
			return verify();
		};
		auto build = [&]() { return (_mapper && buildAndVerify(true)) || buildAndVerify(false); };
		if(!build()) {
			if(!sampleBank || (previous && previous->DmcPrgBank)) {
				return TurboAudioResult::VerificationFailed;
			}
			sampleBank.reset();
			if(!build()) {
				return TurboAudioResult::VerificationFailed;
			}
		}
	}

	if(IsCancelled()) {
		return TurboAudioResult::InsufficientTrace;
	}
	auto evidence = SaveEvidence(verified.AddedFrames);
	if(!evidence) {
		return TurboAudioResult::SaveFailed;
	}
	if(previous) {
		profile.Evidence = previous->Evidence;
	}
	if(std::find(profile.Evidence.begin(), profile.Evidence.end(), evidence->Hash) != profile.Evidence.end()) {
		if(!previous) {
			return TurboAudioResult::AlreadyRegistered;
		}
		// A fresh verification can update playback or coverage for a recording
		// that is already in the archive.
		evidence.reset();
		profile.VerifiedFrames = previous->VerifiedFrames;
		profile.VerifiedSegments = previous->VerifiedSegments;
	} else {
		profile.Evidence.push_back(evidence->Hash);
	}
	profile.ProtectLegacy = protectLegacy;
	profile.EvidenceInvalid = false;
	MessageManager::Log("[Turbo audio] Verified " + std::to_string(profile.VerifiedFrames) + " of " +
		std::to_string(_frames.size()) + " recorded frames in " + std::to_string(profile.VerifiedSegments) + " segments");
	stagedEvidence = std::move(evidence);
	return previous ? TurboAudioResult::Extended : TurboAudioResult::Registered;
}
