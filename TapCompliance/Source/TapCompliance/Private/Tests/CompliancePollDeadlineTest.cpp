// Copyright TapTap. All Rights Reserved.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && (PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX)
#include "CompliancePoll.h"
#include "ComplianceState.h"
#include "ComplianceConst.h"
#include "Engine/Engine.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCompliancePollDeadlineTest,
	"TapCompliance.Poll.Pure.RemainingTimeDeadline",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCompliancePollDeadlineTest::RunTest(const FString&)
{
	if (FCompliancePoll::Get().IsRunning() || (GEngine && GEngine->GameViewport))
	{
		AddWarning(TEXT("Run without an active game viewport/compliance session to isolate restriction UI"));
		return true;
	}
	FTSTicker Ticker;
	FCompliancePoll Poll(Ticker);
	FComplianceState& State = FComplianceState::Get();
	const FString OldUser = State.CurrentUserId;
	const FString OldSession = State.CurrentSessionId;
	const auto OldVerification = State.Verification;
	const auto OldConfig = State.UserAntiConfig;
	const auto OldPlayable = State.CurrentPlayableResult;
	const int32 OldRemain = State.RemainSeconds.GetValue();
	const int64 OldOfflineTime = State.GetOfflineLocalUnixTimeForTest();
	const double OldMonotonicTime = State.GetOfflineBaseMonotonicSecondsForTest();
	auto OldCallbacks = State.SwapCallbacksForTest({});
	ON_SCOPE_EXIT
	{
		Poll.Logout();
		State.CurrentUserId = OldUser;
		State.CurrentSessionId = OldSession;
		State.Verification = OldVerification;
		State.UserAntiConfig = OldConfig;
		State.CurrentPlayableResult = OldPlayable;
		State.RemainSeconds.Set(OldRemain);
		State.SetOfflineLocalTimeForTest(OldOfflineTime, OldMonotonicTime);
		State.SwapCallbacksForTest(MoveTemp(OldCallbacks));
	};

	int32 Requests = 0;
	int32 Restrictions = 0;
	TArray<FComplianceNetwork::FOnPlayable> Pending;
	Poll.SendHeartbeatForTest = [&](FComplianceNetwork::FOnPlayable Callback)
	{
		++Requests;
		Pending.Add(MoveTemp(Callback));
	};
	// 注入虚拟时钟：wall-clock 计数由 FakeNow 驱动，避免测试依赖真实等待。
	double FakeNow = 0.0;
	Poll.NowSeconds = [&]() { return FakeNow; };
	State.RegisterCallback([&](int32 Code, const FString&)
	{
		TestEqual(TEXT("Only PERIOD_RESTRICT should be dispatched"), Code, TapComplianceConst::PERIOD_RESTRICT);
		++Restrictions;
	});
	auto Start = [&](int32 Remain, int32 Interval = 120)
	{
		Poll.Logout();
		Ticker.Reset();
		FakeNow = 0.0;
		Requests = Restrictions = 0;
		Pending.Reset();
		State.CurrentUserId = TEXT("poll-deadline-test");
		State.CurrentSessionId = TEXT("poll-deadline-session");
		State.Verification = FComplianceVerification();
		State.Verification.AgeLimit = TapComplianceConst::AGE_LIMIT_TEEN;
		State.UserAntiConfig = FUserAntiConfig();
		State.UserAntiConfig.Policy.Model = TapComplianceConst::POLICY_MODEL_SERVER;
		State.UserAntiConfig.Policy.Active = TEXT("duration");
		State.RemainSeconds.Set(Remain);
		Poll.StartUp(Interval);
	};
	auto Complete = [&](int32 Remain)
	{
		if (!TestEqual(TEXT("Exactly one heartbeat is pending"), Pending.Num(), 1)) return;
		auto Callback = MoveTemp(Pending[0]);
		Pending.Reset();
		FPlayableResult Result;
		Result.RemainTime = Remain;
		Callback(true, Result, FComplianceError());
	};
	auto TickSeconds = [&](int32 Seconds)
	{
		for (int32 Index = 0; Index < Seconds; ++Index)
		{
			FakeNow += 1.0;
			Ticker.Tick(1.0f);
		}
	};

	// 首次心跳必须在剩余时长(5s)内触发复核，而不是等满 120s。
	Start(5);
	TickSeconds(5);
	TestEqual(TEXT("Countdown zero rechecks within remaining time"), Requests, 1);
	Complete(600);
	TickSeconds(119);
	TestEqual(TEXT("An extended allowance restores the normal heartbeat interval"), Requests, 1);
	TickSeconds(1);
	TestEqual(TEXT("Normal interval continues polling"), Requests, 2);

	// 倒计时归零只请求复核，不自行判定禁玩。
	Start(5);
	TickSeconds(4);
	TestEqual(TEXT("Countdown has one second left"), State.RemainSeconds.GetValue(), 1);
	TestEqual(TEXT("No request before the boundary"), Requests, 0);
	TickSeconds(1);
	TestEqual(TEXT("Countdown zero immediately requests a heartbeat"), Requests, 1);
	TestEqual(TEXT("Await the server before restricting"), Restrictions, 0);
	TickSeconds(125);
	TestEqual(TEXT("A slow response must not produce overlapping heartbeats"), Requests, 1);
	TestEqual(TEXT("Countdown remains clamped to zero"), State.RemainSeconds.GetValue(), 0);

	// 无 viewport 下仍执行生产面板调用，用诊断日志计数。
	AddExpectedErrorPlain(TEXT("[PanelManager] No GameViewport available (HealthMinorTimeLimit)"),
		EAutomationExpectedErrorFlags::Contains, 3);
	if (Pending.Num() == 1)
	{
		auto Callback = Pending[0];
		FPlayableResult Denied;
		Denied.RemainTime = 0;
		Callback(true, Denied, FComplianceError());
		Callback(true, Denied, FComplianceError());
	}
	TestEqual(TEXT("Restriction response is dispatched once"), Restrictions, 1);
	TestFalse(TEXT("Restriction stops polling"), Poll.IsRunning());
	TestFalse(TEXT("Restriction removes countdown"), Poll.CountdownHandle.IsValid());

	// local time_range 归零时本地复核，不发 HTTP。
	Start(5);
	State.UserAntiConfig.Policy.Model = TapComplianceConst::POLICY_MODEL_LOCAL;
	State.UserAntiConfig.Policy.Active = TapComplianceConst::POLICY_ACTIVE_TIME_RANGE;
	TickSeconds(5);
	TestEqual(TEXT("Local policy restricts at the countdown boundary"), Restrictions, 1);
	TestEqual(TEXT("Local policy does not send HTTP"), Requests, 0);
	TickSeconds(120);
	TestEqual(TEXT("Local restriction is not repeated"), Restrictions, 1);

	// server + time_range 归零时仍发心跳，失败后用本地兜底。
	Start(5);
	State.UserAntiConfig.Policy.Active = TapComplianceConst::POLICY_ACTIVE_TIME_RANGE;
	TickSeconds(5);
	if (TestEqual(TEXT("Server time_range policy rechecks at zero"), Pending.Num(), 1))
	{
		FComplianceError Error;
		Error.TransportErrorType = ETapHttpErrorType::NetworkError;
		Pending[0](false, FPlayableResult(), Error);
	}
	TestEqual(TEXT("Failed heartbeat still applies local time_range fallback"), Restrictions, 1);

	// 暂停期间完成的心跳不得重启 ticker；恢复后保留短截止。
	Start(1);
	TickSeconds(2);
	Poll.Pause();
	Complete(5);
	TestFalse(TEXT("Paused completion cannot restart countdown"), Poll.CountdownHandle.IsValid());
	Poll.Resume();
	TestEqual(TEXT("Resume performs an immediate review"), Requests, 2);
	Complete(5);
	TickSeconds(5);
	TestEqual(TEXT("Resumed allowance still rechecks at zero"), Requests, 3);
	TestEqual(TEXT("Playable responses must not restrict"), Restrictions, 0);

	// 初始即耗尽(0) → 立即复核。
	Start(0);
	TickSeconds(1);
	TestEqual(TEXT("An initially exhausted allowance is reviewed promptly"), Requests, 1);

	// 心跳截止与倒计时同时到期 → 只发一次请求。
	Start(1, 1);
	TickSeconds(1);
	TestEqual(TEXT("Heartbeat and countdown due together send only one request"), Requests, 1);
	TickSeconds(3);
	TestEqual(TEXT("Concurrent deadline triggers wait for the in-flight response"), Requests, 1);

	// 未知额度(负数)使用默认 120s 心跳。
	Start(TapComplianceConst::AGE_LIMIT_UNKNOWN, 0);
	TickSeconds(119);
	TestEqual(TEXT("Unknown allowance uses the default interval"), Requests, 0);
	TickSeconds(1);
	TestEqual(TEXT("Invalid interval defaults to 120 seconds"), Requests, 1);

	// 成年人额度保持策略心跳间隔。
	Start(TapComplianceConst::ADULT_INFINITE_REMAIN_TIME);
	State.Verification.AgeLimit = TapComplianceConst::AGE_LIMIT_ADULT;
	State.Verification.bIsAdult = true;
	TickSeconds(120);
	TestEqual(TEXT("Adult allowance keeps the policy heartbeat interval"), Requests, 1);
	TestEqual(TEXT("Adult is not restricted"), Restrictions, 0);

	// 后台降帧回归：时钟跳过大段时间，但只执行一次 tick，倒计时仍需按真实时间归零。
	// 旧实现（每 tick 减 1）会在这里得到 RemainSeconds=4，此断言失败。
	Start(5);
	FakeNow += 107.0;
	Ticker.Tick(1.0f);
	TestEqual(TEXT("Countdown jumps to zero across a large clock skip"), State.RemainSeconds.GetValue(), 0);
	TestEqual(TEXT("A single tick still triggers exactly one recheck"), Requests, 1);

	// 未知额度回归：时钟直接跨过心跳截止时间，一次 tick 也需触发一次心跳。
	Start(TapComplianceConst::AGE_LIMIT_UNKNOWN, 0);
	FakeNow += 121.0;
	Ticker.Tick(1.0f);
	TestEqual(TEXT("Unknown allowance crosses the heartbeat deadline in one tick"), Requests, 1);
	return true;
}
#endif
