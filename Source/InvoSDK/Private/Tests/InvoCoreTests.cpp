// Automation tests for the INVO core: validation, URL and key rules, error parsing, the HTTP
// retry rules (through a fake transport, no network) and the phone-approval helpers. Run from
// Session Frontend > Automation (filter "InvoSDK") or:
//   UnrealEditor-Cmd.exe <Project>.uproject -ExecCmds="Automation RunTests InvoSDK.Core;Quit" -unattended -nopause -NullRHI

#include "InvoBrowser.h"
#include "InvoLibrary.h"
#include "InvoQrCode.h"
#include "InvoHttp.h"
#include "InvoMock.h"
#include "InvoSDKSettings.h"
#include "InvoSubsystem.h"
#include "InvoTypes.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CoreDelegates.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

#define INVO_TEST_FLAGS (EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

static TSharedPtr<FJsonObject> ParseJson(const FString& Text)
{
    TSharedPtr<FJsonObject> Object;
    TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
    FJsonSerializer::Deserialize(Reader, Object);
    return Object;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoMoneyTest, "InvoSDK.Core.Money", INVO_TEST_FLAGS)
bool FInvoMoneyTest::RunTest(const FString& Parameters)
{
    for (const TCHAR* Good : { TEXT("5"), TEXT("4.99"), TEXT("0.5"), TEXT("999.99") })
    {
        TestTrue(FString::Printf(TEXT("accepts %s"), Good), UInvoLibrary::IsValidMoney(Good, UInvoLibrary::MaxUsdAmount));
    }
    for (const TCHAR* Bad : { TEXT(""), TEXT("0"), TEXT("0.00"), TEXT("-1"), TEXT("+1"), TEXT("1.999"), TEXT("1."), TEXT(".5"),
                             TEXT("1e2"), TEXT("0x10"), TEXT(" 5"), TEXT("5\n"), TEXT("1000"), TEXT("1.2.3"), TEXT("abc") })
    {
        TestFalse(FString::Printf(TEXT("rejects '%s'"), Bad), UInvoLibrary::IsValidMoney(Bad, UInvoLibrary::MaxUsdAmount));
    }
    TestTrue(TEXT("item max"), UInvoLibrary::IsValidMoney(TEXT("999999.99"), UInvoLibrary::MaxItemPrice));
    TestEqual(TEXT("format whole"), UInvoLibrary::FormatMoney(5.0), FString(TEXT("5")));
    TestEqual(TEXT("format cents"), UInvoLibrary::FormatMoney(4.99), FString(TEXT("4.99")));
    TestEqual(TEXT("format tenths"), UInvoLibrary::FormatMoney(2.5), FString(TEXT("2.5")));
    TestEqual(TEXT("format leading zero cents"), UInvoLibrary::FormatMoney(1.05), FString(TEXT("1.05")));
    return true;
}

#if defined(PLATFORM_GLOBAL_LOG_CATEGORY) && !NO_LOGGING
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoBrowserLogTest, "InvoSDK.Core.BrowserLog", INVO_TEST_FLAGS)
bool FInvoBrowserLogTest::RunTest(const FString& Parameters)
{
    // Unreal asks this delegate just before it opens a page. Answering no keeps the browser shut.
    const auto Before = FCoreDelegates::ShouldLaunchUrl;
    const ELogVerbosity::Type Was = PLATFORM_GLOBAL_LOG_CATEGORY.GetVerbosity();
    FString Asked;
    bool bSilent = false;
    FCoreDelegates::ShouldLaunchUrl.BindLambda([&Asked, &bSilent](const TCHAR* Url)
    {
        Asked = Url;
        bSilent = PLATFORM_GLOBAL_LOG_CATEGORY.IsSuppressed(ELogVerbosity::Error);
        return false;
    });
    for (const ELogVerbosity::Type Set : { ELogVerbosity::Log, ELogVerbosity::Warning })
    {
        PLATFORM_GLOBAL_LOG_CATEGORY.SetVerbosity(Set);
        bSilent = false;
        TestFalse(TEXT("not opened"), InvoBrowser::Open(TEXT("https://example.com/?session=MADEUP")));
        TestEqual(TEXT("the system got the address"), Asked, FString(TEXT("https://example.com/?session=MADEUP")));
        TestTrue(TEXT("Unreal's log is silent while the page opens"), bSilent);
        TestTrue(TEXT("and as before afterwards"), PLATFORM_GLOBAL_LOG_CATEGORY.GetVerbosity() == Set);
    }
    PLATFORM_GLOBAL_LOG_CATEGORY.SetVerbosity(Was);
    FCoreDelegates::ShouldLaunchUrl = Before;
    return true;
}
#endif

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoOneBrowserTest, "InvoSDK.Core.OnePlaceOpensPages", INVO_TEST_FLAGS)
bool FInvoOneBrowserTest::RunTest(const FString& Parameters)
{
    // Private/Tests/this file -> the module's folder.
    const FString Module = FPaths::GetPath(FPaths::GetPath(FPaths::GetPath(FPaths::ConvertRelativePathToFull(TEXT(__FILE__)))));
    if (!FPaths::DirectoryExists(Module))
    {
        AddInfo(TEXT("SKIPPED: the plugin was built on another computer, so its source is not here."));
        return true;
    }
    TArray<FString> Files;
    IFileManager::Get().FindFilesRecursive(Files, *Module, TEXT("*.cpp"), true, false);
    IFileManager::Get().FindFilesRecursive(Files, *Module, TEXT("*.h"), true, false, false);
    if (!TestTrue(TEXT("the source is there to look at"), Files.Num() > 10))
    {
        return false;
    }
    for (const FString& File : Files)
    {
        FString Text;
        const FString Name = FPaths::GetCleanFilename(File);
        if (Name == TEXT("InvoBrowser.cpp") || File.Contains(TEXT("/Tests/")))
        {
            continue;
        }
        TestTrue(FString::Printf(TEXT("%s can be read"), *Name), FFileHelper::LoadFileToString(Text, *File));
        TestFalse(FString::Printf(TEXT("%s opens pages only through InvoBrowser::Open"), *Name), Text.Contains(TEXT("LaunchURL(")));
    }
    return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoPhoneTest, "InvoSDK.Core.Phone", INVO_TEST_FLAGS)
bool FInvoPhoneTest::RunTest(const FString& Parameters)
{
    TestTrue(TEXT("us"), UInvoLibrary::IsE164Phone(TEXT("+15555550100")));
    TestTrue(TEXT("uk"), UInvoLibrary::IsE164Phone(TEXT("+447700900123")));
    for (const TCHAR* Bad : { TEXT(""), TEXT("5555550100"), TEXT("+05555550100"), TEXT("+1 555 555 0100"), TEXT("+1555555010012345"), TEXT("+1555-555"), TEXT("+") })
    {
        TestFalse(FString::Printf(TEXT("rejects '%s'"), Bad), UInvoLibrary::IsE164Phone(Bad));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoUrlTest, "InvoSDK.Core.Urls", INVO_TEST_FLAGS)
bool FInvoUrlTest::RunTest(const FString& Parameters)
{
    TestTrue(TEXT("https"), UInvoLibrary::SecureBaseUrlProblem(TEXT("https://invo.network")).IsEmpty());
    TestTrue(TEXT("https path"), UInvoLibrary::SecureBaseUrlProblem(TEXT("https://sandbox.invo.network/sandbox")).IsEmpty());
    TestTrue(TEXT("localhost"), UInvoLibrary::SecureBaseUrlProblem(TEXT("http://localhost:8080")).IsEmpty());
    TestTrue(TEXT("loopback"), UInvoLibrary::SecureBaseUrlProblem(TEXT("http://127.0.0.1:3000/api")).IsEmpty());
    TestTrue(TEXT("ipv6 loopback"), UInvoLibrary::SecureBaseUrlProblem(TEXT("http://[::1]:3000")).IsEmpty());
    TestFalse(TEXT("plain http"), UInvoLibrary::SecureBaseUrlProblem(TEXT("http://invo.network")).IsEmpty());
    TestFalse(TEXT("localhost lookalike"), UInvoLibrary::SecureBaseUrlProblem(TEXT("http://localhost.evil.com")).IsEmpty());
    TestFalse(TEXT("no scheme"), UInvoLibrary::SecureBaseUrlProblem(TEXT("invo.network")).IsEmpty());
    TestFalse(TEXT("file"), UInvoLibrary::SecureBaseUrlProblem(TEXT("file:///etc/passwd")).IsEmpty());
    // The reason goes to the log, so it never repeats what was typed.
    TestFalse(TEXT("value not repeated"), UInvoLibrary::SecureBaseUrlProblem(TEXT("MADEUP")).Contains(TEXT("MADEUP")));
    TestFalse(TEXT("scheme not repeated"), UInvoLibrary::SecureBaseUrlProblem(TEXT("MADEUP://x")).Contains(TEXT("MADEUP"), ESearchCase::IgnoreCase));

    TestEqual(TEXT("query stripped"), UInvoLibrary::RedactUrl(TEXT("https://x/api/a?email=p@x.com")), FString(TEXT("https://x/api/a")));
    TestEqual(TEXT("by-email redacted"), UInvoLibrary::RedactUrl(TEXT("https://x/api/player-balances/player/by-email/p%40x.com")),
              FString(TEXT("https://x/api/player-balances/player/by-email/<redacted>")));

    TestEqual(TEXT("header CRLF"), UInvoLibrary::SanitizeHeaderValue(TEXT("Bearer abc\r\nX-Evil: 1")), FString(TEXT("Bearer abcX-Evil: 1")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoKeyTest, "InvoSDK.Core.Keys", INVO_TEST_FLAGS)
bool FInvoKeyTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("test key"), UInvoLibrary::KeyEnvironment(TEXT("ivsdk_test_abc")), FString(TEXT("Sandbox")));
    TestEqual(TEXT("live key"), UInvoLibrary::KeyEnvironment(TEXT("ivsdk_live_abc")), FString(TEXT("Production")));
    TestTrue(TEXT("unknown"), UInvoLibrary::KeyEnvironment(TEXT("sk_abc")).IsEmpty());
    TestTrue(TEXT("case-sensitive"), UInvoLibrary::KeyEnvironment(TEXT("IVSDK_TEST_abc")).IsEmpty());
    TestTrue(TEXT("request ids are unique"), UInvoLibrary::NewClientRequestId() != UInvoLibrary::NewClientRequestId());
    TestTrue(TEXT("request id prefix"), UInvoLibrary::NewClientRequestId().StartsWith(TEXT("unreal-")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoErrorTest, "InvoSDK.Core.Errors", INVO_TEST_FLAGS)
bool FInvoErrorTest::RunTest(const FString& Parameters)
{
    FInvoError Coded = FInvoError::FromResponse(400, ParseJson(TEXT("{\"error\":\"Not enough\",\"code\":\"INSUFFICIENT_BALANCE\"}")), FString(), TEXT("req-1"));
    TestEqual(TEXT("code"), Coded.Code, FString(TEXT("INSUFFICIENT_BALANCE")));
    TestEqual(TEXT("message"), Coded.Message, FString(TEXT("Not enough")));
    TestEqual(TEXT("request id"), Coded.RequestId, FString(TEXT("req-1")));
    TestTrue(TEXT("insufficient"), UInvoLibrary::IsInsufficientBalance(Coded));

    FInvoError Throttled = FInvoError::FromResponse(429, ParseJson(TEXT("{\"error\":\"insufficient balance attempts\",\"retry_after\":7}")), FString(), FString());
    TestFalse(TEXT("429 is not a balance problem"), UInvoLibrary::IsInsufficientBalance(Throttled));
    TestTrue(TEXT("rate limited"), UInvoLibrary::IsRateLimited(Throttled));
    TestEqual(TEXT("retry after"), UInvoLibrary::GetRetryAfterSeconds(Throttled), 7.f);

    FInvoError Promoted = FInvoError::FromResponse(409, ParseJson(TEXT("{\"error\":\"receiver_not_enrolled_use_claim_code\"}")), FString(), FString());
    TestEqual(TEXT("promoted token"), Promoted.Code, FString(TEXT("receiver_not_enrolled_use_claim_code")));
    TestTrue(TEXT("not enrolled"), UInvoLibrary::IsReceiverNotEnrolled(Promoted));

    FInvoError Bare = FInvoError::FromResponse(400, ParseJson(TEXT("{\"error\":\"invalid_grant\"}")), FString(), FString());
    TestTrue(TEXT("bare token not promoted by default"), Bare.Code.IsEmpty());
    TestEqual(TEXT("bare token promoted on request"), Bare.PromoteBareErrorToken().Code, FString(TEXT("invalid_grant")));
    FInvoError Sentence = FInvoError::FromResponse(400, ParseJson(TEXT("{\"error\":\"Something went wrong\"}")), FString(), FString());
    TestTrue(TEXT("sentence never promoted"), Sentence.PromoteBareErrorToken().Code.IsEmpty());

    FInvoError Other = FInvoError::FromResponse(401, ParseJson(TEXT("{\"error\":\"x\",\"code\":\"KEY_FOR_OTHER_ENVIRONMENT\"}")), FString(), FString());
    TestTrue(TEXT("other env"), UInvoLibrary::IsKeyForOtherEnvironment(Other));
    TestTrue(TEXT("other env message names the prefixes"), Other.Message.Contains(TEXT("ivsdk_test_")) && Other.Message.Contains(TEXT("ivsdk_live_")));

    FInvoError Scope = FInvoError::FromResponse(403, ParseJson(TEXT("{\"error\":\"passkey_scope_game\",\"error_code\":\"PASSKEY_SCOPE_GAME\",\"code\":\"PASSKEY_SCOPE_GAME\",\"message\":\"This passkey was set up in another app and can approve only that app's transactions. Set up a passkey here to approve this one.\"}")), FString(), FString());
    TestTrue(TEXT("passkey scope"), UInvoLibrary::IsPasskeyScopeGame(Scope));
    TestTrue(TEXT("passkey scope keeps the sentence"), Scope.Message.StartsWith(TEXT("This passkey was set up in another app")));
    FInvoError Required = FInvoError::FromResponse(409, ParseJson(TEXT("{\"error\":\"passkey_required\",\"error_code\":\"PASSKEY_REQUIRED\",\"message\":\"A passkey is required to approve this send.\"}")), FString(), FString());
    TestTrue(TEXT("passkey required"), UInvoLibrary::IsPasskeyRequired(Required));
    TestFalse(TEXT("passkey required is not a duplicate"), UInvoLibrary::IsDuplicateRequest(Required));
    TestEqual(TEXT("passkey required keeps the sentence"), Required.Message, FString(TEXT("A passkey is required to approve this send.")));
    TestTrue(TEXT("enrolment required read"), UInvoLibrary::IsPasskeyEnrolmentRequired(FInvoResult::Success(ParseJson(TEXT("{\"passkey_enrolment_required\":true}")))));
    TestFalse(TEXT("enrolment required absent"), UInvoLibrary::IsPasskeyEnrolmentRequired(FInvoResult::Success(ParseJson(TEXT("{\"transaction_id\":\"t\"}")))));

    FInvoError Text = FInvoError::FromResponse(502, nullptr, TEXT("Bad Gateway"), FString());
    TestEqual(TEXT("text body"), Text.Message, FString(TEXT("Bad Gateway")));
    FInvoError Empty = FInvoError::FromResponse(500, nullptr, FString(), FString());
    TestEqual(TEXT("empty body"), Empty.Message, FString(TEXT("INVO request failed (HTTP 500)")));

    TestEqual(TEXT("header retry-after"), UInvoLibrary::RetryAfterSeconds(nullptr, TEXT("3")), 3.0);
    TestEqual(TEXT("no retry-after"), UInvoLibrary::RetryAfterSeconds(nullptr, FString()), -1.0);
    TestEqual(TEXT("iso retry-after is not seconds"), UInvoLibrary::RetryAfterSeconds(ParseJson(TEXT("{\"retry_after\":\"2026-10-29T00:00:00Z\"}")), FString()), -1.0);
    return true;
}

/** A fake transport that answers each call from a queue and records what was sent. */
struct FFakeTransport
{
    TArray<FInvoRawResponse> Answers;
    TArray<FString> Calls;
    TArray<TMap<FString, FString>> Headers;

    FInvoTransport Make()
    {
        return [this](const FString& Verb, const FString& Url, const TMap<FString, FString>& InHeaders, const FString&, TFunction<void(const FInvoRawResponse&)> Done)
        {
            Calls.Add(Verb + TEXT(" ") + Url);
            Headers.Add(InHeaders);
            FInvoRawResponse Raw;
            if (Answers.Num() > 0)
            {
                Raw = Answers[0];
                Answers.RemoveAt(0);
            }
            else
            {
                Raw.bNetworkError = true;
            }
            Done(Raw);
        };
    }

    static FInvoRawResponse Status(int32 Code, const FString& Body)
    {
        FInvoRawResponse Raw;
        Raw.Status = Code;
        Raw.Body = Body;
        return Raw;
    }
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoHttpTest, "InvoSDK.Core.Http", INVO_TEST_FLAGS)
bool FInvoHttpTest::RunTest(const FString& Parameters)
{
    TSharedRef<FInvoHttp> Http = MakeShared<FInvoHttp>();
    AddExpectedError(TEXT("Base URL must use https://"), EAutomationExpectedErrorFlags::Contains, 1);
    TestFalse(TEXT("refuses plain http"), Http->Configure(TEXT("http://invo.network")).IsEmpty());
    TestTrue(TEXT("accepts https"), Http->Configure(TEXT("https://sandbox.invo.network/sandbox/")).IsEmpty());
    TestEqual(TEXT("trailing slash trimmed"), Http->GetBaseUrl(), FString(TEXT("https://sandbox.invo.network/sandbox")));

    // Success parses the JSON body and sends the agent and auth headers (sanitised).
    {
        FFakeTransport Fake;
        Fake.Answers.Add(FFakeTransport::Status(200, TEXT("{\"balances\":[]}")));
        Http->SetTransport(Fake.Make());
        FInvoResult Got;
        TMap<FString, FString> Auth;
        Auth.Add(TEXT("Authorization"), TEXT("Bearer t\r\nX: 1"));
        Http->Get(TEXT("/api/sdk/balance"), Auth, [&Got](const FInvoResult& R) { Got = R; });
        TestTrue(TEXT("ok"), Got.bOk);
        TestTrue(TEXT("parsed"), Got.Object()->HasField(TEXT("balances")));
        TestEqual(TEXT("url"), Fake.Calls[0], FString(TEXT("GET https://sandbox.invo.network/sandbox/api/sdk/balance")));
        TestEqual(TEXT("auth sanitised"), Fake.Headers[0].FindRef(TEXT("Authorization")), FString(TEXT("Bearer tX: 1")));
        TestTrue(TEXT("user agent"), Fake.Headers[0].FindRef(TEXT("User-Agent")).StartsWith(TEXT("invonetwork-unreal-sdk/")));
    }

    // A non-idempotent POST is never retried, even on 503 or a network error.
    {
        FFakeTransport Fake;
        Fake.Answers.Add(FFakeTransport::Status(503, TEXT("{\"error\":\"down\"}")));
        Http->SetTransport(Fake.Make());
        FInvoResult Got;
        Http->Post(TEXT("/api/checkout/sessions"), MakeShared<FJsonObject>(), {}, false, [&Got](const FInvoResult& R) { Got = R; });
        TestFalse(TEXT("failed"), Got.bOk);
        TestEqual(TEXT("one call only"), Fake.Calls.Num(), 1);
        TestEqual(TEXT("status"), Got.Error.Status, 503);
    }

    // A 4xx is final even when idempotent.
    {
        FFakeTransport Fake;
        Fake.Answers.Add(FFakeTransport::Status(400, TEXT("{\"error\":\"bad\",\"code\":\"INVALID_INPUT\"}")));
        Http->SetTransport(Fake.Make());
        FInvoResult Got;
        Http->Get(TEXT("/api/x"), {}, [&Got](const FInvoResult& R) { Got = R; });
        TestEqual(TEXT("one call only"), Fake.Calls.Num(), 1);
        TestEqual(TEXT("code"), Got.Error.Code, FString(TEXT("INVALID_INPUT")));
    }

    // A 3xx is never treated as success.
    {
        FFakeTransport Fake;
        Fake.Answers.Add(FFakeTransport::Status(302, FString()));
        Http->SetTransport(Fake.Make());
        FInvoResult Got;
        Http->Get(TEXT("/api/x"), {}, [&Got](const FInvoResult& R) { Got = R; });
        TestFalse(TEXT("redirect is an error"), Got.bOk);
    }

    // Absolute URLs must be https too.
    {
        FInvoResult Got;
        Http->PostUrl(TEXT("http://example.com/token"), nullptr, {}, [&Got](const FInvoResult& R) { Got = R; });
        TestEqual(TEXT("refused"), Got.Error.Code, FString(TEXT("INVALID_INPUT")));
    }

    Http->SetTransport(nullptr);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoApprovalHelpersTest, "InvoSDK.Core.ApprovalHelpers", INVO_TEST_FLAGS)
bool FInvoApprovalHelpersTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("transfer"), UInvoSubsystem::SettlePath(TEXT("t1"), TEXT("transfer")), FString(TEXT("/api/sdk/transfers/t1/approve")));
    TestEqual(TEXT("send"), UInvoSubsystem::SettlePath(TEXT("t1"), TEXT("send")), FString(TEXT("/api/sdk/send/t1/approve")));
    TestEqual(TEXT("send receipt"), UInvoSubsystem::SettlePath(TEXT("t1"), TEXT("send_receipt")), FString(TEXT("/api/sdk/send/t1/confirm-receipt")));
    TestEqual(TEXT("transfer receipt"), UInvoSubsystem::SettlePath(TEXT("t1"), TEXT("transfer_receipt")), FString(TEXT("/api/sdk/transfers/t1/confirm-receipt")));
    TestFalse(TEXT("id is encoded"), UInvoSubsystem::SettlePath(TEXT("a/../b"), TEXT("send")).Contains(TEXT("/../")));

    TestTrue(TEXT("send past pending_claim"), UInvoSubsystem::IsPastStep(TEXT("send"), TEXT("pending_claim")));
    TestTrue(TEXT("transfer completed"), UInvoSubsystem::IsPastStep(TEXT("transfer"), TEXT("Completed")));
    TestFalse(TEXT("receipt not past pending_claim"), UInvoSubsystem::IsPastStep(TEXT("send_receipt"), TEXT("pending_claim")));
    TestFalse(TEXT("unknown status fails closed"), UInvoSubsystem::IsPastStep(TEXT("send"), TEXT("mystery")));
    TestFalse(TEXT("empty status"), UInvoSubsystem::IsPastStep(TEXT("send"), FString()));

    TestEqual(TEXT("first wait default"), UInvoSubsystem::NextPollInterval(0, FString(), 0), 5);
    TestEqual(TEXT("first wait stated"), UInvoSubsystem::NextPollInterval(0, FString(), 3), 3);
    TestEqual(TEXT("slow down"), UInvoSubsystem::NextPollInterval(5, TEXT("slow_down"), 5), 10);
    TestEqual(TEXT("pending keeps stated"), UInvoSubsystem::NextPollInterval(10, TEXT("authorization_pending"), 5), 5);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoQrCodeTest, "InvoSDK.Core.QrCode", INVO_TEST_FLAGS)
bool FInvoQrCodeTest::RunTest(const FString& Parameters)
{
    // Expected grid from Project Nayuki's reference encoder (byte mode, medium ECC, automatic mask 2).
    static const TCHAR* Expected[] = {
        TEXT("#######..#.###....#######"),
        TEXT("#.....#...#..####.#.....#"),
        TEXT("#.###.#.#.......#.#.###.#"),
        TEXT("#.###.#.#######...#.###.#"),
        TEXT("#.###.#.#..#.#..#.#.###.#"),
        TEXT("#.....#.#.#.####..#.....#"),
        TEXT("#######.#.#.#.#.#.#######"),
        TEXT("........#.#.#...#........"),
        TEXT("#.#####....#.####.#####.."),
        TEXT("#..#.#.#.#.##...#..#...#."),
        TEXT(".##...###..##.##.#...#.##"),
        TEXT("#.###.....#...#.##.#....#"),
        TEXT("###############..##.#.###"),
        TEXT("#..#...#.#....#.#..#.#.#."),
        TEXT("#.#...#..#.##.###.####.##"),
        TEXT("#.##.#.###.#...#.#.##...#"),
        TEXT("#...#.#.#.#####.#####.#.."),
        TEXT("........###.#.###...##..."),
        TEXT("#######..##..##.#.#.#.###"),
        TEXT("#.....#.#####.#.#...##.##"),
        TEXT("#.###.#.##.##########.#.."),
        TEXT("#.###.#.#.##.#.####.#####"),
        TEXT("#.###.#.#.#.###.##...##.#"),
        TEXT("#.....#...###.###.####..#"),
        TEXT("#######.###..###.#.######"),
    };

    int32 Size = 0;
    TArray<bool> Modules;
    TestTrue(TEXT("encodes"), UInvoQrCodeLibrary::EncodeQrModules(TEXT("https://docs.invo.network"), Size, Modules));
    TestEqual(TEXT("version 2 size"), Size, 25);
    if (Size == 25 && Modules.Num() == 25 * 25)
    {
        for (int32 Y = 0; Y < Size; ++Y)
        {
            FString Row;
            for (int32 X = 0; X < Size; ++X)
            {
                Row.AppendChar(Modules[Y * Size + X] ? TEXT('#') : TEXT('.'));
            }
            TestEqual(FString::Printf(TEXT("row %d"), Y), Row, FString(Expected[Y]));
        }
    }

    TestFalse(TEXT("empty refused"), UInvoQrCodeLibrary::EncodeQrModules(FString(), Size, Modules));
    TestFalse(TEXT("too long refused"), UInvoQrCodeLibrary::EncodeQrModules(FString::ChrN(3000, TEXT('a')), Size, Modules));
    TestEqual(TEXT("failure clears size"), Size, 0);
    TestTrue(TEXT("largest byte payload fits"), UInvoQrCodeLibrary::EncodeQrModules(FString::ChrN(2331, TEXT('a')), Size, Modules));
    TestEqual(TEXT("version 40"), Size, 177);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoMockTest, "InvoSDK.Core.Mock", INVO_TEST_FLAGS)
bool FInvoMockTest::RunTest(const FString& Parameters)
{
    // The offline mock follows the real approval sequence, so the wallet demo behaves like the sandbox.
    FInvoMock::Reset();
    const FString Base = TEXT("https://sandbox.invo.network/sandbox");
    auto Call = [&Base](const TCHAR* Verb, const FString& Path, const FString& Body)
    {
        const FInvoRawResponse R = FInvoMock::Handle(Verb, Base + Path, Body);
        return TPair<int32, TSharedPtr<FJsonObject>>(R.Status, ParseJson(R.Body));
    };

    auto Send = Call(TEXT("POST"), TEXT("/api/currency-sends/initiate-send"), TEXT("{}"));
    TestEqual(TEXT("initiate ok"), Send.Key, 200);
    const FString Txn = Send.Value->GetStringField(TEXT("transaction_id"));

    auto Begin = Call(TEXT("POST"), TEXT("/api/sdk/approvals/device/begin"), FString::Printf(TEXT("{\"transaction_id\":\"%s\",\"flow\":\"send\"}"), *Txn));
    TestEqual(TEXT("begin ok"), Begin.Key, 200);
    const FString Device = Begin.Value->GetStringField(TEXT("device_code"));
    TestTrue(TEXT("https approval link"), Begin.Value->GetStringField(TEXT("verification_uri_complete")).StartsWith(TEXT("https://")));

    const FString DeviceBody = FString::Printf(TEXT("{\"device_code\":\"%s\"}"), *Device);
    const FString SettlePath = FString::Printf(TEXT("/api/sdk/send/%s/approve"), *Txn);
    TestEqual(TEXT("settle before approval refused"), Call(TEXT("POST"), SettlePath, DeviceBody).Key, 400);
    auto Poll1 = Call(TEXT("POST"), TEXT("/api/sdk/approvals/device/poll"), DeviceBody);
    TestEqual(TEXT("first poll pending"), Poll1.Value->GetStringField(TEXT("error")), FString(TEXT("authorization_pending")));
    auto Poll2 = Call(TEXT("POST"), TEXT("/api/sdk/approvals/device/poll"), DeviceBody);
    TestEqual(TEXT("second poll approved"), Poll2.Value->GetStringField(TEXT("status")), FString(TEXT("approved")));
    auto Settle = Call(TEXT("POST"), SettlePath, DeviceBody);
    TestEqual(TEXT("settle ok"), Settle.Key, 200);
    auto Again = Call(TEXT("POST"), SettlePath, DeviceBody);
    TestEqual(TEXT("second settle not pending"), Again.Value->GetStringField(TEXT("code")), FString(TEXT("TRANSACTION_NOT_PENDING")));

    auto Broke = Call(TEXT("POST"), TEXT("/api/item-purchases/purchase-item"), TEXT("{\"total_price\":\"5000\"}"));
    TestEqual(TEXT("insufficient balance"), Broke.Value->GetStringField(TEXT("code")), FString(TEXT("INSUFFICIENT_BALANCE")));
    auto Bought = Call(TEXT("POST"), TEXT("/api/item-purchases/purchase-item"), TEXT("{\"total_price\":\"20\"}"));
    TestEqual(TEXT("purchase spends the balance"), Bought.Value->GetStringField(TEXT("new_balance")), FString(TEXT("100.00")));
    TestEqual(TEXT("unknown route 404"), Call(TEXT("GET"), TEXT("/api/nope"), FString()).Key, 404);
    FInvoMock::Reset();
    return true;
}

/** Holds every request until the test answers it. */
struct FHeldTransport
{
    TArray<FString> Asked; // "path token"
    TArray<TFunction<void(const FInvoRawResponse&)>> Waiting;

    FInvoTransport Make()
    {
        return [this](const FString&, const FString& Url, const TMap<FString, FString>& Headers, const FString&, TFunction<void(const FInvoRawResponse&)> Done)
        {
            FString Token = Headers.FindRef(TEXT("Authorization"));
            Token.RemoveFromStart(TEXT("Bearer "));
            Asked.Add(Url + TEXT(" ") + Token);
            Waiting.Add(MoveTemp(Done));
        };
    }

    void Answer(int32 Index, int32 Status, const TCHAR* Body)
    {
        TFunction<void(const FInvoRawResponse&)> Done = Waiting[Index];
        Done(FFakeTransport::Status(Status, Body));
    }

    bool LastAsked(const TCHAR* End) const { return Asked.Num() > 0 && Asked[Asked.Num() - 1].EndsWith(End); }
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInvoPlayerChangeTest, "InvoSDK.Core.PlayerChange", INVO_TEST_FLAGS)
bool FInvoPlayerChangeTest::RunTest(const FString& Parameters)
{
    // Player A plays, and B signs in on the same device while a call of A is on its way.
    UInvoSDKSettings* Settings = GetMutableDefault<UInvoSDKSettings>();
    const FString EndpointBefore = Settings->PlayerTokenEndpoint;
    Settings->PlayerTokenEndpoint = TEXT("https://game.example/token");
    const TCHAR* Expired = TEXT("{\"error\":\"expired\",\"code\":\"SDK_TOKEN_EXPIRED\"}");
    const TCHAR* Coins900 = TEXT("{\"balances\":[{\"available_balance\":\"900\"}]}");
    const TCHAR* Coins5 = TEXT("{\"balances\":[{\"available_balance\":\"5\"}]}");
    const TCHAR* TokenA = TEXT("{\"token\":\"token-a\"}");
    const TCHAR* TokenB = TEXT("{\"token\":\"token-b\"}");
    const FString Changed = TEXT("SDK_PLAYER_CHANGED");

    // The player's email first or their token first: games do both.
    for (const bool bTokenFirst : { false, true })
    {
        UGameInstance* Game = nullptr;
        UInvoSubsystem* Invo = nullptr;
        FHeldTransport Net;
        FInvoResult Got;
        int32 Answers = 0;
        int32 Changes = 0;
        FInvoResultCallback Done = [&Got, &Answers](const FInvoResult& Result) { Got = Result; ++Answers; };

        auto SignIn = [&](const TCHAR* Email, const TCHAR* Phone, const TCHAR* Token)
        {
            if (bTokenFirst) { Invo->SetPlayerToken(Token); }
            Invo->SetActivePlayer(Email, Phone, FString());
            if (!bTokenFirst) { Invo->SetPlayerToken(Token); }
        };
        auto BSignsIn = [&] { SignIn(TEXT("b@example.com"), TEXT("+15555550102"), TEXT("token-b")); };
        // A new game in which A is signed in through the game's server.
        auto Start = [&]
        {
            if (Game)
            {
                Game->Shutdown();
            }
            Game = NewObject<UGameInstance>(GEngine);
            Game->Init();
            Invo = Game->GetSubsystem<UInvoSubsystem>();
            Net.Asked.Reset();
            Net.Waiting.Reset();
            Invo->Setup(EInvoEnvironment::Sandbox);
            Invo->SetTransportForTesting(Net.Make());
            Invo->LoginViaBackendNative(TEXT("{\"session\":\"a\"}"), nullptr);
            Net.Answer(0, 200, TokenA);
            Invo->SetActivePlayer(TEXT("a@example.com"), TEXT("+15555550101"), FString());
            Changes = 0;
            Invo->OnActivePlayerChangedNative.AddLambda([&Changes] { ++Changes; });
            Answers = 0;
            Got = FInvoResult();
        };
        auto PhoneNow = [&]
        {
            FString Email, Phone, Name;
            Invo->GetActivePlayer(Email, Phone, Name);
            return Phone;
        };

        Start();
        Invo->SetActivePlayer(TEXT("A@example.com"), TEXT("+15555550101"), TEXT("Ann"));
        TestEqual(TEXT("the same player is no change"), Changes, 0);
        Invo->GetBalanceNative(Done);
        BSignsIn();
        TestEqual(TEXT("one change is announced once"), Changes, 1);
        Net.Answer(1, 200, Coins900);
        TestEqual(TEXT("A's coins are not given to B"), Answers, 0);
        TestTrue(TEXT("B's are asked for"), Net.LastAsked(TEXT("/api/sdk/balance token-b")));
        Net.Answer(2, 200, Coins5);
        TestTrue(TEXT("and given"), Got.bOk && Got.Object()->GetArrayField(TEXT("balances"))[0]->AsObject()->GetStringField(TEXT("available_balance")) == TEXT("5"));

        // A signs in twice more before.
        Start();
        SignIn(TEXT("a@example.com"), TEXT("+15555550101"), TEXT("token-a2"));
        SignIn(TEXT("a@example.com"), TEXT("+15555550101"), TEXT("token-a2"));
        FInvoResult Early;
        Invo->OnActivePlayerChangedNative.AddLambda([&] { Invo->GetPendingCollectNative([&Early](const FInvoResult& Result) { Early = Result; }); });
        const int32 Next = Net.Asked.Num();
        BSignsIn();
        Net.Answer(Next, 200, TEXT("{\"pending\":[{\"transfer_id\":\"T1\"}]}"));
        TestTrue(TEXT("a list asked with A's second token is not given to B"), Early.bOk == Net.Asked[Next].EndsWith(TEXT("token-b")));
        Invo->GetBalanceNative(Done);
        TestTrue(TEXT("B's token is taken for B's"), Net.LastAsked(TEXT("/api/sdk/balance token-b")));

        // A new token of the same player while a list is on its way: it is asked for once more.
        Start();
        Invo->GetPendingCollectNative(Done);
        Invo->SetPlayerToken(TEXT("token-a2"));
        Net.Answer(1, 200, TEXT("{\"pending\":[]}"));
        TestTrue(TEXT("asked with the new token"), Answers == 0 && Net.LastAsked(TEXT("/transfers/pending token-a2")));
        Net.Answer(2, 200, TEXT("{\"pending\":[]}"));
        TestTrue(TEXT("and answered once"), Answers == 1 && Got.bOk);

        Start();
        Invo->SettlePhoneApprovalNative(TEXT("T1"), TEXT("send"), TEXT("code"), Done);
        BSignsIn();
        Net.Answer(1, 401, Expired);
        TestEqual(TEXT("a refused call of A is not repeated"), Net.Asked.Num(), 2);
        TestEqual(TEXT("and says why"), Got.Error.Code, Changed);

        Start();
        Invo->SettlePhoneApprovalNative(TEXT("T1"), TEXT("send"), TEXT("code"), Done);
        Net.Answer(1, 401, Expired);
        TestTrue(TEXT("a new token is asked for"), Net.Asked.Num() == 3 && Net.Asked[2].Contains(TEXT("game.example/token")));
        BSignsIn();
        TestEqual(TEXT("A's call ends at once"), Got.Error.Code, Changed);
        Net.Answer(2, 200, TEXT("{\"token\":\"token-a2\"}"));
        TestTrue(TEXT("nothing is sent for it, and nobody hears twice"), Net.Asked.Num() == 3 && Answers == 1);
        Invo->GetPendingCollectNative(Done);
        TestTrue(TEXT("B's token stays"), Net.LastAsked(TEXT("/transfers/pending token-b")));
        Net.Answer(3, 401, Expired);
        TestTrue(TEXT("and is not renewed with A's login"), Net.Asked.Num() == 4 && UInvoLibrary::IsTokenExpired(Got.Error));

        Start();
        Invo->SettlePhoneApprovalNative(TEXT("T1"), TEXT("send"), TEXT("code"), Done);
        Net.Answer(1, 401, Expired);
        Net.Answer(2, 200, TEXT("{\"token\":\"token-a2\"}"));
        TestTrue(TEXT("the same player's call is repeated"), Net.LastAsked(TEXT("/send/T1/approve token-a2")));

        Start();
        Invo->GetPendingCollectNative(Done);
        BSignsIn();
        Net.Answer(1, 200, TEXT("{\"pending\":[{\"transfer_id\":\"T1\"}]}"));
        TestEqual(TEXT("A's list is not given to B"), Got.Error.Code, Changed);

        Start();
        Invo->SetActivePlayer(TEXT("b@example.com"), FString(), FString());
        Invo->GetBalanceNative(Done);
        TestTrue(TEXT("no balance with A's token"), Net.Asked.Num() == 1 && Got.Error.Code == Changed && !Invo->IsPlayerReady());
        Invo->SetActivePlayer(TEXT("a@example.com"), FString(), FString());
        Invo->GetBalanceNative(Done);
        TestTrue(TEXT("A comes back, and their token is still good"), Net.LastAsked(TEXT("/api/sdk/balance token-a")) && Invo->IsPlayerReady());

        Start();
        Invo->ChangePlayerPhoneNative(TEXT("+15555550199"), Done);
        BSignsIn();
        Net.Answer(1, 200, TEXT("{\"status\":\"updated\"}"));
        TestEqual(TEXT("A's new number is not B's"), PhoneNow(), FString(TEXT("+15555550102")));

        Start();
        Invo->OpenCheckoutNative(TEXT("5"), Done);
        BSignsIn();
        Net.Answer(1, 200, TEXT("{\"checkout_url\":\"https://example.com/pay\"}"));
        TestEqual(TEXT("A's payment page is not opened for B"), Got.Error.Code, Changed);

        // Two sign-ins at once: the one started last counts, whichever is answered first.
        for (const bool bLastIsFaster : { false, true })
        {
            Start();
            FInvoResult First;
            Invo->LoginViaBackendNative(TEXT("{\"session\":\"a\"}"), [&First](const FInvoResult& Result) { First = Result; });
            Invo->LoginViaBackendNative(TEXT("{\"session\":\"b\"}"), Done);
            Net.Answer(bLastIsFaster ? 2 : 1, 200, bLastIsFaster ? TokenB : TokenA);
            Net.Answer(bLastIsFaster ? 1 : 2, 200, bLastIsFaster ? TokenA : TokenB);
            Invo->SetActivePlayer(TEXT("b@example.com"), FString(), FString());
            Invo->GetBalanceNative(nullptr);
            TestTrue(TEXT("B is signed in"), Got.bOk && Net.LastAsked(TEXT("/api/sdk/balance token-b")));
            TestEqual(TEXT("a login that is too late fails"), First.bOk, !bLastIsFaster);

            Start();
            Invo->LoginSandboxNative(TEXT("c@example.com"), TEXT("+15555550103"), FString(), nullptr);
            Invo->LoginSandboxNative(TEXT("b@example.com"), TEXT("+15555550102"), FString(), Done);
            Net.Answer(bLastIsFaster ? 2 : 1, 200, bLastIsFaster ? TokenB : TEXT("{\"token\":\"token-c\"}"));
            Net.Answer(bLastIsFaster ? 1 : 2, 200, bLastIsFaster ? TEXT("{\"token\":\"token-c\"}") : TokenB);
            Invo->GetBalanceNative(nullptr);
            TestTrue(TEXT("the same in the sandbox"), Got.bOk && PhoneNow() == TEXT("+15555550102") && Net.LastAsked(TEXT("/api/sdk/balance token-b")));
        }
        Game->Shutdown();
    }
    Settings->PlayerTokenEndpoint = EndpointBefore;
    return true;
}

#undef INVO_TEST_FLAGS

#endif // WITH_DEV_AUTOMATION_TESTS
