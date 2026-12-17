#pragma once
#include "Driver.h"

namespace SnesAudio
{
// Bulk data belongs to the live SPC. Resume from its state only after
// the loader hands control back to the sound driver.
class Transfer : public Driver
{
protected:
	using Driver::Driver;

	void Begin()
	{
		if(_upload) return;
		_upload = true;
		_uploadStart = _lastWrite;
		_dataWords = 0;
	}

	void Data()
	{
		if(_dataWords < 16) ++_dataWords;
	}

	void Finish()
	{
		if(!_upload) return;
		_upload = false;
		_sawTransfer |= _dataWords >= 16;
		Synchronize = true;
	}
};
}
