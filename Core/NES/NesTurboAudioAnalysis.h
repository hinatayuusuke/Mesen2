#pragma once
#include "NES/NesTurboAudio.h"
#include <atomic>
#include <bitset>
#include <functional>
#include <set>

class NesTurboAudioAnalysis final : public INesAudioTrace
{
public:
	NesTurboAudioAnalysis(NesConsole& console, string imageHash, string programHash, BaseMapper* mapper,
		const std::atomic_bool* cancelled = nullptr);
	void BeginFrame();
	void EndFrame();
	void MarkDiscontinuity();
	// A background caller validates playback before staging evidence and publishes the
	// profile itself after confirming that its recording session is still current.
	TurboAudioResult Finish(NesTurboAudioProfile& profile, const NesTurboAudioProfile* previous,
		const std::function<bool(const NesTurboAudioProfile&)>& validatePlayback,
		unique_ptr<NesTurboAudioEvidence>& stagedEvidence);

private:
	class EvidenceBuffer;
	using Routine = NesTurboAudioProfile::Routine;
	using Ram = std::array<uint8_t, NesTurboAudioRam::RamSize>;
	using RamAddresses = std::bitset<NesTurboAudioRam::RamSize>;

	enum class AccessType : uint8_t { ReadRam, WriteRam, WriteApu, Unsupported, ReadApuStatus, DmcRead, DmcActive, MapperWrite, InterruptDelay };
	struct Access
	{
		uint16_t Cycle;
		uint16_t Address;
		AccessType Type;
		uint8_t Value;
		uint8_t Previous;
		uint32_t PrgOffset;
	};

	struct Call
	{
		Routine Entry;
		Routine Stop = {};
		uint16_t Cycle;
		uint16_t EndCycle = 0;
		uint16_t ReturnOpcode = 0; // Live discovery only, not needed for evidence replay.
		uint32_t BeginAccess;
		uint32_t EndAccess = 0;
		uint32_t Unsupported;
		uint32_t ApuWrites;
		uint32_t TonalWrites;
		bool Safe = false;
		NesCpuState Cpu;
		NesTurboAudio::MapperState Mapper = {};
		NesTurboAudioProfile::PrgBanks Banks = {};
	};

	struct Frame
	{
		uint32_t Number = 0;
		uint64_t StartCycle = 0;
		uint16_t Cycles = 0;
		bool NewSegment = false;
		string Audio;
		Ram StartRam = {};
		NesTurboAudio::Channels Channels = {};
		vector<Access> Accesses;
		vector<Call> Calls;
		vector<Call> Blocks;
	};

	struct Verification
	{
		vector<size_t> AddedFrames;
		std::set<Routine> Commands;
		RamAddresses Reads;
		RamAddresses SharedWrites;
	};

	static constexpr uint32_t MinAudioFrames = 48;
	static constexpr size_t MaxFrames = 2400;
	static constexpr size_t MaxTraceBytes = 256 * 1024 * 1024;
	static constexpr size_t MaxFrameAccesses = 32000;
	static constexpr size_t MaxFrameCalls = 4096;
	static constexpr size_t MaxHistoryFrames = 24000;
	static constexpr size_t MaxHistoryBytes = 512 * 1024 * 1024;

	NesConsole& _console;
	string _imageHash;
	string _programHash;
	BaseMapper* _mapper;
	const std::atomic_bool* _cancelled;
	uint8_t* _internalRam;
	uint8_t* _cartRam;

	vector<Frame> _frames;
	Frame _frame;
	vector<size_t> _stack;
	NesTurboAudio::VideoIrq _videoIrq;
	std::optional<Call> _inlineStart;
	size_t _traceBytes = 0;
	uint32_t _unsupported = 0;
	uint32_t _apuWrites = 0;
	uint32_t _tonalWrites = 0;
	uint16_t _nextEntry = 0;
	uint16_t _instruction = 0;
	uint8_t _previousOpcode = 0;
	bool _recording = false;
	bool _newSegment = true;
	bool _atLimit = false;

	void OnRead(uint16_t address, uint8_t value, MemoryOperationType operation) override;
	void OnWrite(uint16_t address, uint8_t value) override;
	void OnDmcRead(uint16_t address, uint8_t value) override;
	void ObserveInstruction(uint16_t address, uint8_t opcode);
	void CloseCall(Call& call, bool cleanExit);
	Call StartCall(Routine entry, const NesCpuState& cpu);
	void ObserveLoopExit(uint16_t address, const NesCpuState& cpu);
	void Record(AccessType type, uint16_t address, uint8_t value = 0, uint8_t previous = 0, uint32_t prgOffset = UINT32_MAX);
	bool IsMappedRam(uint16_t address, bool write = false) const;
	bool IsCancelled() const { return _cancelled && _cancelled->load(); }
	std::optional<Routine> FindSplitUpdate(NesTurboAudioProfile& profile) const;
	std::optional<Routine> FindUpdate() const;
	std::optional<uint32_t> FindDmcPrgBank() const;
	std::optional<Routine> FindBufferedUpdate(NesTurboAudioProfile& profile) const;
	vector<const Call*> SelectCalls(const Frame& frame, const NesTurboAudioProfile& profile) const;
	vector<Routine> FindCommands(const RamAddresses& owned, const NesTurboAudioProfile& profile, bool soundBankOnly) const;
	void FindInputs(NesTurboAudioProfile& profile) const;
	bool VerifyMelody(const NesTurboAudioProfile& profile, size_t previousFrames) const;
	bool Verify(NesTurboAudioProfile& profile, size_t previousFrames, Verification& result) const;
	static NesTurboAudio::DriverEvent MakeDriverEvent(const Call& call, const NesTurboAudioProfile& profile,
		const Ram& gameRam);
	bool RestoreAudio(NesTurboAudio& audio, const Frame& frame) const;
	TurboAudioResult LoadEvidence(const NesTurboAudioProfile& profile, vector<Frame>& history) const;
	unique_ptr<NesTurboAudioEvidence> SaveEvidence(const vector<size_t>& frames);
	void SerializeEvidenceFrame(EvidenceBuffer& buffer, Frame& frame, bool newSegment) const;
	bool ValidateEvidenceFrame(const Frame& frame, size_t prgSize) const;
	static size_t TraceSize(const Frame& frame);

	static void GetRamDependencies(const Frame& frame, const Call& call, RamAddresses& inputs,
		RamAddresses& changed);
};
