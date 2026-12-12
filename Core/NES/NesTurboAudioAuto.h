#pragma once
#include "NES/NesTurboAudioProfile.h"
#include "Shared/ControlDeviceState.h"
#include "Shared/Interfaces/IInputRecorder.h"
#include "Utilities/VirtualFile.h"
#include <atomic>
#include <deque>
#include <future>
#include <set>
#include <unordered_map>

class NesConsole;
class NesTurboAudioAnalysis;

class NesTurboAudioAuto final : public IInputRecorder
{
public:
	NesTurboAudioAuto(NesConsole& console, const vector<uint8_t>& rom, const string& filename);
	~NesTurboAudioAuto();

	void BeginFrame();
	void EndFrame();
	void Interrupt();
	void Suspend();
	void ObserveInstruction(uint16_t address);
	void ObserveWrite(uint16_t address, uint8_t value);
	void RecordInput(vector<shared_ptr<BaseControlDevice>> devices) override;
	bool IsRecording() const { return _recording; }

	static void HashWrite(uint64_t& hash, uint64_t cycle, uint16_t address, uint8_t value);

private:
	static constexpr uint32_t CheckpointInterval = 60;
	static constexpr uint32_t HistoryFrames = 420;
	static constexpr uint32_t RetryFrames = 900;
	static constexpr size_t MaxKeys = NesTurboAudioStorage::MaxCoverageKeys;
	static constexpr uint64_t InitialHash = 0xcbf29ce484222325;
	static constexpr uint64_t PlaybackFailure = 1ull << 60;
	static constexpr uint64_t DmcUpgrade = 1ull << 59;
	static constexpr uint64_t RamRecheck = 1ull << 58;
	static constexpr uint64_t RamInputWriter = 1ull << 57;
	static constexpr uint64_t PrgMapping = 1ull << 56;

	struct Frame
	{
		uint32_t Number = 0;
		uint64_t AudioHash = InitialHash;
		bool TonalWrites = false;
		bool DmcWrites = false;
		uint8_t KeyedChannels = 0;
		vector<ControllerData> Inputs;
		vector<uint64_t> Keys;
	};

	struct Checkpoint
	{
		uint32_t Number = 0;
		NesConfig Config;
		bool OverclockDisabled;
		string State;
		vector<ControllerData> Inputs;
	};

	struct Window
	{
		Checkpoint Start;
		vector<Frame> Frames;
		vector<uint64_t> Keys;
	};

	struct Result
	{
		TurboAudioResult Status = TurboAudioResult::InsufficientTrace;
		NesTurboAudioProfile Profile;
		string PreviousHash;
		std::set<uint64_t> Coverage;
	};

	struct Job
	{
		std::atomic_bool Cancelled{false};
		std::mutex StateLock;
		bool Verified = false;

		bool MarkVerified()
		{
			std::lock_guard<std::mutex> lock(StateLock);
			return Verified = !Cancelled.load();
		}

		bool PauseBeforeVerification()
		{
			std::lock_guard<std::mutex> lock(StateLock);
			return !Verified && !Cancelled.exchange(true);
		}
	};

	NesConsole& _console;
	VirtualFile _rom;
	std::deque<Checkpoint> _checkpoints;
	std::deque<Frame> _frames;
	Frame _frame;
	bool _recording = false;
	std::optional<uint32_t> _eventFrame;
	std::optional<Window> _queued;
	shared_ptr<const Window> _activeWindow;
	shared_ptr<const Window> _suspendedWindow;
	std::future<Result> _worker;
	shared_ptr<Job> _job;
	std::optional<NesTurboAudioProfile> _deferredProfile;
	string _coverageHash;
	std::set<uint64_t> _covered;
	std::set<uint32_t> _sharedWriters;
	std::unordered_map<uint64_t, uint32_t> _lastAttempt;
	bool _historyFull = false;
	bool _playbackFailed = false;

	void RecordKey(uint64_t key);
	void QueueWindow();
	void ClearCapture();
	const NesTurboAudioProfile* LatestProfile() const;
	void InstallProfile(const NesTurboAudioProfile& profile);
	bool CollectWorker(bool preservePlayback);
	void UpdateWorker();
	void LoadCoverage(const string& hash);

	static bool Replay(NesConsole& console, const Window& window, const std::atomic_bool& cancelled,
		NesTurboAudioAnalysis* analysis, const NesTurboAudioProfile* profile, uint32_t speed);
	static Result Analyze(VirtualFile rom, shared_ptr<const Window> window, std::optional<NesTurboAudioProfile> previous,
		std::set<uint64_t> coverage, const shared_ptr<Job>& job);
};
