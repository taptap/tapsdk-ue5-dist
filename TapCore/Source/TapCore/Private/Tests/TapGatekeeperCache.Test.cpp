// Copyright TapTap. All Rights Reserved.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && (PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX)
#include "Platform/TapCoreDesktop.h"
#include "Internal/Storage/TapSharedCacheFile.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonSerializer.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTapGatekeeperCacheTest,
	"TapSDK.Core.Gatekeeper.CachedUrls",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FTapGatekeeperCacheTest::RunTest(const FString&)
{
	FTapTapSdkOptions Config;
	Config.ClientID = TEXT("Automation-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Path = FPaths::Combine(FPaths::ProjectSavedDir(),
		FString::Printf(TEXT("TapSDKClientSettings_%s.json"), *Config.ClientID));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Path);
		IFileManager::Get().Delete(*(Path + TEXT(".lock")));
	};

	const FString CachedJson = TEXT(R"({"urls":{
		"achievement_my_list_url":{"browser":"https://cached.example/list","webview":"https://webview.example","uri":"tap://list"},
		"removed_url":{"browser":"https://cached.example/removed"},
		"webview_only":{"webview":"https://webview.example"},
		"empty":{"browser":""},"wrong_type":{"browser":123},"null_entry":null,"scalar":42
	}})");
	if (!TestTrue(TEXT("Prepare persisted configuration"), FTapSharedCacheFile::Write(Path, CachedJson)))
	{
		return false;
	}

	FTapCoreDesktop Desktop;
	Desktop.ApplyCachedSettings(Config);
	TestEqual(TEXT("A new desktop instance restores the browser URL without a network response"),
		Desktop.GetGatekeeperConfigUrl(TEXT("achievement_my_list_url")), FString(TEXT("https://cached.example/list")));
	TestEqual(TEXT("All valid cached browser URLs are restored"),
		Desktop.GetGatekeeperConfigUrl(TEXT("removed_url")), FString(TEXT("https://cached.example/removed")));
	for (const TCHAR* Key : {TEXT("webview_only"), TEXT("empty"), TEXT("wrong_type"), TEXT("null_entry"), TEXT("scalar")})
	{
		TestTrue(FString::Printf(TEXT("Invalid or unsupported URL is ignored: %s"), Key),
			Desktop.GetGatekeeperConfigUrl(Key).IsEmpty());
	}

	// Exercise the same snapshot application used by a successful network response.
	TSharedPtr<FJsonObject> FreshData;
	TestTrue(TEXT("Parse updated configuration"), FJsonSerializer::Deserialize(
		TJsonReaderFactory<>::Create(FString(TEXT(R"({"urls":{"achievement_my_list_url":{"browser":"https://fresh.example/list"}}})"))), FreshData));
	Desktop.ApplyGatekeeperUrls(FreshData);
	TestEqual(TEXT("A successful response replaces cached URLs"),
		Desktop.GetGatekeeperConfigUrl(TEXT("achievement_my_list_url")), FString(TEXT("https://fresh.example/list")));
	TestTrue(TEXT("URLs removed by the server do not survive the new snapshot"),
		Desktop.GetGatekeeperConfigUrl(TEXT("removed_url")).IsEmpty());
	Desktop.ApplyGatekeeperUrls(MakeShared<FJsonObject>());
	TestTrue(TEXT("A snapshot without URLs clears previous URLs"), Desktop.GatekeeperConfig.IsEmpty());

	Desktop.ApplyCachedSettings(Config);
	FTapTapSdkOptions OtherConfig = Config;
	OtherConfig.ClientID += TEXT("-other");
	Desktop.ApplyCachedSettings(OtherConfig);
	TestTrue(TEXT("Missing cache for another client does not reuse previous client URLs"), Desktop.GatekeeperConfig.IsEmpty());

	Desktop.ApplyCachedSettings(Config);
	TestTrue(TEXT("Prepare malformed cache"), FTapSharedCacheFile::Write(Path, TEXT("{broken")));
	Desktop.ApplyCachedSettings(Config);
	TestTrue(TEXT("Corrupt cache leaves URL fallback empty"), Desktop.GatekeeperConfig.IsEmpty());
	TestTrue(TEXT("Prepare cache with malformed urls"), FTapSharedCacheFile::Write(Path, TEXT("{\"urls\":null}")));
	Desktop.ApplyCachedSettings(Config);
	TestTrue(TEXT("Malformed urls do not crash or restore stale values"), Desktop.GatekeeperConfig.IsEmpty());
	return true;
}
#endif
