#pragma once
#include "pch.h"

#include "Shared/SettingTypes.h"
#include "Shared/Interfaces/IConsole.h"
#include "Debugger/DebugTypes.h"
#include "Utilities/safe_ptr.h"

class Emulator;
class NesCpu;
class BaseNesPpu;
class NesApu;
class NesMemoryManager;
class NesControlManager;
class BaseMapper;
class EmuSettings;
class NesSoundMixer;
class NesTurboAudio;
class NesTurboAudioAuto;
class INesMemoryHandler;
class BaseVideoFilter;
class BaseControlManager;
class HdAudioDevice;
class HdPackBuilder;
class Epsm;
struct HdPackData;
struct HdPackBuilderOptions;

enum class DebugEventType;
enum class EventType;
enum class ConsoleRegion;
enum class GameInputType;
enum class GameSystem;

class NesConsole final : public IConsole
{
private:
	friend class NesTurboAudio;
	friend class NesTurboAudioAuto;

	Emulator* _emu = nullptr;

	unique_ptr<NesConsole> _vsSubConsole;
	NesConsole* _vsMainConsole = nullptr;

	unique_ptr<NesCpu> _cpu;
	unique_ptr<BaseNesPpu> _ppu;
	unique_ptr<NesApu> _apu;
	unique_ptr<NesMemoryManager> _memoryManager;
	unique_ptr<BaseMapper> _mapper;
	unique_ptr<NesControlManager> _controlManager;
	unique_ptr<NesSoundMixer> _mixer;
	unique_ptr<NesTurboAudio> _turboAudio;
	string _turboAudioImageHash;
	string _turboAudioProgramHash;

	safe_ptr<HdPackData> _hdData;
	unique_ptr<HdAudioDevice> _hdAudioDevice;
	unique_ptr<HdPackBuilder> _hdPackBuilder;

	ConsoleRegion _region = ConsoleRegion::Auto;

	bool _nextFrameOverclockDisabled = false;
	bool _audioOnly = false;
	class Vrc6Audio* _vrc6Audio = nullptr; // Owned by the live or isolated mapper.
	bool _turboAudioPlayback = true;
	unique_ptr<NesTurboAudioAuto> _turboAudioAuto;
	uint64_t* _audioReplayHash = nullptr;

	void UpdateRegion(bool forceUpdate = false);
	void LoadHdPack(VirtualFile& romFile);

	template<bool isDualSystem> void InternalRunFrame();

	void InitializeInputDevices(GameInputType inputType, GameSystem system);

	void StartRecordingHdPack(HdPackBuilderOptions options);
	void StopRecordingHdPack();
	NesConsole(Emulator* emulator, INesMemoryHandler& audioProgram);

public:
	NesConsole(Emulator* emulator);
	~NesConsole();

	static vector<string> GetSupportedExtensions() { return { ".nes", ".fds", ".unif", ".unf", ".nsf", ".nsfe", ".studybox", ".qd" }; }
	static vector<string> GetSupportedSignatures() { return { "NES\x1a", "FDS\x1a", "\x1*NINTENDO-HVC*", "NESM\x1a", "NSFE", "UNIF", "STBX" }; }

	NesCpu* GetCpu() { return _cpu.get(); }
	BaseNesPpu* GetPpu() { return _ppu.get(); }
	NesApu* GetApu() { return _apu.get(); }
	NesMemoryManager* GetMemoryManager() { return _memoryManager.get(); }
	BaseMapper* GetMapper() { return _mapper.get(); }
	NesSoundMixer* GetSoundMixer() { return _mixer.get(); }
	safe_ptr<HdPackData>& GetHdData() { return _hdData; }
	Emulator* GetEmulator();
	NesConfig& GetNesConfig();

	void ProcessCpuClock();
	bool HasVrc6Audio() const { return _vrc6Audio != nullptr; }
	bool IsVrc6SoundWrite(uint16_t address) const;
	bool IsAudioOnly() const { return _audioOnly; }
	bool UsesNesTurboAudio() const;
	void SetTurboAudioPlayback(bool enabled);
	void ObserveTurboAudioInstruction(uint16_t address, uint8_t opcode);
	bool HasTurboAudioProfile() const { return _turboAudio != nullptr; }
	bool TracksTurboAudioRam() const;
	void ObserveTurboAudioWrite(uint16_t address, uint8_t value);
	void SetAutomaticTurboAudioAnalysis(bool enabled);
	uint8_t GetOpenBus();

	Epsm* GetEpsm();

	NesConsole* GetVsMainConsole();
	NesConsole* GetVsSubConsole();
	bool IsVsMainConsole();
	void RunVsSubConsole();

	void SetNextFrameOverclockStatus(bool disabled);

	// Inherited via IConsole
	void Serialize(Serializer& s) override;
	optional<SaveStateCompatInfo> ValidateSaveStateCompatibility(Serializer& s, ConsoleType stateConsoleType) override;
	void Reset() override;
	LoadRomResult LoadRom(VirtualFile& romFile) override;
	void RunFrame() override;
	BaseControlManager* GetControlManager() override;
	double GetFps() override;
	uint32_t GetFrameCount() override;
	PpuFrameInfo GetPpuFrame() override;
	ConsoleRegion GetRegion() override;
	ConsoleType GetConsoleType() override;
	vector<CpuType> GetCpuTypes() override;

	AddressInfo GetAbsoluteAddress(AddressInfo& relAddress) override;
	AddressInfo GetRelativeAddress(AddressInfo& absAddress, CpuType cpuType) override;
	void GetConsoleState(BaseState& state, ConsoleType consoleType) override;

	uint64_t GetMasterClock() override;
	uint32_t GetMasterClockRate() override;

	void SaveBattery() override;

	ShortcutState IsShortcutAllowed(EmulatorShortcut shortcut, uint32_t shortcutParam) override;

	BaseVideoFilter* GetVideoFilter(bool getDefaultFilter) override;

	string GetHash(HashType hashType) override;
	RomFormat GetRomFormat() override;
	AudioTrackInfo GetAudioTrackInfo() override;
	void ProcessAudioPlayerAction(AudioPlayerActionParams p) override;
	uint8_t DebugRead(uint16_t addr);
	void DebugWrite(uint16_t addr, uint8_t value, bool disableSideEffects);
	uint8_t DebugReadVram(uint16_t addr);
	void DebugWriteVram(uint16_t addr, uint8_t value);

	void ProcessCheatCode(InternalCheatCode& code, uint32_t addr, uint8_t& value) override;
	void InitializeRam(void* data, uint32_t length);
	DipSwitchInfo GetDipSwitchInfo() override;

	void ProcessNotification(ConsoleNotificationType type, void* parameter) override;
};
