#pragma once
#include <array>
#include "NES/INesMemoryHandler.h"

class NesConsole;
struct RomData;

class SmbFdsTurboAudio final : private INesMemoryHandler
{
public:
	static constexpr uint16_t SoundCallAddress = 0x60EA;

	explicit SmbFdsTurboAudio(NesConsole& console);
	~SmbFdsTurboAudio();

	static bool Supports(RomData& romData);
	bool IsActive() const { return _audioConsole != nullptr; }
	void BeginFrame();
	void CaptureSoundRequests();
	void EndFrame();
	void Reset();

private:
	static constexpr uint16_t ProgramStart = 0x6000;
	static constexpr uint16_t ProgramEnd = 0xDFFF;
	static constexpr uint16_t SoundRoutineAddress = 0xD2D0;
	static constexpr uint16_t CallStubAddress = 0x5000;
	static constexpr uint16_t CallReturnAddress = CallStubAddress + 3;
	static constexpr uint16_t ModeAddress = 0x0770;
	static constexpr uint16_t RequestsAddress = 0x00FA;
	static constexpr uint32_t InternalRamSize = 0x800;

	enum Request : size_t { Pause, AreaMusic, EventMusic, Noise, Square2, Square1, RequestCount };

	NesConsole& _console;
	std::array<uint8_t, ProgramEnd - ProgramStart + 1> _program = {};
	unique_ptr<NesConsole> _audioConsole;
	std::array<uint8_t, RequestCount> _requests = {};
	uint8_t _gameMode = 0;
	bool _eligible = false;
	bool _invalidProgram = false;
	bool _waitingForSecondFrame = false;
	bool _longAudioFrame = false;

	bool StartAudio();
	bool RenderAudioFrame();
	void GetMemoryRanges(MemoryRanges& ranges) override;
	uint8_t ReadRam(uint16_t address) override;
	void WriteRam(uint16_t address, uint8_t value) override {}
};
