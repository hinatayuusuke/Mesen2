#pragma once
#include <array>
#include "NES/INesMemoryHandler.h"

class NesConsole;
struct RomData;

class SmbTurboAudio final : private INesMemoryHandler
{
public:
	~SmbTurboAudio();

	static unique_ptr<SmbTurboAudio> Create(NesConsole& console, RomData& romData);
	uint16_t GetSoundCallAddress() const;
	bool IsActive() const { return _audioConsole != nullptr; }
	void BeginFrame();
	void CaptureSoundRequests();
	void EndFrame();
	void Reset();

private:
	struct RomProfile;

	static constexpr uint32_t ProgramSize = 0x8000;
	static constexpr uint16_t CallStubAddress = 0x5000;
	static constexpr uint16_t CallReturnAddress = CallStubAddress + 3;
	static constexpr uint16_t ModeAddress = 0x0770;
	static constexpr uint16_t RequestsAddress = 0x00FA;
	static constexpr uint32_t InternalRamSize = 0x800;

	enum Request : size_t { Pause, AreaMusic, EventMusic, Noise, Square2, Square1, RequestCount };

	NesConsole& _console;
	const RomProfile& _profile;
	std::array<uint8_t, ProgramSize> _program = {};
	unique_ptr<NesConsole> _audioConsole;
	std::array<uint8_t, RequestCount> _requests = {};
	double _audioFrameProgress = 0.0;
	uint32_t _frameSpeed = 0;
	uint8_t _gameMode = 0;
	bool _invalidProgram = false;
	bool _longAudioFrame = false;

	SmbTurboAudio(NesConsole& console, const RomProfile& profile);
	bool StartAudio();
	bool RenderAudioFrame();
	void GetMemoryRanges(MemoryRanges& ranges) override;
	uint8_t ReadRam(uint16_t address) override;
	void WriteRam(uint16_t address, uint8_t value) override {}
};
