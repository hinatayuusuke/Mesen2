#include "pch.h"
#include "GBA/Debugger/DummyGbaCpu.h"

#define DUMMYCPU
#define GbaCpu DummyGbaCpu
#include "GBA/GbaCpu.cpp"
#include "GBA/GbaCpu.Arm.cpp"
#include "GBA/GbaCpu.Thumb.cpp"
#undef GbaCpu
#undef DUMMYCPU

void DummyGbaCpu::SetDummyState(GbaCpuState& state)
{
	_memOpCounter = 0;
	_state = state;
}

uint32_t DummyGbaCpu::GetOperationCount()
{
	return _memOpCounter;
}

void DummyGbaCpu::LogMemoryOperation(uint32_t addr, uint32_t value, GbaAccessModeVal mode, MemoryOperationType type)
{
	_memOperations[_memOpCounter] = {
		addr,
		(int32_t)value,
		type,
		MemoryType::GbaMemory
	};
	_memAccessMode[_memOpCounter] = mode;
	_memOpCounter++;
}

MemoryOperationInfo DummyGbaCpu::GetOperationInfo(uint32_t index)
{
	return _memOperations[index];
}

GbaAccessModeVal DummyGbaCpu::GetOperationMode(uint32_t index)
{
	return _memAccessMode[index];
}

uint32_t DummyGbaCpu::PrivateRead(GbaAccessModeVal mode, uint32_t addr, bool code)
{
	uint32_t value = _memoryManager->DebugCpuRead(mode, addr);
	LogMemoryOperation(addr, value, mode, code ? MemoryOperationType::ExecOpCode : MemoryOperationType::Read);
	return value;
}

void DummyGbaCpu::PrivateWrite(GbaAccessModeVal mode, uint32_t addr, uint32_t value)
{
	LogMemoryOperation(addr, value, mode, MemoryOperationType::Write);
}

void DummyGbaCpu::StartRoutine(const GbaCpuState& state)
{
	_state = state;
	_ldmGlitch = 0;
}

void DummyGbaCpu::StepRoutine()
{
	// MidiKey2Freq is used by some sequencers for each new note.
	// Only the isolated audio runner takes this exception. Ordinary
	// debugger probes continue to skip software interrupts.
	if(_state.CPSR.Thumb && _state.Pipeline.Execute.OpCode == 0xDF1F) {
		EnterException(GbaCpuMode::Supervisor, GbaCpuVector::SoftwareIrq);
	} else if(_state.CPSR.Thumb || CheckConditions(_state.Pipeline.Execute.OpCode >> 28)) {
		Exec<false, false>();
	}
	if(_state.Pipeline.ReloadRequested) ReloadPipeline();
	ProcessPipeline();
}
