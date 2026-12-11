#include "pch.h"
#include "../BluetoothRecovery.hpp"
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

int main()
{
	winrt::init_apartment();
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
