#pragma once
#include "NES/NesTurboAudio.h"
#include <bitset>

class NesTurboAudioAnalysis final : public INesAudioTrace
{
public:
	NesTurboAudioAnalysis(NesConsole& console, string imageHash, string programHash);
	void EndFrame();
	TurboAudioResult Finish(NesTurboAudioProfile& profile);

private:
	struct Call
	{
		uint16_t Entry;
		uint16_t Return;
		uint8_t StackPointer;
	};

	static constexpr size_t MinFrames = 48;
	static constexpr size_t MaxFrames = 240;
	using RamAddresses = std::bitset<0x800>;

	NesConsole& _console;
	string _imageHash;
	string _programHash;
	vector<Call> _calls;
	vector<uint16_t> _frameCandidates;
	vector<uint16_t> _candidates;
	vector<NesTurboAudioFrame> _frames;
	NesTurboAudioFrame _frame = {};
	RamAddresses _readBeforeWrite, _written, _cleared, _external;
	RamAddresses _inputsRead, _inputsWritten, _inputsCleared, _outsideWrites;
	uint16_t _entry = 0;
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
