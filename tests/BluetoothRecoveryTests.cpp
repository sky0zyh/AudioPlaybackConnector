#include "pch.h"
#include "../BluetoothRecovery.hpp"
#include "../AudioRepair.hpp"
#include <cstdio>

using namespace winrt::Windows::Devices::Radios;
using namespace winrt::Windows::Foundation;

struct TestRadio : winrt::implements<TestRadio, IRadio>
{
	RadioState state = RadioState::On;
	bool denyOff = false;
	bool ignoreOff = false;
	unsigned denyOnCount = 0;
	std::vector<RadioState> requests;

	IAsyncOperation<RadioAccessStatus> SetStateAsync(RadioState desired)
	{
		requests.push_back(desired);
		if (desired == RadioState::Off && denyOff)
			co_return RadioAccessStatus::DeniedBySystem;
		if (desired == RadioState::On && denyOnCount)
		{
			--denyOnCount;
			co_return RadioAccessStatus::DeniedBySystem;
		}
		if (desired != RadioState::Off || !ignoreOff)
			state = desired;
		co_return RadioAccessStatus::Allowed;
	}

	RadioState State() const { return state; }
	RadioKind Kind() const { return RadioKind::Bluetooth; }
	winrt::hstring Name() const { return L"Test Bluetooth radio"; }
	winrt::event_token StateChanged(TypedEventHandler<Radio, IInspectable> const&) { return {}; }
	void StateChanged(winrt::event_token const&) noexcept {}
};

bool CheckCycle(bool denyOff, unsigned denyOnCount, bool expectedSuccess,
	RadioState expectedFinalState, std::vector<RadioState> expectedRequests, bool ignoreOff = false)
{
	auto mock = winrt::make_self<TestRadio>();
	mock->denyOff = denyOff;
	mock->ignoreOff = ignoreOff;
	mock->denyOnCount = denyOnCount;
	bool success = true;
	try
	{
		BluetoothRecovery::RestartRadio(mock.as<Radio>()).get();
	}
	catch (winrt::hresult_error const&)
	{
		success = false;
	}
	return success == expectedSuccess && mock->state == expectedFinalState && mock->requests == expectedRequests;
}

struct TestVolume
{
	BOOL muted = FALSE;
	bool failMute = false;
	int restoreFailures = 0;
	std::vector<BOOL> writes;

	HRESULT GetMute(BOOL* value) { *value = muted; return S_OK; }
	HRESULT SetMute(BOOL value, LPCGUID)
	{
		writes.push_back(value);
		if (value && failMute)
			return E_FAIL;
		if (!value && restoreFailures > 0)
		{
			--restoreFailures;
			return E_FAIL;
		}
		muted = value;
		return S_OK;
	}
};

int CheckAudioRepair()
{
	using namespace AudioRepair;
	Source source;
	source.name = L"Phone A2DP SNK";
	source.sessionSuffix = L"%b{00000000-0000-0000-0000-00000000000a}";
	if (!matches(source.name, L"render%b{00000000-0000-0000-0000-00000000000A}", source)) return 10;
	if (matches(source.name, L"render%b{00000000-0000-0000-0000-00000000000b}", source)) return 11;
	if (matches(L"Other phone", source.sessionSuffix, source) || matches(source.name, L"", source)) return 12;

	Episode episode;
	if (episode.shouldCheck(false, false) || !episode.shouldCheck(true, false)) return 13;
	if (episode.shouldCheck(true, true) || episode.shouldCheck(true, false)) return 14;
	// One transient idle observation cannot arm another attempt.
	if (episode.shouldCheck(false, false) || episode.shouldCheck(true, false)) return 15;
	episode.shouldCheck(false, false);
	episode.shouldCheck(false, false);
	if (!episode.shouldCheck(true, false)) return 16;
	episode.handled = true;
	if (episode.shouldCheck(true, false)) return 17;

	if (evaluate(false, 0, 0, false) != Result::Inactive) return 18;
	if (evaluate(true, 0, 0, false) != Result::None) return 19;
	if (evaluate(true, 441, 0, false) != Result::Healthy) return 20;
	if (evaluate(true, 0, 3528, false) != Result::Healthy) return 21;
	if (evaluate(true, 0, 0, true) != Result::Healthy) return 22;

	TestVolume volume;
	volume.muted = TRUE;
	if (refresh(volume, [] {}) != Result::Muted || !volume.writes.empty()) return 23;
	volume = {};
	bool observedMute = false;
	if (refresh(volume, [&] { observedMute = volume.muted; }) != Result::NoSignal ||
		!observedMute || volume.muted || volume.writes != std::vector<BOOL>{ TRUE, FALSE }) return 24;
	volume = {};
	volume.failMute = true;
	if (refresh(volume, [] {}) != Result::Failed || volume.writes.size() != 1) return 25;
	volume = {};
	volume.restoreFailures = 1;
	if (refresh(volume, [] {}) != Result::NoSignal || volume.muted || volume.writes.size() != 3) return 26;
	volume = {};
	try { refresh(volume, [] { throw 1; }); return 27; }
	catch (int) {}
	if (volume.muted || volume.writes.size() != 2) return 28;
	volume = {};
	volume.restoreFailures = 10;
	if (refresh(volume, [] {}) != Result::RestoreFailed || volume.writes.size() > 5) return 29;
	return 0;
}

int main()
{
	winrt::init_apartment();
	if (int failure = CheckAudioRepair()) return failure;
	std::puts("Audio repair matching, stream checks and mute restoration passed.");
	const auto off = RadioState::Off;
	const auto on = RadioState::On;
	if (!CheckCycle(false, 0, true, on, { off, on })) return 1;
	if (!CheckCycle(true, 0, false, on, { off, on })) return 2;
	if (!CheckCycle(false, 1, true, on, { off, on, on })) return 3;
	if (!CheckCycle(false, 2, false, off, { off, on, on })) return 4;
	// Windows can accept a power request while the hardware stays in its original state.
	if (!CheckCycle(false, 0, false, on, { off, on }, true)) return 5;
	std::puts("All five simulated Bluetooth recovery cases passed.");
}
