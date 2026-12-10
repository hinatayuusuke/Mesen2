#pragma once
#include "NES/NesTurboAudio.h"
#include <bitset>

class NesTurboAudioAnalysis final : public INesAudioTrace
{
public:
	NesTurboAudioAnalysis(NesConsole& console, string imageHash, string programHash, MMC1* mapper);
	void EndFrame();
	TurboAudioResult Finish(NesTurboAudioProfile& profile, const NesTurboAudioProfile* existing);

private:
	struct EntryPoint
	{
		uint16_t Address = 0;
		uint32_t PrgOffset = 0;

		bool operator==(const EntryPoint& other) const
		{
			return Address == other.Address && PrgOffset == other.PrgOffset;
		}
	};

	struct Call
	{
		EntryPoint Entry;
		uint16_t Return;
		uint8_t StackPointer;
	};

	static constexpr size_t MinFrames = 48;
	static constexpr size_t MaxFrames = 240;
	static constexpr size_t MaxBankedFrames = 1200;
	using RamAddresses = std::bitset<NesTurboAudioFrame::RamSize>;

	NesConsole& _console;
	string _imageHash;
	string _programHash;
	MMC1* _mapper;
	const size_t _maxFrames;
	vector<Call> _calls;
	vector<EntryPoint> _frameCandidates;
	vector<EntryPoint> _candidates;
	vector<NesTurboAudioFrame> _frames;
	NesTurboAudioFrame _frame = {};
	RamAddresses _readBeforeWrite, _written, _cleared, _external;
	RamAddresses _inputsRead, _inputsWritten, _inputsCleared, _outsideWrites;
	EntryPoint _entry;
	uint16_t _returnAddress = 0;
	unsigned _soundFrames = 0;
	unsigned _tonalFrames = 0;
	unsigned _callsInFrame = 0;
	unsigned _discardedFrames = 0;
	uint16_t _lastEntry = 0;
	uint16_t _outsideAccess = 0;
	bool _frameHasSound = false;
	bool _frameHasTone = false;
	bool _frameInvalid = false;
	bool _insideRoutine = false;

	void OnRead(uint16_t address, uint8_t value, MemoryOperationType operation) override;
	void OnWrite(uint16_t address, uint8_t value) override;
	void ObserveInstruction(uint16_t address, uint8_t opcode);
	void DiscoverEntry();
	void ClearSamples();
};
