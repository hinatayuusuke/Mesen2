#pragma once
#include <array>
#include <bitset>
#include "NES/Mappers/Nintendo/MMC1.h"
#include "NES/Mappers/Konami/VRC2_4.h"
#include "NES/Mappers/Konami/VRC6.h"
#include "NES/Mappers/Nintendo/MMC3.h"
#include "NES/NesMemoryManager.h"
#include "NES/NesTurboAudioProfile.h"
#include <variant>

class NesConsole;
class NesTurboAudioAnalysis;
struct RomData;

struct NesTurboAudioRam
{
	static constexpr size_t InternalRamSize = 0x800;
	static constexpr size_t CartRamSize = 0x2000;
	static constexpr size_t RamSize = InternalRamSize + CartRamSize;

	static size_t InputIndex(uint16_t address)
	{
		return address < 0x2000 ? (address & 0x7FF) : InternalRamSize + address - 0x6000;
	}

};

class NesTurboAudio final : private INesMemoryHandler, private INesAudioTrace
{
public:
	~NesTurboAudio();

	static unique_ptr<NesTurboAudio> Create(NesConsole& console, RomData& romData);
	static bool IsApuWrite(uint16_t address);
	static bool IsSoundWrite(uint16_t address, bool vrc6) { return IsApuWrite(address) || (vrc6 && VRC6::IsSoundRegister(address)); }
	static bool IsApuDummyRead(uint16_t address, MemoryOperationType operation);
	static BaseMapper* GetAudioMapper(NesConsole& console);
	static NesTurboAudioProfile::PrgBanks GetPrgBanks(BaseMapper& mapper);
	bool IsActive() const { return _profile.Uses8kBanks() ? _audioStarted : _audioConsole != nullptr; }
	bool TracksSharedRam() const { return _profile.Analyzed() && (!_profile.SharedRam.empty() || (_profile.Uses8kBanks() && _audioConsole)); }
	void BeginFrame();
	void ObserveSourceInstruction(uint16_t address, uint8_t opcode);
	void ObserveSourceWrite(uint16_t address, uint8_t value);
	void EndFrame();
	void Reset(bool clearAudio = true);

private:
	friend class NesConsole;
	friend class NesTurboAudioAnalysis;
	friend class NesTurboAudioAuto;
	using MapperState = std::variant<MMC1::AudioState, MMC3::AudioState, VRC2_4::AudioState, VRC6::AudioState>;
	static constexpr uint32_t ProgramSize = 0x8000;
	static constexpr uint32_t MaxRoutineCycles = 10000;
	static constexpr uint32_t Vrc6RoutineCycles = 16000;
	static constexpr uint8_t DmcQuietFrames = 4;
	static constexpr uint8_t RepeatedDmcQuietFrames = 32;
	static constexpr uint8_t MinRegularDriverFrames = 3;
	static constexpr uint8_t MaxRepeatedDriverFrames = 2;
	static constexpr uint8_t SilenceTimeoutFrames = 30;
	static constexpr uint16_t CallStubAddress = 0x5000;
	static constexpr uint16_t CallReturnAddress = CallStubAddress + 3;
	static constexpr uint16_t ModeAddress = 0x0770;
	static constexpr uint16_t RequestsAddress = 0x00FA;

	enum Request : size_t { Pause, AreaMusic, EventMusic, Noise, Square2, Square1, RequestCount };

	// Only a verified screen split may be replaced by idle time. Keep the
	// live game running the complete handler, including the mapper IRQ.
	struct VideoIrq
	{
		static constexpr const char* MadaraPrg = "506D0A31C329D38041174DA6804E84BEE2773698";
		enum class Step { Outside, Inside, Returned, Unsafe };
		bool Active = false;
		bool Returning = false;
		uint16_t Resume = 0;
		NesCpuState Entry = {};

		Step Observe(NesConsole& console, const string& hash, uint16_t pc, uint8_t opcode);
		bool AllowsWrite(uint16_t address) const;
	};
	struct InterruptDelay
	{
		uint16_t Resume, Cycle, Duration;
	};
	VideoIrq _videoIrq;
	vector<InterruptDelay> _verificationDelays;

	struct DriverEvent
	{
		uint16_t Address;
		uint8_t Value = 0;
		bool Periodic = false;
		NesCpuState Cpu = {};
		MapperState Mapper = {};
		NesTurboAudioProfile::PrgBanks Banks = {};
		vector<uint8_t> Inputs = {};
		NesTurboAudioProfile::Routine Stop = {};
	};

	struct TimedApuAccess
	{
		uint16_t Cycle;
		uint16_t Address;
		uint8_t Value;
		bool Read = false;
		uint8_t CompareMask = 0xFF;
	};

	struct DmcRead
	{
		uint32_t PrgOffset;
		uint8_t Value;
		bool operator==(const DmcRead& other) const { return PrgOffset == other.PrgOffset && Value == other.Value; }
	};

	struct DmcPlayback
	{
		uint32_t LastBusyFrame = 0;
		uint8_t QuietFramesRequired = DmcQuietFrames;
		uint8_t QuietFramesRemaining = 0;
		bool FallingBack = false;
		bool Busy = false;
	};

	using Channels = std::array<uint16_t, 8>;
	static string SaveAudioState(NesConsole& console);
	bool LoadAudioState(const string& snapshot);
	static Channels GetChannels(NesConsole& console);
	static bool IsDriverRam(uint16_t address, bool banked);
	static uint16_t NormalizeRamAddress(uint16_t address);
	static MapperState GetMapperState(BaseMapper& mapper);
	static void SetMapperState(BaseMapper& mapper, const MapperState& state);
	static uint8_t* GetAudioWorkRam(BaseMapper* mapper);
	static NesAudioMapper MapperKind(const BaseMapper* mapper);
	static bool Uses8kBanks(const BaseMapper* mapper);
	static bool IsAudioRegister(const BaseMapper* mapper, uint16_t address);
	static bool MapsDmcBank(BaseMapper* mapper, uint32_t offset);
	static bool CanAccessAudioRam(BaseMapper* mapper, uint16_t address, bool write);
	static void CopyDriverRam(NesConsole& console, BaseMapper* mapper, std::array<uint8_t, NesTurboAudioRam::RamSize>& ram);

	NesConsole& _console;
	NesTurboAudioProfile _profile;
	std::array<uint8_t, ProgramSize> _program = {};
	unique_ptr<NesConsole> _audioConsole;
	unique_ptr<BaseMapper> _audioMapper;
	std::array<uint8_t, RequestCount> _requests = {};
	double _audioFrameProgress = 0.0;
	uint32_t _frameSpeed = 0;
	uint8_t _gameMode = 0;
	bool _invalidProgram = false;
	bool _longAudioFrame = false;
	bool _audioStarted = false;
	bool _capturedRequest = false;
	bool _unsupportedAccess = false;
	bool _sourceRoutineActive = false;
	bool _recoverableFallback = false;
	bool _resumeAfterFallback = false;
	DmcPlayback _dmc;
	unsigned _sourceCallsInFrame = 0;
	uint16_t _sourceReturnAddress = 0;
	NesCpuState _sourceCpu;
	MapperState _sourceMapperState = {};
	NesTurboAudioProfile::PrgBanks _sourceBanks = {};
	std::array<uint8_t, NesTurboAudioRam::RamSize> _inputs = {};
	vector<uint32_t> _externalApuWrites;
	size_t _apuWritesBeforeCall = 0;
	vector<DriverEvent> _driverEvents;
	uint16_t _previousUpdateAddress = 0;
	std::optional<DriverEvent> _lastPeriodicUpdate;
	uint8_t _regularDriverFrames = 0;
	uint8_t _repeatedDriverFrames = 0;
	uint8_t _silentDriverFrames = 0;
	std::bitset<8> _driverRamPages;
	std::bitset<NesTurboAudioRam::CartRamSize> _polledCartRam;
	std::bitset<NesTurboAudioRam::CartRamSize> _writtenCartRam;
	uint16_t _callTarget = 0;
	uint16_t _sourceInstruction = 0;
	uint8_t _driverStackPointer = 0;
	bool _insideDriverCall = false;
	NesTurboAudioProfile::Routine _sourceBlockStop = {};
	uint64_t _sourceBlockStartCycle = 0;
	uint64_t _verificationStart = 0;
	vector<TimedApuAccess>* _timedApuAccesses = nullptr;
	vector<DmcRead>* _dmcReads = nullptr;
	uint32_t _dmcBytesPlayed = 0;

	NesTurboAudio(NesConsole& console, const NesTurboAudioProfile& profile);
	void DeferForDmc();
	void FallBackForFrame(bool requestEvidence);
	bool StartAudio(bool forPlayback);
	void CaptureSoundRequests(uint16_t address);
	void CaptureDriverCall(uint16_t address);
	bool QueueDriverEvent(const DriverEvent& event);
	bool IsDriverEntry(uint16_t address) const;
	bool ExecuteDriverEvent(const DriverEvent& event, uint32_t cycleBudget = MaxRoutineCycles);
	bool RenderAudioFrame();
	bool RenderDriverFrame(bool playAudio = true);
	bool RunSoundRoutine();
	bool ExecuteDriverCall(uint16_t entry, const NesCpuState& sourceCpu, NesTurboAudioProfile::Routine stop = {},
		uint32_t cycleBudget = MaxRoutineCycles);
	void FinishAudioFrame(uint32_t usedCycles);
	void RunAudioIdle(uint32_t cycles);
	bool CopyInputs(const std::array<uint8_t, NesTurboAudioRam::RamSize>& ram);
	void ApplyExternalApuWrites(size_t start, size_t end);
	void OnRead(uint16_t address, uint8_t value, MemoryOperationType operation) override;
	void OnWrite(uint16_t address, uint8_t value) override;
	void OnDmcRead(uint16_t address, uint8_t value) override;
	void GetMemoryRanges(MemoryRanges& ranges) override;
	uint8_t ReadRam(uint16_t address) override;
	void WriteRam(uint16_t address, uint8_t value) override;
};
