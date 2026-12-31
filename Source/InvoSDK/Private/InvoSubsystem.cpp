#include "InvoSubsystem.h"
#include "InvoBrowser.h"
#include "InvoHttp.h"
#include "InvoMock.h"
#include "InvoOpenSale.h"
#include "InvoLibrary.h"
#include "InvoSDKSettings.h"
#include "InvoHostedApproval.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformMisc.h"
#include "Misc/DateTime.h"

DEFINE_LOG_CATEGORY_STATIC(LogInvo, Log, All);

namespace
{
    const TCHAR* SecretEnvVar = TEXT("INVO_SANDBOX_SECRET");

    bool IsPresent(const FString& Value)
    {
        return !Value.TrimStartAndEnd().IsEmpty();
    }

    bool IsApprovalFlow(const FString& Flow)
    {
        return Flow == TEXT("transfer") || Flow == TEXT("send") || Flow == TEXT("send_receipt") || Flow == TEXT("transfer_receipt");
    }

    bool IsPollOutcome(const FString& Value)
    {
        return Value == TEXT("approved") || Value == TEXT("authorization_pending") || Value == TEXT("slow_down")
            || Value == TEXT("access_denied") || Value == TEXT("expired_token");
    }

    FInvoResult Fail(const FInvoError& Error)
    {
        return FInvoResult::Failure(Error);
    }

    /** Device-approval routes answer RFC 8628 errors as a bare `error` token; promote it to Code. */
    FInvoResult WithBareCode(const FInvoResult& Result)
    {
        FInvoResult Out = Result;
        if (!Out.bOk)
        {
            Out.Error.PromoteBareErrorToken();
        }
        return Out;
    }

    /** Money amounts go on the wire as JSON numbers parsed from the validated decimal string. */
    void SetMoneyField(const TSharedRef<FJsonObject>& Body, const FString& Field, const FString& Value)
    {
        Body->SetNumberField(Field, FCString::Atod(*Value));
    }

    /** Game ids are numeric on the platform; send them as numbers. */
    void SetGameIdField(const TSharedRef<FJsonObject>& Body, const FString& Field, const FString& Value)
    {
        Body->SetNumberField(Field, FCString::Atod(*Value));
    }
}

void UInvoSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);
    Http = MakeShared<FInvoHttp>();
    const UInvoSDKSettings* Settings = GetDefault<UInvoSDKSettings>();
    Setup(Settings->Environment);
}

void UInvoSubsystem::Deinitialize()
{
    // In-flight requests hold weak pointers to the transport, so dropping it cancels their callbacks.
    Http.Reset();
    GameServerHttp.Reset();
    RefreshWaiters.Empty();
    Super::Deinitialize();
}

FString UInvoSubsystem::DefaultBaseUrl(EInvoEnvironment InEnvironment)
{
    return InEnvironment == EInvoEnvironment::Production ? TEXT("https://invo.network") : TEXT("https://sandbox.invo.network/sandbox");
}

bool UInvoSubsystem::Setup(EInvoEnvironment InEnvironment, const FString& BaseUrlOverride)
{
    const FString Base = BaseUrlOverride.IsEmpty() ? DefaultBaseUrl(InEnvironment) : BaseUrlOverride;
    const FString Problem = UInvoLibrary::SecureBaseUrlProblem(Base);
    if (!Problem.IsEmpty())
    {
        // Refuse BEFORE changing anything: a failed Setup leaves the working configuration intact.
        UE_LOG(LogInvo, Error, TEXT("[Invo] %s"), *Problem);
        return false;
    }
    Environment = InEnvironment;
    GameId = GetDefault<UInvoSDKSettings>()->GameIdFor(InEnvironment);
    Http->Configure(Base);
    GameServerHttp.Reset();
    return true;
}

// ---------------------------------------------------------------- routing

FString UInvoSubsystem::ResolveSandboxSecret()
{
    FString Secret = FPlatformMisc::GetEnvironmentVariable(SecretEnvVar);
    Secret.TrimStartAndEndInline();
    if (Secret.IsEmpty())
    {
        Secret = GetDefault<UInvoSDKLocalSettings>()->SandboxSecret;
        Secret.TrimStartAndEndInline();
    }
    return Secret;
}

FString UInvoSubsystem::CommerceProblem() const
{
    if (Http.IsValid() && Http->HasTransportOverride())
    {
        return FString();
    }
    if (Environment == EInvoEnvironment::Sandbox)
    {
#if UE_BUILD_SHIPPING
        return TEXT("Direct sandbox mode is disabled in Shipping builds: a key inside a shipped game is exposed to every player. Use production with your game server.");
#else
        const FString Secret = ResolveSandboxSecret();
        if (Secret.IsEmpty())
        {
            return TEXT("No sandbox Platform API key. Set INVO_SANDBOX_SECRET, or Project Settings > Plugins > Invo SDK (Local). Get one in Test mode at console.invo.network/test.");
        }
        if (UInvoLibrary::KeyEnvironment(Secret) == TEXT("Production"))
        {
            return TEXT("That is a production key (ivsdk_live_). Production keys stay on your game server; the sandbox takes an ivsdk_test_ key.");
        }
        return FString();
#endif
    }
    FString Server = GetDefault<UInvoSDKSettings>()->GameServerUrl;
    Server.TrimStartAndEndInline();
    if (Server.IsEmpty())
    {
        return TEXT("Set Game Server URL in Project Settings > Plugins > Invo SDK: in production the store, send and transfer calls go through your game server.");
    }
    return UInvoLibrary::SecureBaseUrlProblem(Server);
}

bool UInvoSubsystem::IsCommerceReady() const
{
    return CommerceProblem().IsEmpty();
}

bool UInvoSubsystem::CommerceRoute(TSharedPtr<FInvoHttp>& OutHttp, TMap<FString, FString>& OutAuth, FInvoError& OutError)
{
    const FString Problem = CommerceProblem();
    if (!Problem.IsEmpty())
    {
        OutError = FInvoError::Make(Problem, Environment == EInvoEnvironment::Sandbox ? TEXT("SANDBOX_ONLY") : TEXT("NO_GAME_SERVER"));
        return false;
    }
    if (Environment == EInvoEnvironment::Sandbox || Http->HasTransportOverride())
    {
        OutHttp = Http;
        OutAuth.Add(TEXT("X-Game-Secret-Key"), Http->HasTransportOverride() ? TEXT("mock-secret") : ResolveSandboxSecret());
        return true;
    }
    if (!GameServerHttp.IsValid())
    {
        GameServerHttp = MakeShared<FInvoHttp>();
        GameServerHttp->Configure(GetDefault<UInvoSDKSettings>()->GameServerUrl.TrimStartAndEnd());
    }
    OutHttp = GameServerHttp;
    OutAuth = PlayerAuth();
    return true;
}

void UInvoSubsystem::CommerceGet(const FString& Path, FInvoResultCallback Done)
{
    TSharedPtr<FInvoHttp> Route;
    TMap<FString, FString> Auth;
    FInvoError Error;
    if (!CommerceRoute(Route, Auth, Error))
    {
        Done(Fail(Error));
        return;
    }
    Route->Get(Path, Auth, MoveTemp(Done));
}

void UInvoSubsystem::CommercePost(const FString& Path, TSharedPtr<FJsonObject> Body, bool bIdempotent, FInvoResultCallback Done)
{
    TSharedPtr<FInvoHttp> Route;
    TMap<FString, FString> Auth;
    FInvoError Error;
    if (!CommerceRoute(Route, Auth, Error))
    {
        Done(Fail(Error));
        return;
    }
    Route->Post(Path, Body, Auth, bIdempotent, MoveTemp(Done));
}

TMap<FString, FString> UInvoSubsystem::PlayerAuth() const
{
    TMap<FString, FString> Auth;
    if (!PlayerToken.IsEmpty())
    {
        Auth.Add(TEXT("Authorization"), TEXT("Bearer ") + PlayerToken);
    }
    return Auth;
}

FInvoResultCallback UInvoSubsystem::WrapNative(FInvoResultCallback Done)
{
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    return [WeakThis, Done = MoveTemp(Done)](const FInvoResult& Result)
    {
        if (!Result.bOk && WeakThis.IsValid())
        {
            WeakThis->OnRequestFailed.Broadcast(Result.Error);
        }
        if (Done)
        {
            Done(Result);
        }
    };
}

void UInvoSubsystem::SetTransportForTesting(TFunction<void(const FString&, const FString&, const TMap<FString, FString>&, const FString&, TFunction<void(const FInvoRawResponse&)>)> Transport)
{
#if UE_BUILD_SHIPPING
    UE_LOG(LogInvo, Error, TEXT("[Invo] A test transport is refused in Shipping builds: it would fake commerce results."));
#else
    Http->SetTransport(MoveTemp(Transport));
    GameServerHttp.Reset();
#endif
}

bool UInvoSubsystem::HasCredentials() const
{
    const UInvoSDKSettings* Settings = GetDefault<UInvoSDKSettings>();
    return !ResolveSandboxSecret().IsEmpty() || !Settings->PlayerTokenEndpoint.TrimStartAndEnd().IsEmpty()
        || !Settings->GameServerUrl.TrimStartAndEnd().IsEmpty();
}

void UInvoSubsystem::EnableOfflineMock()
{
#if UE_BUILD_SHIPPING
    UE_LOG(LogInvo, Error, TEXT("[Invo] The offline mock is refused in Shipping builds: it would fake commerce results."));
#else
    FInvoMock::Reset();
    SetTransportForTesting(FInvoMock::Transport());
    bOfflineMock = true;
    UE_LOG(LogInvo, Display, TEXT("[Invo] Offline mock on: every call is answered locally with demo data."));
#endif
}

// ---------------------------------------------------------------- player

void UInvoSubsystem::SetPlayerToken(const FString& Token, const FString& IdentityId)
{
    PlayerToken = UInvoLibrary::SanitizeHeaderValue(Token.TrimStartAndEnd());
    if (!PlayerToken.IsEmpty())
    {
        OnLoggedIn.Broadcast(IdentityId);
    }
}

void UInvoSubsystem::SetActivePlayer(const FString& Email, const FString& Phone, const FString& DisplayName)
{
    PlayerEmail = Email.TrimStartAndEnd();
    PlayerPhone = Phone.TrimStartAndEnd();
    PlayerName = DisplayName.TrimStartAndEnd();
}

bool UInvoSubsystem::RequireActivePlayer(FInvoResultCallback& Done, bool bNeedPhone)
{
    if (!IsPresent(PlayerEmail))
    {
        Done(Fail(FInvoError::Make(TEXT("No active player. Call SetActivePlayer after your own login."), TEXT("NO_ACTIVE_PLAYER"))));
        return false;
    }
    if (bNeedPhone && !UInvoLibrary::IsE164Phone(PlayerPhone))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("playerPhone"), PlayerPhone, TEXT("must be an E.164 phone number, e.g. \"+15555550100\""))));
        return false;
    }
    return true;
}

void UInvoSubsystem::LoginViaBackend(const FString& PayloadJson, const FInvoResultDelegate& OnDone)
{
    LoginViaBackendNative(PayloadJson, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::LoginViaBackendNative(const FString& PayloadJson, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    FString Endpoint = GetDefault<UInvoSDKSettings>()->PlayerTokenEndpoint;
    Endpoint.TrimStartAndEndInline();
    if (Endpoint.IsEmpty())
    {
        Done(Fail(FInvoError::Make(TEXT("No Player Token Endpoint configured. Set it in Project Settings > Plugins > Invo SDK to an endpoint on YOUR backend that mints player tokens."), TEXT("NO_TOKEN_ENDPOINT"))));
        return;
    }
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    if (!PayloadJson.IsEmpty())
    {
        TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(PayloadJson);
        if (!FJsonSerializer::Deserialize(Reader, Payload) || !Payload.IsValid())
        {
            Done(Fail(FInvoError::Make(TEXT("PayloadJson is not a JSON object."), TEXT("INVALID_INPUT"))));
            return;
        }
    }
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    Http->PostUrl(Endpoint, Payload, {}, [WeakThis, Endpoint, PayloadJson, Done](const FInvoResult& Result)
    {
        if (!Result.bOk || !WeakThis.IsValid())
        {
            Done(Result);
            return;
        }
        FString Token, IdentityId;
        Result.Object()->TryGetStringField(TEXT("token"), Token);
        Result.Object()->TryGetStringField(TEXT("identity_id"), IdentityId);
        if (Token.IsEmpty())
        {
            Done(Fail(FInvoError::Make(TEXT("The token endpoint responded without a `token` field."), TEXT("INVALID_RESPONSE"))));
            return;
        }
        WeakThis->TokenEndpoint = Endpoint;
        WeakThis->TokenPayloadJson = PayloadJson;
        WeakThis->SetPlayerToken(Token, IdentityId);
        Done(Result);
    });
}

void UInvoSubsystem::LoginSandbox(const FString& Email, const FString& Phone, const FString& DisplayName, const FInvoResultDelegate& OnDone)
{
    LoginSandboxNative(Email, Phone, DisplayName, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::LoginSandboxNative(const FString& Email, const FString& Phone, const FString& DisplayName, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (Environment != EInvoEnvironment::Sandbox)
    {
        Done(Fail(FInvoError::Make(TEXT("LoginSandbox is sandbox-only. In production your backend mints player tokens: use LoginViaBackend."), TEXT("SANDBOX_ONLY"))));
        return;
    }
    if (!IsPresent(Email))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("playerEmail"), Email, TEXT("is required"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("player_email"), Email.TrimStartAndEnd());
    if (!Phone.IsEmpty())
    {
        if (!UInvoLibrary::IsE164Phone(Phone))
        {
            Done(Fail(FInvoError::InvalidInput(TEXT("playerPhone"), Phone, TEXT("must be an E.164 phone number, e.g. \"+15555550100\""))));
            return;
        }
        Body->SetStringField(TEXT("player_phone"), Phone);
    }
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    CommercePost(TEXT("/api/sdk/player-token"), Body, true, [WeakThis, Email, Phone, DisplayName, Done](const FInvoResult& Result)
    {
        if (!Result.bOk || !WeakThis.IsValid())
        {
            Done(Result);
            return;
        }
        FString Token, IdentityId;
        Result.Object()->TryGetStringField(TEXT("token"), Token);
        Result.Object()->TryGetStringField(TEXT("identity_id"), IdentityId);
        if (Token.IsEmpty())
        {
            Done(Fail(FInvoError::Make(TEXT("INVO response was missing the required `token` field."), TEXT("INVALID_RESPONSE"))));
            return;
        }
        WeakThis->SetActivePlayer(Email, Phone, DisplayName);
        WeakThis->SetPlayerToken(Token, IdentityId);
        Done(Result);
    });
}

void UInvoSubsystem::RefreshToken(TFunction<void(bool)> Done)
{
    if (TokenEndpoint.IsEmpty())
    {
        Done(false);
        return;
    }
    // Single flight: concurrent expiries share one re-mint and all learn whether THAT one worked.
    RefreshWaiters.Add(MoveTemp(Done));
    if (bRefreshing)
    {
        return;
    }
    bRefreshing = true;
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    if (!TokenPayloadJson.IsEmpty())
    {
        TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(TokenPayloadJson);
        FJsonSerializer::Deserialize(Reader, Payload);
    }
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    Http->PostUrl(TokenEndpoint, Payload, {}, [WeakThis](const FInvoResult& Result)
    {
        if (!WeakThis.IsValid())
        {
            return;
        }
        FString Token;
        const bool bOk = Result.bOk && Result.Object()->TryGetStringField(TEXT("token"), Token) && !Token.IsEmpty();
        if (bOk)
        {
            WeakThis->PlayerToken = UInvoLibrary::SanitizeHeaderValue(Token);
        }
        WeakThis->bRefreshing = false;
        TArray<TFunction<void(bool)>> Waiters = MoveTemp(WeakThis->RefreshWaiters);
        WeakThis->RefreshWaiters.Reset();
        for (TFunction<void(bool)>& Waiter : Waiters)
        {
            Waiter(bOk);
        }
    });
}

static FInvoResult NoTokenFailure()
{
    return FInvoResult::Failure(FInvoError::Make(
        TEXT("No player token set. Call LoginViaBackend, SetPlayerToken with a token your backend minted, or (sandbox) LoginSandbox."),
        TEXT("NO_PLAYER_TOKEN")));
}

void UInvoSubsystem::PlayerGet(const FString& Path, FInvoResultCallback Done)
{
    if (!HasPlayerToken())
    {
        Done(NoTokenFailure());
        return;
    }
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    Http->Get(Path, PlayerAuth(), [WeakThis, Path, Done](const FInvoResult& Result)
    {
        if (Result.bOk || !UInvoLibrary::IsTokenExpired(Result.Error) || !WeakThis.IsValid())
        {
            Done(Result);
            return;
        }
        WeakThis->RefreshToken([WeakThis, Path, Done, Result](bool bRefreshed)
        {
            if (!bRefreshed || !WeakThis.IsValid())
            {
                Done(Result);
                return;
            }
            WeakThis->Http->Get(Path, WeakThis->PlayerAuth(), Done);
        });
    });
}

void UInvoSubsystem::PlayerPost(const FString& Path, TSharedPtr<FJsonObject> Body, FInvoResultCallback Done)
{
    if (!HasPlayerToken())
    {
        Done(NoTokenFailure());
        return;
    }
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    Http->Post(Path, Body, PlayerAuth(), false, [WeakThis, Path, Body, Done](const FInvoResult& Result)
    {
        if (Result.bOk || !UInvoLibrary::IsTokenExpired(Result.Error) || !WeakThis.IsValid())
        {
            Done(Result);
            return;
        }
        WeakThis->RefreshToken([WeakThis, Path, Body, Done, Result](bool bRefreshed)
        {
            if (!bRefreshed || !WeakThis.IsValid())
            {
                Done(Result);
                return;
            }
            WeakThis->Http->Post(Path, Body, WeakThis->PlayerAuth(), false, Done);
        });
    });
}

void UInvoSubsystem::GetBalance(const FInvoResultDelegate& OnDone)
{
    // GetBalanceNative already reports failures on OnRequestFailed; only the delegate is left.
    GetBalanceNative([OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetBalanceNative(FInvoResultCallback Done)
{
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    PlayerGet(TEXT("/api/sdk/balance"), [WeakThis, Done = WrapNative(MoveTemp(Done))](const FInvoResult& Result)
    {
        if (Result.bOk && WeakThis.IsValid())
        {
            WeakThis->OnBalanceUpdated.Broadcast(Result);
        }
        Done(Result);
    });
}

void UInvoSubsystem::GetDestinations(const FString& Direction, const FInvoResultDelegate& OnDone)
{
    GetDestinationsNative(Direction, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetDestinationsNative(const FString& Direction, FInvoResultCallback Done)
{
    const FString Dir = Direction == TEXT("send") ? TEXT("send") : TEXT("transfer");
    PlayerGet(FString::Printf(TEXT("/api/sdk/destinations?direction=%s"), *Dir), WrapNative(MoveTemp(Done)));
}

void UInvoSubsystem::GetPendingCollect(const FInvoResultDelegate& OnDone)
{
    GetPendingCollectNative([OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetPendingCollectNative(FInvoResultCallback Done)
{
    PlayerGet(TEXT("/api/sdk/transfers/pending"), WrapNative(MoveTemp(Done)));
}

// ---------------------------------------------------------------- phone approval

FString UInvoSubsystem::DefaultApprovalChannel()
{
#if PLATFORM_ANDROID || PLATFORM_IOS
    return TEXT("app_browser");
#else
    return TEXT("qr");
#endif
}

static FInvoError TxnFlowProblem(const FString& TransactionId, const FString& Flow)
{
    if (!IsPresent(TransactionId))
    {
        return FInvoError::InvalidInput(TEXT("transactionId"), TransactionId, TEXT("is required"));
    }
    if (!IsApprovalFlow(Flow))
    {
        return FInvoError::InvalidInput(TEXT("flow"), Flow, TEXT("must be transfer, send, send_receipt or transfer_receipt"));
    }
    return FInvoError();
}

void UInvoSubsystem::BeginPhoneApproval(const FString& TransactionId, const FString& Flow, const FString& Channel, const FInvoResultDelegate& OnDone)
{
    BeginPhoneApprovalNative(TransactionId, Flow, Channel, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::BeginPhoneApprovalNative(const FString& TransactionId, const FString& Flow, const FString& Channel, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    const FInvoError Problem = TxnFlowProblem(TransactionId, Flow);
    if (!Problem.Code.IsEmpty())
    {
        Done(Fail(Problem));
        return;
    }
    const FString Ch = Channel.IsEmpty() ? DefaultApprovalChannel() : Channel;
    if (Ch != TEXT("qr") && Ch != TEXT("app_browser"))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("channel"), Ch, TEXT("must be \"qr\" or \"app_browser\""))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("transaction_id"), TransactionId);
    Body->SetStringField(TEXT("flow"), Flow);
    Body->SetStringField(TEXT("channel"), Ch);
    PlayerPost(TEXT("/api/sdk/approvals/device/begin"), Body, [Done](const FInvoResult& Result)
    {
        if (!Result.bOk)
        {
            Done(WithBareCode(Result));
            return;
        }
        FString DeviceCode, Uri;
        Result.Object()->TryGetStringField(TEXT("device_code"), DeviceCode);
        Result.Object()->TryGetStringField(TEXT("verification_uri_complete"), Uri);
        if (DeviceCode.IsEmpty() || !Uri.StartsWith(TEXT("https://")))
        {
            Done(Fail(FInvoError::Make(TEXT("The phone approval grant was incomplete."), TEXT("INVALID_RESPONSE"))));
            return;
        }
        Done(Result);
    });
}

void UInvoSubsystem::PollPhoneApproval(const FString& DeviceCode, const FInvoResultDelegate& OnDone)
{
    PollPhoneApprovalNative(DeviceCode, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::PollPhoneApprovalNative(const FString& DeviceCode, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!IsPresent(DeviceCode))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("deviceCode"), TEXT("<redacted>"), TEXT("is required"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("device_code"), DeviceCode);
    PlayerPost(TEXT("/api/sdk/approvals/device/poll"), Body, [Done](const FInvoResult& Result)
    {
        if (Result.bOk)
        {
            TSharedRef<FJsonObject> Object = Result.Object();
            FString Status;
            if (!Object->TryGetStringField(TEXT("status"), Status) || Status.IsEmpty())
            {
                Object->SetStringField(TEXT("status"), TEXT("approved"));
            }
            Done(FInvoResult::Success(Object));
            return;
        }
        // RFC 8628 outcomes arrive as 400 {"error": "<outcome>"}; they are answers, not failures.
        FString Outcome;
        if (Result.Error.Status == 400 && Result.Error.Body.JsonObject.IsValid()
            && Result.Error.Body.JsonObject->TryGetStringField(TEXT("error"), Outcome) && IsPollOutcome(Outcome))
        {
            TSharedRef<FJsonObject> Mapped = MakeShared<FJsonObject>();
            Mapped->Values = Result.Error.Body.JsonObject->Values;
            Mapped->SetStringField(TEXT("status"), Outcome);
            Done(FInvoResult::Success(Mapped));
            return;
        }
        Done(WithBareCode(Result));
    });
}

void UInvoSubsystem::ConfirmPhoneEnrollment(const FString& DeviceCode, bool bApprove, const FInvoResultDelegate& OnDone)
{
    ConfirmPhoneEnrollmentNative(DeviceCode, bApprove, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::ConfirmPhoneEnrollmentNative(const FString& DeviceCode, bool bApprove, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!IsPresent(DeviceCode))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("deviceCode"), TEXT("<redacted>"), TEXT("is required"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("device_code"), DeviceCode);
    Body->SetStringField(TEXT("decision"), bApprove ? TEXT("approve") : TEXT("deny"));
    PlayerPost(TEXT("/api/sdk/approvals/device/confirm-enrollment"), Body, [Done](const FInvoResult& Result) { Done(WithBareCode(Result)); });
}

FString UInvoSubsystem::SettlePath(const FString& TransactionId, const FString& Flow)
{
    const FString Id = FGenericPlatformHttp::UrlEncode(TransactionId);
    if (Flow == TEXT("transfer")) { return FString::Printf(TEXT("/api/sdk/transfers/%s/approve"), *Id); }
    if (Flow == TEXT("send")) { return FString::Printf(TEXT("/api/sdk/send/%s/approve"), *Id); }
    if (Flow == TEXT("send_receipt")) { return FString::Printf(TEXT("/api/sdk/send/%s/confirm-receipt"), *Id); }
    return FString::Printf(TEXT("/api/sdk/transfers/%s/confirm-receipt"), *Id);
}

bool UInvoSubsystem::IsPastStep(const FString& Flow, const FString& CurrentStatus)
{
    const FString S = CurrentStatus.TrimStartAndEnd().ToLower();
    if (S.IsEmpty())
    {
        return false;
    }
    const bool bFinished = S == TEXT("completed") || S == TEXT("distributed");
    if (Flow == TEXT("transfer") || Flow == TEXT("send"))
    {
        return bFinished || S == TEXT("pending_claim") || S == TEXT("verified") || S == TEXT("pin_verified_awaiting_claim");
    }
    if (Flow == TEXT("send_receipt") || Flow == TEXT("transfer_receipt"))
    {
        return bFinished;
    }
    return false;
}

int32 UInvoSubsystem::NextPollInterval(int32 Current, const FString& Status, int32 Stated)
{
    static constexpr int32 DefaultInterval = 5;
    static constexpr int32 SlowDownIncrement = 5;
    if (Status.IsEmpty())
    {
        return Stated > 0 ? Stated : DefaultInterval;
    }
    if (Status == TEXT("slow_down"))
    {
        return FMath::Max(Current + SlowDownIncrement, Stated);
    }
    return Stated > 0 ? Stated : FMath::Max(1, Current);
}

void UInvoSubsystem::SettlePhoneApproval(const FString& TransactionId, const FString& Flow, const FString& DeviceCode, const FInvoResultDelegate& OnDone)
{
    SettlePhoneApprovalNative(TransactionId, Flow, DeviceCode, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::SettlePhoneApprovalNative(const FString& TransactionId, const FString& Flow, const FString& DeviceCode, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    const FInvoError Problem = TxnFlowProblem(TransactionId, Flow);
    if (!Problem.Code.IsEmpty())
    {
        Done(Fail(Problem));
        return;
    }
    if (!IsPresent(DeviceCode))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("deviceCode"), TEXT("<redacted>"), TEXT("is required"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("device_code"), DeviceCode);
    PlayerPost(SettlePath(TransactionId, Flow), Body, [Done, TransactionId, Flow](const FInvoResult& Result)
    {
        if (Result.bOk)
        {
            Done(Result);
            return;
        }
        if (Result.Error.Code == TEXT("TRANSACTION_NOT_PENDING"))
        {
            FString Current;
            if (Result.Error.Body.JsonObject.IsValid())
            {
                Result.Error.Body.JsonObject->TryGetStringField(TEXT("current_status"), Current);
            }
            TSharedRef<FJsonObject> Mapped = MakeShared<FJsonObject>();
            Mapped->SetStringField(TEXT("status"), TEXT("not_pending"));
            Mapped->SetStringField(TEXT("transaction_id"), TransactionId);
            Mapped->SetStringField(TEXT("current_status"), Current);
            Mapped->SetBoolField(TEXT("already_settled"), IsPastStep(Flow, Current));
            Done(FInvoResult::Success(Mapped));
            return;
        }
        Done(WithBareCode(Result));
    });
}

// ---------------------------------------------------------------- store

void UInvoSubsystem::GetGameItems(const FInvoResultDelegate& OnDone)
{
    GetGameItemsNative([OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetGameItemsNative(FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    // The sandbox route reads the key from the body too; in production your game server fills it in.
    Body->SetStringField(TEXT("game_secret"), Environment == EInvoEnvironment::Sandbox && !Http->HasTransportOverride() ? ResolveSandboxSecret() : FString());
    CommercePost(TEXT("/api/v1/game-items/list"), Body, true, MoveTemp(Done));
}

void UInvoSubsystem::OpenCheckout(const FString& UsdAmount, const FInvoResultDelegate& OnDone)
{
    OpenCheckoutNative(UsdAmount, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::OpenCheckoutNative(const FString& UsdAmount, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, false))
    {
        return;
    }
    if (!UInvoLibrary::IsValidMoney(UsdAmount, UInvoLibrary::MaxUsdAmount))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("usdAmount"), UsdAmount, TEXT("must be a plain decimal > 0 and <= 999.99 with at most 2 places"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("player_email"), PlayerEmail);
    SetMoneyField(Body, TEXT("usd_amount"), UsdAmount);

    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    FInvoResultCallback OnSession = [WeakThis, Done](const FInvoResult& Result)
    {
        if (!Result.bOk || !WeakThis.IsValid())
        {
            Done(Result);
            return;
        }
        WeakThis->OpenCheckoutUrl(Result, Done);
    };

    if (Environment == EInvoEnvironment::Production && !Http->HasTransportOverride())
    {
        FString Endpoint = GetDefault<UInvoSDKSettings>()->CheckoutSessionEndpoint;
        Endpoint.TrimStartAndEndInline();
        if (Endpoint.IsEmpty())
        {
            Done(Fail(FInvoError::Make(TEXT("Real-money purchases need a server endpoint: set Checkout Session Endpoint in Project Settings > Plugins > Invo SDK."), TEXT("NO_CHECKOUT_ENDPOINT"))));
            return;
        }
        Http->PostUrl(Endpoint, Body, PlayerAuth(), MoveTemp(OnSession));
        return;
    }
    CommercePost(TEXT("/api/checkout/sessions"), Body, false, MoveTemp(OnSession));
}

void UInvoSubsystem::OpenCheckoutUrl(const FInvoResult& Result, FInvoResultCallback Done)
{
    FString Url;
    Result.Object()->TryGetStringField(TEXT("checkout_url"), Url);
    // Scheme allowlist: a tampered response must never launch file:// or a custom-scheme handler.
    if (!Url.StartsWith(TEXT("https://")))
    {
        Done(Fail(FInvoError::Make(TEXT("Refusing to open a non-https checkout URL."), TEXT("UNSAFE_URL"))));
        return;
    }
    if (!Http->HasTransportOverride() && !InvoBrowser::Open(Url))
    {
        UE_LOG(LogInvo, Warning, TEXT("[Invo] Could not open the checkout page in the browser."));
    }
    OnCheckoutOpened.Broadcast(Url);
    Done(Result);
}

void UInvoSubsystem::PurchaseItem(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice, const FInvoResultDelegate& OnDone)
{
    PurchaseItemNative(ClientRequestId, ItemId, ItemName, Quantity, UnitPrice, TotalPrice, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

/** Why this purchase cannot be sent, or an error without a code when it can. */
static FInvoError PurchaseProblem(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice)
{
    const TCHAR* Labels[] = { TEXT("clientRequestId"), TEXT("itemId"), TEXT("itemName") };
    const FString* Values[] = { &ClientRequestId, &ItemId, &ItemName };
    for (int32 i = 0; i < UE_ARRAY_COUNT(Labels); ++i)
    {
        if (!IsPresent(*Values[i]))
        {
            return FInvoError::InvalidInput(Labels[i], *Values[i], TEXT("is required"));
        }
    }
    if (Quantity < 1 || Quantity > 1000)
    {
        return FInvoError::InvalidInput(TEXT("itemQuantity"), FString::FromInt(Quantity), TEXT("must be an integer 1..1000"));
    }
    if (!UInvoLibrary::IsValidMoney(UnitPrice, UInvoLibrary::MaxItemPrice))
    {
        return FInvoError::InvalidInput(TEXT("unitPrice"), UnitPrice, TEXT("must be a plain decimal > 0 with at most 2 places"));
    }
    if (!UInvoLibrary::IsValidMoney(TotalPrice, UInvoLibrary::MaxItemPrice))
    {
        return FInvoError::InvalidInput(TEXT("totalPrice"), TotalPrice, TEXT("must be a plain decimal > 0 with at most 2 places"));
    }
    // Compare in whole cents so float error cannot decide the +/-0.01 boundary.
    const int64 Expected = FMath::FloorToInt64(FCString::Atod(*UnitPrice) * Quantity * 100.0 + 0.5);
    const int64 Total = FMath::FloorToInt64(FCString::Atod(*TotalPrice) * 100.0 + 0.5);
    if (FMath::Abs(Total - Expected) > 1)
    {
        return FInvoError::InvalidInput(TEXT("totalPrice"), TotalPrice, FString::Printf(TEXT("must equal unitPrice x itemQuantity (%s x %d)"), *UnitPrice, Quantity));
    }
    return FInvoError();
}

void UInvoSubsystem::PurchaseItemNative(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, false))
    {
        return;
    }
    const FInvoError Problem = PurchaseProblem(ClientRequestId, ItemId, ItemName, Quantity, UnitPrice, TotalPrice);
    if (!Problem.Code.IsEmpty())
    {
        Done(Fail(Problem));
        return;
    }
    SendPurchase(ClientRequestId, ItemId, ItemName, Quantity, UnitPrice, TotalPrice, MoveTemp(Done));
}

void UInvoSubsystem::SendPurchase(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice, FInvoResultCallback Done)
{
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("client_request_id"), ClientRequestId);
    Body->SetStringField(TEXT("player_email"), PlayerEmail);
    Body->SetStringField(TEXT("player_name"), PlayerName.IsEmpty() ? PlayerEmail : PlayerName);
    Body->SetStringField(TEXT("item_id"), ItemId);
    Body->SetStringField(TEXT("item_name"), ItemName);
    Body->SetNumberField(TEXT("item_quantity"), Quantity);
    SetMoneyField(Body, TEXT("unit_price"), UnitPrice);
    SetMoneyField(Body, TEXT("total_price"), TotalPrice);
    if (!PlayerPhone.IsEmpty())
    {
        Body->SetStringField(TEXT("player_phone"), PlayerPhone);
    }
    // One try only. After a try that got lost, the refusal of an automatic second one would look like a clear no.
    CommercePost(TEXT("/api/item-purchases/purchase-item"), Body, false, [Done](const FInvoResult& Result)
    {
        if (Result.bOk)
        {
            FString TxnId, OrderId;
            Result.Object()->TryGetStringField(TEXT("transaction_id"), TxnId);
            Result.Object()->TryGetStringField(TEXT("order_id"), OrderId);
            if (TxnId.IsEmpty() || OrderId.IsEmpty())
            {
                Done(Fail(FInvoError::Make(TEXT("INVO response was missing transaction_id or order_id."), TEXT("INVALID_RESPONSE"))));
                return;
            }
        }
        Done(Result);
    });
}

// ---------------------------------------------------------------- open sales

/** Saves an open sale the game server sent, in place of the one on this device. False: the old one stays. */
static bool TakeOverSale(const FInvoOpenSale& Here, const TSharedPtr<FJsonObject>& Sent)
{
    FInvoOpenSale Other = Here;
    FString ItemId;
    double Quantity = 0;
    if (!Sent.IsValid() || !Sent->TryGetStringField(TEXT("item_id"), ItemId) || !ItemId.Equals(Here.Item, ESearchCase::CaseSensitive)
        || !Sent->TryGetStringField(TEXT("client_request_id"), Other.Id) || !IsPresent(Other.Id) || Other.Id.Equals(Here.Id, ESearchCase::CaseSensitive)
        || !Sent->TryGetStringField(TEXT("unit_price"), Other.UnitPrice)
        || !Sent->TryGetNumberField(TEXT("item_quantity"), Quantity) || Quantity < 1)
    {
        return false;
    }
    Other.Quantity = static_cast<int32>(Quantity);
    Other.bUnsure = true; // this device does not know how its tries ended
    return Other.Save();
}

bool UInvoSubsystem::GoesStraightToInvo() const
{
    return Environment == EInvoEnvironment::Sandbox || Http->HasTransportOverride();
}

FInvoOpenSale UInvoSubsystem::NewSale(const FString& ItemId, int32 Quantity, const FString& UnitPrice) const
{
    FInvoOpenSale Sale;
    Sale.Id = UInvoLibrary::NewClientRequestId();
    Sale.App = GameId;
    Sale.Environment = bOfflineMock ? TEXT("mock") : Environment == EInvoEnvironment::Production ? TEXT("live") : TEXT("test");
    Sale.Player = FInvoOpenSale::Hash(PlayerEmail.TrimStartAndEnd().ToLower());
    Sale.Item = ItemId;
    Sale.Quantity = Quantity;
    Sale.UnitPrice = UnitPrice;
    return Sale;
}

bool UInvoSubsystem::GetOpenSale(const FString& ItemId, int32& Quantity, FString& UnitPrice) const
{
    FInvoOpenSale Sale = NewSale(ItemId, 1, FString());
    if (Sale.Load() != FInvoOpenSale::EFound::Open)
    {
        return false;
    }
    Quantity = Sale.Quantity;
    UnitPrice = Sale.UnitPrice;
    return true;
}

void UInvoSubsystem::TellSold(const FInvoOpenSale& Sale, const FInvoResult& Result, const FInvoSaleCallback& Done)
{
    LastSold.Add(Sale.Item, MakeShared<FInvoOpenSale>(Sale));
    KeptSold.Remove(Sale.Id);
    Done(EInvoSaleResult::Sold, Result);
    if (KeptSold.Remove(Sale.Id) == 0)
    {
        Sale.Remove(); // nobody said that the player did not see it
    }
}

void UInvoSubsystem::SaleWasNotSeen(const FString& ItemId)
{
    const TSharedPtr<FInvoOpenSale> Sale = LastSold.FindRef(ItemId);
    if (Sale.IsValid() && Sale->Item.Equals(ItemId, ESearchCase::CaseSensitive))
    {
        KeptSold.Add(Sale->Id);
        Sale->KeepAsSold();
    }
}

void UInvoSubsystem::SaleWasSeen(const FString& ItemId)
{
    const TSharedPtr<FInvoOpenSale> Sale = LastSold.FindRef(ItemId);
    if (Sale.IsValid() && Sale->Item.Equals(ItemId, ESearchCase::CaseSensitive))
    {
        KeptSold.Remove(Sale->Id);
        Sale->Remove();
    }
}

void UInvoSubsystem::BuyItem(const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FInvoSaleDelegate& OnDone)
{
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    // An empty pin is not a screen that is gone. Each such call is a purchase of its own.
    const bool bHadScreen = OnDone.IsBound();
    BuyItemNative(ItemId, ItemName, Quantity, UnitPrice, [WeakThis, ItemId, OnDone, bHadScreen](EInvoSaleResult Sale, const FInvoResult& Result)
    {
        if (!OnDone.ExecuteIfBound(Sale, Result) && bHadScreen && Sale == EInvoSaleResult::Sold && WeakThis.IsValid())
        {
            WeakThis->SaleWasNotSeen(ItemId); // the screen that asked is gone
        }
    });
}

void UInvoSubsystem::BuyItemNative(const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, FInvoSaleCallback Done)
{
    BuySaleNative(NewSale(ItemId, Quantity, UnitPrice), ItemName, MoveTemp(Done));
}

void UInvoSubsystem::BuySaleNative(const FInvoOpenSale& Shown, const FString& ItemName, FInvoSaleCallback Done)
{
    auto Refuse = [this, &Done](const FInvoError& Error)
    {
        OnRequestFailed.Broadcast(Error);
        Done(EInvoSaleResult::Refused, Fail(Error));
    };
    if (!IsPresent(PlayerEmail))
    {
        Refuse(FInvoError::Make(TEXT("No active player. Call SetActivePlayer after your own login."), TEXT("NO_ACTIVE_PLAYER")));
        return;
    }
    FInvoOpenSale Sale = Shown;
    const FInvoOpenSale::EFound Found = Sale.Load();
    if (Found == FInvoOpenSale::EFound::Sold)
    {
        // The last purchase of this item is sold, and the player did not see it. This tap is probably for that one.
        // Said once: the mark goes first, and SaleWasNotSeen can't bring it back, so no item stays closed.
        Sale.Remove();
        LastSold.Remove(Sale.Item);
        Done(EInvoSaleResult::Sold, FInvoResult::Success(nullptr));
        return;
    }
    if (Found == FInvoOpenSale::EFound::Unreadable)
    {
        // Not the same as "no open sale": a new ID could charge the player again.
        RepairSale(Sale, MoveTemp(Done));
        return;
    }
    if (Sale.Quantity != Shown.Quantity || !UInvoLibrary::FormatMoney(FCString::Atod(*Sale.UnitPrice)).Equals(UInvoLibrary::FormatMoney(FCString::Atod(*Shown.UnitPrice))))
    {
        // An open sale has its own quantity and price. The player has to see them before the tap counts.
        Done(EInvoSaleResult::ShowAgain, Fail(FInvoError::Make(TEXT("An earlier purchase of this item is still open. Show its quantity and price."), TEXT("SALE_SHOWN_DIFFERENTLY"))));
        return;
    }
    if (SalesOnTheWay.Contains(Sale.Id))
    {
        Done(EInvoSaleResult::Checking, Fail(FInvoError::Make(TEXT("This purchase is already on its way."), TEXT("SALE_ON_THE_WAY"))));
        return;
    }
    // Everything that can be refused here is refused before the sale is saved.
    const FInvoError Problem = PurchaseProblem(Sale.Id, Sale.Item, ItemName, Sale.Quantity, Sale.UnitPrice, Sale.TotalPrice());
    if (!Problem.Code.IsEmpty())
    {
        Refuse(Problem);
        return;
    }
    const FString NotReady = CommerceProblem();
    if (!NotReady.IsEmpty())
    {
        Refuse(FInvoError::Make(NotReady, Environment == EInvoEnvironment::Sandbox ? TEXT("SANDBOX_ONLY") : TEXT("NO_GAME_SERVER")));
        return;
    }

    // Saved BEFORE the call, already marked: if the game stops now, the answer is lost.
    const bool bWasUnsure = Sale.bUnsure;
    Sale.bUnsure = true;
    Sale.LastSent = FDateTime::UtcNow().ToUnixTimestamp();
    ++Sale.Tries;
    Sale.KeyTag = GoesStraightToInvo() ? FInvoOpenSale::Hash(ResolveSandboxSecret()).Left(8) : FString();
    if (!Sale.Save())
    {
        Done(EInvoSaleResult::NotSaved, Fail(FInvoError::Make(TEXT("This purchase could not be saved on this device, so it was not sent."), TEXT("SALE_NOT_SAVED"))));
        return;
    }
    SalesOnTheWay.Add(Sale.Id);
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    SendPurchase(Sale.Id, Sale.Item, ItemName, Sale.Quantity, Sale.UnitPrice, Sale.TotalPrice(), [WeakThis, Sale, bWasUnsure, Done](const FInvoResult& Result)
    {
        if (!WeakThis.IsValid())
        {
            return; // the game is closing: the saved sale is still marked
        }
        WeakThis->SalesOnTheWay.Remove(Sale.Id);
        WeakThis->FinishSale(Sale, InvoReadPurchaseAnswer(Result, bWasUnsure), Result, Done);
    });
}

void UInvoSubsystem::FinishSale(const FInvoOpenSale& Sale, EInvoAnswer Answer, const FInvoResult& Result, const FInvoSaleCallback& Done)
{
    FInvoOpenSale Now = Sale;
    switch (Answer)
    {
    case EInvoAnswer::Sold:
        Sale.KeepAsSold(); // before anybody is told: the game can stop at any moment
        TellSold(Sale, Result, Done);
        return;
    case EInvoAnswer::Over:
        Sale.Remove();
        Done(EInvoSaleResult::Over, Result);
        return;
    case EInvoAnswer::NotEnoughCoins:
    case EInvoAnswer::ClearNo:
        Sale.Remove();
        OnRequestFailed.Broadcast(Result.Error);
        Done(Answer == EInvoAnswer::NotEnoughCoins ? EInvoSaleResult::NotEnoughCoins : EInvoSaleResult::Refused, Result);
        return;
    case EInvoAnswer::NotNow:
        if (Now.IsStillSaved())
        {
            Now.bUnsure = false; // the only try, and it was refused
            Now.Save();
        }
        OnRequestFailed.Broadcast(Result.Error);
        Done(EInvoSaleResult::Refused, Result);
        return;
    case EInvoAnswer::SaleOpen:
    {
        // Another open sale of this item, such as from the player's other device. Go on with that one.
        const TSharedPtr<FJsonObject>* Other = nullptr;
        const bool bTaken = Sale.IsStillSaved() && Result.Error.Body.JsonObject.IsValid() && Result.Error.Body.JsonObject->TryGetObjectField(TEXT("sale"), Other)
            && TakeOverSale(Sale, *Other);
        Done(bTaken ? EInvoSaleResult::ShowAgain : EInvoSaleResult::Checking, Result);
        return;
    }
    case EInvoAnswer::AskServer:
        AskAboutSale(Sale, Done);
        return;
    default:
        Done(EInvoSaleResult::Checking, Result);
        return;
    }
}

void UInvoSubsystem::CheckOpenSale(const FString& ItemId, const FInvoSaleDelegate& OnDone)
{
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    CheckOpenSaleNative(ItemId, [WeakThis, ItemId, OnDone](EInvoSaleResult Sale, const FInvoResult& Result)
    {
        if (!OnDone.ExecuteIfBound(Sale, Result) && Sale == EInvoSaleResult::Sold && WeakThis.IsValid())
        {
            WeakThis->SaleWasNotSeen(ItemId);
        }
    });
}

void UInvoSubsystem::CheckOpenSaleNative(const FString& ItemId, FInvoSaleCallback Done)
{
    FInvoOpenSale Sale = NewSale(ItemId, 1, FString());
    const FInvoOpenSale::EFound Found = Sale.Load();
    if (Found == FInvoOpenSale::EFound::Unreadable)
    {
        RepairSale(Sale, MoveTemp(Done));
    }
    else if (Found == FInvoOpenSale::EFound::Sold || (Found == FInvoOpenSale::EFound::Open && Sale.bUnsure))
    {
        AskAboutSale(Sale, MoveTemp(Done));
    }
    else
    {
        Done(EInvoSaleResult::NoOpenSale, FInvoResult::Success(nullptr));
    }
}

void UInvoSubsystem::AskAboutSale(const FInvoOpenSale& Sale, FInvoSaleCallback Done)
{
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    const bool bStraight = GoesStraightToInvo();
    const FString KeyTag = bStraight ? FInvoOpenSale::Hash(ResolveSandboxSecret()).Left(8) : FString();
    const FString Path = TEXT("/api/item-purchases/order-details?client_request_id=") + FGenericPlatformHttp::UrlEncode(Sale.Id);
    CommerceGet(Path, [WeakThis, Sale, bStraight, KeyTag, Done](const FInvoResult& Result)
    {
        // The player may have tapped Buy since. Then this answer is old: "not sold" was true before that try,
        // and removing the sale now could charge the player again.
        if (!WeakThis.IsValid() || WeakThis->SalesOnTheWay.Contains(Sale.Id) || !Sale.IsStillSaved())
        {
            Done(EInvoSaleResult::Checking, Result);
            return;
        }
        EInvoAnswer Answer = EInvoAnswer::Unclear;
        bool bNeverSold = false;
        if (bStraight)
        {
            const TSharedPtr<FJsonObject>* Order = nullptr;
            FString Status;
            if (Result.bOk && Result.Object()->TryGetObjectField(TEXT("order"), Order) && (*Order)->TryGetStringField(TEXT("status"), Status))
            {
                Answer = InvoReadOrderStatus(Status);
            }
            // INVO sends no code with this 404, so the text has to be exact. The key has to be the one the sale
            // was sent with, and sooner than 15 minutes after the last try it may still be on its way.
            bNeverSold = !Result.bOk && Result.Error.Status == 404 && Result.Error.Code.IsEmpty()
                && UInvoLibrary::GetErrorBodyString(Result.Error, TEXT("message")).Equals(TEXT("Order not found"), ESearchCase::CaseSensitive)
                && Sale.KeyTag == KeyTag && FDateTime::UtcNow().ToUnixTimestamp() - Sale.LastSent >= 15 * 60;
        }
        else if (Result.bOk)
        {
            // The game server decides, by its own clock and record. Anything else keeps the sale, also a
            // 404: a server that does not know the question answers that too.
            FString State;
            Result.Object()->TryGetStringField(TEXT("state"), State);
            Answer = State == TEXT("sold") ? EInvoAnswer::Sold : State == TEXT("over") ? EInvoAnswer::Over : EInvoAnswer::Unclear;
            bNeverSold = State == TEXT("not_sold");
        }
        else if (Result.Error.Code == TEXT("SALE_OPEN"))
        {
            Answer = EInvoAnswer::SaleOpen; // the server refused this ID before, and that answer got lost
        }
        if (Sale.bSold && Answer != EInvoAnswer::Over)
        {
            // Known to be sold, and the player has not seen it. Only a refund changes that.
            WeakThis->TellSold(Sale, FInvoResult::Success(nullptr), Done);
            return;
        }
        if (bNeverSold)
        {
            Sale.Remove();
            Done(EInvoSaleResult::NeverSold, Result);
            return;
        }
        WeakThis->FinishSale(Sale, Answer, Result, Done);
    });
}

void UInvoSubsystem::RepairSale(const FInvoOpenSale& Sale, FInvoSaleCallback Done)
{
    const FInvoResult Unreadable = Fail(FInvoError::Make(TEXT("The open purchase of this item cannot be read on this device yet, so nothing was sent."), TEXT("SALE_UNREADABLE")));
    if (GoesStraightToInvo())
    {
        // Sandbox: nobody else knows the sale, and no real money is at stake.
        Done(Sale.MoveAside() ? EInvoSaleResult::ShowAgain : EInvoSaleResult::NotSaved, Unreadable);
        return;
    }
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    CommerceGet(TEXT("/api/open-sales"), [WeakThis, Sale, Unreadable, Done](const FInvoResult& Result)
    {
        const TArray<TSharedPtr<FJsonValue>>* Sales = nullptr;
        FInvoOpenSale Now = Sale;
        // Without the server's list the file stays, and this item stays closed.
        if (!WeakThis.IsValid() || !Result.bOk || !Result.Object()->TryGetArrayField(TEXT("sales"), Sales))
        {
            Done(EInvoSaleResult::NotSaved, Unreadable);
            return;
        }
        if (Now.Load() != FInvoOpenSale::EFound::Unreadable)
        {
            Done(EInvoSaleResult::ShowAgain, Unreadable);
            return;
        }
        TSharedPtr<FJsonObject> Mine;
        for (const TSharedPtr<FJsonValue>& Entry : *Sales)
        {
            const TSharedPtr<FJsonObject> One = Entry.IsValid() ? Entry->AsObject() : nullptr;
            FString ItemId;
            if (One.IsValid() && One->TryGetStringField(TEXT("item_id"), ItemId) && ItemId.Equals(Now.Item, ESearchCase::CaseSensitive))
            {
                Mine = One;
            }
        }
        const bool bRepaired = Mine.IsValid() ? TakeOverSale(Now, Mine) : Now.MoveAside();
        Done(bRepaired ? EInvoSaleResult::ShowAgain : EInvoSaleResult::NotSaved, Unreadable);
    });
}

// ---------------------------------------------------------------- send / transfer / collect

static FInvoError MoveProblem(const FString& ClientRequestId, const FString& Phone, const FString& GameIdValue, const FString& Amount)
{
    if (!IsPresent(ClientRequestId))
    {
        return FInvoError::InvalidInput(TEXT("clientRequestId"), ClientRequestId, TEXT("is required"));
    }
    if (!UInvoLibrary::IsE164Phone(Phone))
    {
        return FInvoError::InvalidInput(TEXT("phone"), Phone, TEXT("must be an E.164 phone number, e.g. \"+15555550100\""));
    }
    if (!UInvoHostedApprovalLibrary::IsValidGameId(GameIdValue))
    {
        return FInvoError::InvalidInput(TEXT("gameId"), GameIdValue, TEXT("must be the numeric game id"));
    }
    if (!UInvoLibrary::IsValidMoney(Amount, UInvoLibrary::MaxItemPrice))
    {
        return FInvoError::InvalidInput(TEXT("amount"), Amount, TEXT("must be a plain decimal > 0 with at most 2 places"));
    }
    return FInvoError();
}

void UInvoSubsystem::InitiateSend(const FString& ClientRequestId, const FString& ReceiverPhone, const FString& ReceivingGameId, const FString& Amount, const FInvoResultDelegate& OnDone)
{
    InitiateSendNative(ClientRequestId, ReceiverPhone, ReceivingGameId, Amount, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::InitiateSendNative(const FString& ClientRequestId, const FString& ReceiverPhone, const FString& ReceivingGameId, const FString& Amount, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, true))
    {
        return;
    }
    const FInvoError Problem = MoveProblem(ClientRequestId, ReceiverPhone, ReceivingGameId, Amount);
    if (!Problem.Code.IsEmpty())
    {
        Done(Fail(Problem));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("client_request_id"), ClientRequestId);
    Body->SetStringField(TEXT("sender_player_name"), PlayerName.IsEmpty() ? PlayerEmail : PlayerName);
    Body->SetStringField(TEXT("sender_player_email"), PlayerEmail);
    Body->SetStringField(TEXT("sender_player_phone"), PlayerPhone);
    Body->SetStringField(TEXT("receiver_player_phone"), ReceiverPhone);
    SetGameIdField(Body, TEXT("receiving_game_id"), ReceivingGameId);
    SetMoneyField(Body, TEXT("amount"), Amount);
    // Once: a repeat of a try that got through answers 409 without the transaction_id the approval needs.
    CommercePost(TEXT("/api/currency-sends/initiate-send"), Body, false, MoveTemp(Done));
}

void UInvoSubsystem::InitiateTransfer(const FString& ClientRequestId, const FString& TargetGameId, const FString& Amount, const FInvoResultDelegate& OnDone)
{
    InitiateTransferNative(ClientRequestId, TargetGameId, Amount, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::InitiateTransferNative(const FString& ClientRequestId, const FString& TargetGameId, const FString& Amount, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, true))
    {
        return;
    }
    const FInvoError Problem = MoveProblem(ClientRequestId, PlayerPhone, TargetGameId, Amount);
    if (!Problem.Code.IsEmpty())
    {
        Done(Fail(Problem));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("client_request_id"), ClientRequestId);
    Body->SetStringField(TEXT("source_player_name"), PlayerName.IsEmpty() ? PlayerEmail : PlayerName);
    Body->SetStringField(TEXT("source_player_email"), PlayerEmail);
    Body->SetStringField(TEXT("source_player_phone"), PlayerPhone);
    Body->SetStringField(TEXT("target_player_phone"), PlayerPhone);
    SetGameIdField(Body, TEXT("target_game_id"), TargetGameId);
    SetMoneyField(Body, TEXT("amount"), Amount);
    // Once, for the same reason as a send.
    CommercePost(TEXT("/api/transfers/initiate-transfer"), Body, false, MoveTemp(Done));
}

void UInvoSubsystem::ClaimCurrency(const FString& ClaimCode, const FInvoResultDelegate& OnDone)
{
    ClaimCurrencyNative(ClaimCode, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::ClaimCurrencyNative(const FString& ClaimCode, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, true))
    {
        return;
    }
    if (!IsPresent(ClaimCode))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("claimCode"), ClaimCode, TEXT("is required"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("claim_code"), ClaimCode.TrimStartAndEnd());
    Body->SetStringField(TEXT("receiver_player_name"), PlayerName.IsEmpty() ? PlayerEmail : PlayerName);
    Body->SetStringField(TEXT("receiver_player_email"), PlayerEmail);
    Body->SetStringField(TEXT("receiver_player_phone"), PlayerPhone);
    CommercePost(TEXT("/api/currency-sends/claim-currency"), Body, false, MoveTemp(Done));
}

void UInvoSubsystem::ClaimTransfer(const FString& ClaimCode, const FString& TargetCurrencyId, const FInvoResultDelegate& OnDone)
{
    ClaimTransferNative(ClaimCode, TargetCurrencyId, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::ClaimTransferNative(const FString& ClaimCode, const FString& TargetCurrencyId, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, true))
    {
        return;
    }
    if (!IsPresent(ClaimCode) || !IsPresent(TargetCurrencyId))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("claimCode/targetCurrencyId"), ClaimCode, TEXT("are required"))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("claim_code"), ClaimCode.TrimStartAndEnd());
    Body->SetStringField(TEXT("target_player_name"), PlayerName.IsEmpty() ? PlayerEmail : PlayerName);
    Body->SetStringField(TEXT("target_player_email"), PlayerEmail);
    Body->SetStringField(TEXT("target_player_phone"), PlayerPhone);
    Body->SetStringField(TEXT("target_currency_id"), TargetCurrencyId);
    CommercePost(TEXT("/api/transfers/claim-transfer"), Body, false, MoveTemp(Done));
}

void UInvoSubsystem::GetSendStatus(const FString& TransactionId, const FInvoResultDelegate& OnDone)
{
    GetSendStatusNative(TransactionId, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetSendStatusNative(const FString& TransactionId, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!IsPresent(TransactionId))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("transactionId"), TransactionId, TEXT("is required"))));
        return;
    }
    CommerceGet(FString::Printf(TEXT("/api/currency-sends/%s/status"), *FGenericPlatformHttp::UrlEncode(TransactionId)), MoveTemp(Done));
}

void UInvoSubsystem::GetTransferStatus(const FString& TransactionId, const FInvoResultDelegate& OnDone)
{
    GetTransferStatusNative(TransactionId, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetTransferStatusNative(const FString& TransactionId, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!IsPresent(TransactionId))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("transactionId"), TransactionId, TEXT("is required"))));
        return;
    }
    CommerceGet(FString::Printf(TEXT("/api/transfers/%s/status"), *FGenericPlatformHttp::UrlEncode(TransactionId)), MoveTemp(Done));
}

// ---------------------------------------------------------------- phone

void UInvoSubsystem::ChangePlayerPhone(const FString& NewPhone, const FInvoResultDelegate& OnDone)
{
    ChangePlayerPhoneNative(NewPhone, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::ChangePlayerPhoneNative(const FString& NewPhone, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, false))
    {
        return;
    }
    if (!UInvoLibrary::IsE164Phone(NewPhone))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("newPhone"), NewPhone, TEXT("must be an E.164 phone number, e.g. \"+15555550100\""))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("player_email"), PlayerEmail);
    Body->SetStringField(TEXT("new_phone"), NewPhone);
    TWeakObjectPtr<UInvoSubsystem> WeakThis(this);
    CommercePost(TEXT("/api/sdk/players/phone"), Body, false, [WeakThis, NewPhone, Done](const FInvoResult& Result)
    {
        if (Result.bOk && WeakThis.IsValid())
        {
            WeakThis->PlayerPhone = NewPhone;
        }
        Done(WithBareCode(Result));
    });
}

void UInvoSubsystem::CreatePhoneChangeRequest(const FString& NewPhone, const FInvoResultDelegate& OnDone)
{
    CreatePhoneChangeRequestNative(NewPhone, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::CreatePhoneChangeRequestNative(const FString& NewPhone, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!RequireActivePlayer(Done, false))
    {
        return;
    }
    if (!UInvoLibrary::IsE164Phone(NewPhone))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("newPhone"), NewPhone, TEXT("must be an E.164 phone number, e.g. \"+15555550100\""))));
        return;
    }
    TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
    Body->SetStringField(TEXT("player_email"), PlayerEmail);
    Body->SetStringField(TEXT("new_phone"), NewPhone);
    CommercePost(TEXT("/api/sdk/players/phone/change-requests"), Body, false, [Done](const FInvoResult& Result)
    {
        if (Result.bOk)
        {
            FString Id;
            if (!Result.Object()->TryGetStringField(TEXT("change_request_id"), Id) || Id.IsEmpty())
            {
                Done(Fail(FInvoError::Make(TEXT("INVO response was missing the required `change_request_id` field."), TEXT("INVALID_RESPONSE"))));
                return;
            }
        }
        Done(WithBareCode(Result));
    });
}

void UInvoSubsystem::GetPhoneChangeRequest(const FString& ChangeRequestId, const FInvoResultDelegate& OnDone)
{
    GetPhoneChangeRequestNative(ChangeRequestId, [OnDone](const FInvoResult& Result) { OnDone.ExecuteIfBound(Result); });
}

void UInvoSubsystem::GetPhoneChangeRequestNative(const FString& ChangeRequestId, FInvoResultCallback InDone)
{
    FInvoResultCallback Done = WrapNative(MoveTemp(InDone));
    if (!IsPresent(ChangeRequestId))
    {
        Done(Fail(FInvoError::InvalidInput(TEXT("changeRequestId"), ChangeRequestId, TEXT("is required"))));
        return;
    }
    CommerceGet(FString::Printf(TEXT("/api/sdk/players/phone/change-requests/%s"), *FGenericPlatformHttp::UrlEncode(ChangeRequestId)), MoveTemp(Done));
}
