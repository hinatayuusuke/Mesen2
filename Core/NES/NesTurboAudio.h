#pragma once
#include <array>
#include "NES/NesMemoryManager.h"
#include "NES/NesTurboAudioProfile.h"

class NesConsole;
struct RomData;

struct NesTurboAudioFrame
{
	std::array<uint8_t, 0x800> Ram;
	NesCpuState Cpu;
	vector<uint32_t> Writes;
};

class NesTurboAudio final : private INesMemoryHandler, private INesAudioTrace
{
public:
	~NesTurboAudio();

	static unique_ptr<NesTurboAudio> Create(NesConsole& console, RomData& romData);
	static bool Verify(NesConsole& console, const NesTurboAudioProfile& profile, const vector<NesTurboAudioFrame>& frames);
	static bool IsApuWrite(uint16_t address);
	static bool IsApuDummyRead(uint16_t address, MemoryOperationType operation);
	bool IsActive() const { return _audioConsole != nullptr; }
	void BeginFrame();
	void CaptureSoundRequests(uint16_t address);
	void ObserveSourceWrite(uint16_t address, uint8_t value);
	void EndFrame();
	void Reset();

private:
	friend class NesConsole;
	static constexpr uint32_t ProgramSize = 0x8000;
	static constexpr uint16_t CallStubAddress = 0x5000;
	static constexpr uint16_t CallReturnAddress = CallStubAddress + 3;
	static constexpr uint16_t ModeAddress = 0x0770;
	static constexpr uint16_t RequestsAddress = 0x00FA;
	static constexpr uint32_t InternalRamSize = 0x800;

	enum Request : size_t { Pause, AreaMusic, EventMusic, Noise, Square2, Square1, RequestCount };

	NesConsole& _console;
	NesTurboAudioProfile _profile;
	std::array<uint8_t, ProgramSize> _program = {};
	unique_ptr<NesConsole> _audioConsole;
	std::array<uint8_t, RequestCount> _requests = {};
	double _audioFrameProgress = 0.0;
	uint32_t _frameSpeed = 0;
	uint8_t _gameMode = 0;
	bool _invalidProgram = false;
	bool _longAudioFrame = false;
	bool _capturedRequest = false;
	bool _unsupportedAccess = false;
	bool _verifying = false;
	unsigned _sourceCallsInFrame = 0;
	NesCpuState _sourceCpu;
	std::array<uint8_t, InternalRamSize> _inputs = {};
	vector<uint32_t> _observedWrites;

	NesTurboAudio(NesConsole& console, const NesTurboAudioProfile& profile);
	bool StartAudio(bool forPlayback);
	bool RenderAudioFrame();
	bool RunSoundRoutine();
	void OnRead(uint16_t address, uint8_t value, MemoryOperationType operation) override;
	void OnWrite(uint16_t address, uint8_t value) override;
	void GetMemoryRanges(MemoryRanges& ranges) override;
	uint8_t ReadRam(uint16_t address) override;
	void WriteRam(uint16_t address, uint8_t value) override {}
};
