#pragma once
#include "pch.h"
#include <atomic>
#include <filesystem>
#include <mutex>
#include <set>

struct NesTurboAudioEvidence
{
	explicit NesTurboAudioEvidence(const string& imageHash);
	~NesTurboAudioEvidence();

	NesTurboAudioEvidence(const NesTurboAudioEvidence&) = delete;
	NesTurboAudioEvidence& operator=(const NesTurboAudioEvidence&) = delete;

	std::filesystem::path Path;
	string Hash;
};

struct NesTurboAudioSaveOptions
{
	const string* ExpectedHash = nullptr;
	const NesTurboAudioEvidence* Evidence = nullptr;
	const std::set<uint64_t>* Coverage = nullptr;
	const std::atomic_bool* Cancelled = nullptr;
	std::mutex* PublishMutex = nullptr;
};

class NesTurboAudioStorage
{
public:
	static constexpr size_t MaxCoverageKeys = 1024;
	static constexpr uint64_t MaxArchiveBytes = 514ull * 1024 * 1024;

	explicit NesTurboAudioStorage(const string& imageHash);
	~NesTurboAudioStorage();

	bool IsValid() const { return _valid; }
	const string& Profile() const { return _profile; }
	const string& Generation() const { return _generation; }
	std::set<uint64_t> ReadCoverage() const;
	unique_ptr<std::istream> OpenEvidence(const string& hash, uint64_t maxSize) const;
	string Save(const string& profile, const vector<string>& evidence, const NesTurboAudioSaveOptions& options);

private:
	class Archive;
	string _imageHash;
	std::filesystem::path _folder;
	unique_ptr<Archive> _archive;
	string _profile;
	string _profileHash;
	string _generation;
	string _coverageHash;
	bool _valid = false;
};
