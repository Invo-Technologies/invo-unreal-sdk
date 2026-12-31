#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "InvoTypes.h"
#include "InvoSubsystem.generated.h"

class FInvoHttp;
class FJsonObject;
struct FInvoRawResponse;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoLoggedIn, const FString&, IdentityId);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoBalanceUpdated, const FInvoResult&, Balance);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoCheckoutOpened, const FString&, Url);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FInvoRequestFailed, const FInvoError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FInvoActivePlayerChanged);

/**
 * The INVO Network API for Unreal: Get it with GetGameInstance()->GetSubsystem<UInvoSubsystem>()
 * or the "Invo Subsystem" Blueprint node. Configured from Project Settings > Plugins > Invo SDK.
 *
 * Two kinds of call, routed the same way as INVO's Unity and Godot SDKs:
 *  - Player calls (balance, destinations, pending collect, phone approval) use a short-lived
 *    player token. Your backend mints it; call LoginViaBackend or SetPlayerToken. Safe to ship.
 *  - Commerce calls (store items, checkout, item purchase, send, transfer, claim, phone change)
 *    need the Platform API key. In the sandbox (Development builds only) the SDK sends them
 *    straight to INVO with your ivsdk_test_ key from Project Settings > Invo SDK (Local) or
 *    INVO_SANDBOX_SECRET. In production they go to YOUR game server (Game Server URL) with the
 *    player's token, and your server attaches the ivsdk_live_ key. A production key never ships
 *    in a build, and Shipping builds refuse direct mode.
 *
 * Every call answers once on its delegate with an FInvoResult. Money calls are never retried
 * automatically; a failure there is ambiguous about the money, so read the status before telling
 * the player it failed.
 */
UCLASS()
class INVOSDK_API UInvoSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    // ---------------- events ----------------

    /** A player token is set and player calls are ready. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoLoggedIn OnLoggedIn;

    /** Re-broadcast after GetBalance succeeds. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoBalanceUpdated OnBalanceUpdated;

    /** A hosted checkout page was opened in the system browser. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoCheckoutOpened OnCheckoutOpened;

    /** Any call failed. Hook global error UI or logging here. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoRequestFailed OnRequestFailed;

    /** Another player than before, see SetActivePlayer. Take everything about the earlier one off your
     *  own screens, also a first tap when your shop asks for two. */
    UPROPERTY(BlueprintAssignable, Category = "InvoSDK")
    FInvoActivePlayerChanged OnActivePlayerChanged;

    /** The same, and OnLoggedIn, for C++ widgets, which can't bind the Blueprint events. */
    FSimpleMulticastDelegate OnActivePlayerChangedNative;
    FSimpleMulticastDelegate OnLoggedInNative;

    // ---------------- configuration ----------------

    /** Re-configure at runtime (the settings are applied on start). An invalid BaseUrlOverride
     *  leaves the previous configuration intact and returns false. The player token survives. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Config")
    bool Setup(EInvoEnvironment InEnvironment, const FString& BaseUrlOverride = TEXT(""));

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    EInvoEnvironment GetEnvironment() const { return Environment; }

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    FString GetGameId() const { return GameId; }

    /** "https://sandbox.invo.network/sandbox" or "https://invo.network". */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    static FString DefaultBaseUrl(EInvoEnvironment InEnvironment);

    /** True when commerce calls can go out now: a sandbox key in a Development build, or a Game Server URL in production. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    bool IsCommerceReady() const;

    /** Why commerce calls cannot go out, or empty when they can. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    FString CommerceProblem() const;

    /** True when a sandbox key, a Player Token Endpoint or a Game Server URL is configured. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    bool HasCredentials() const;

    /** Development builds only: answer every call from the built-in offline mock (canned sandbox
     *  responses, no network, no credentials) so UI work and demos run anywhere. Refused in Shipping. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Config")
    void EnableOfflineMock();

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Config")
    bool IsOfflineMock() const { return bOfflineMock; }

    // ---------------- player ----------------

    /** Hand the SDK a player token your backend minted. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player")
    void SetPlayerToken(const FString& Token, const FString& IdentityId = TEXT(""));

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Player")
    bool HasPlayerToken() const { return !PlayerToken.IsEmpty(); }

    /** A token is set, and it is the active player's as far as the SDK knows. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Player")
    bool IsPlayerReady() const { return HasPlayerToken() && !bTokenIsOld; }

    /** Who the wallet acts for. Your game knows the signed-in player; set them once after login.
     *  With another email than before, calls of the earlier player that still wait are not repeated and
     *  can fail with SDK_PLAYER_CHANGED, and OnActivePlayerChanged fires. Set the new player's token
     *  right before or right after this call: until then GetBalance, GetDestinations and
     *  GetPendingCollect fail, so that nothing of the earlier player is shown to the next one. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player")
    void SetActivePlayer(const FString& Email, const FString& Phone, const FString& DisplayName);

    UFUNCTION(BlueprintPure, Category = "InvoSDK|Player")
    void GetActivePlayer(FString& Email, FString& Phone, FString& DisplayName) const { Email = PlayerEmail; Phone = PlayerPhone; DisplayName = PlayerName; }

    /** POSTs PayloadJson (whatever your backend needs) to the Player Token Endpoint, which answers
     *  {"token", "identity_id"?}. On success the SDK is logged in and re-mints through the same
     *  endpoint once when a token expires. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void LoginViaBackend(const FString& PayloadJson, const FInvoResultDelegate& OnDone);

    /** Sandbox only: mint a player token for an existing sandbox player and log in as them. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void LoginSandbox(const FString& Email, const FString& Phone, const FString& DisplayName, const FInvoResultDelegate& OnDone);

    /** The player's balances for this game. An empty `balances` array is a new player (0.00), not an error.
     *  When another player signs in meanwhile, it asks again, for that player. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void GetBalance(const FInvoResultDelegate& OnDone);

    /** Games this player can send or transfer to. Direction is "send" or "transfer". */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void GetDestinations(const FString& Direction, const FInvoResultDelegate& OnDone);

    /** Currency waiting for the player (`pending` rows; `kind` is identity_gate or receiving_confirm). */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Player", meta = (AutoCreateRefTerm = "OnDone"))
    void GetPendingCollect(const FInvoResultDelegate& OnDone);

    // ---------------- phone approval (device grant) ----------------

    /** Starts phone approval for a send or transfer. Flow: transfer | send | send_receipt | transfer_receipt.
     *  Channel: "qr" (show VerificationUriComplete as a QR code) or "app_browser" (phones). Never retried. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void BeginPhoneApproval(const FString& TransactionId, const FString& Flow, const FString& Channel, const FInvoResultDelegate& OnDone);

    /** One poll. Data.status is approved | authorization_pending | slow_down | access_denied | expired_token. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void PollPhoneApproval(const FString& DeviceCode, const FInvoResultDelegate& OnDone);

    /** Answers "Set up INVO on this phone? Code ####" for a first-time phone. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void ConfirmPhoneEnrollment(const FString& DeviceCode, bool bApprove, const FInvoResultDelegate& OnDone);

    /** THE MONEY STEP, after a poll answered approved. Single use, never retried. On an error read
     *  the transaction status before telling the player anything. TRANSACTION_NOT_PENDING comes back
     *  as success with status "not_pending" and already_settled. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Approval", meta = (AutoCreateRefTerm = "OnDone"))
    void SettlePhoneApproval(const FString& TransactionId, const FString& Flow, const FString& DeviceCode, const FInvoResultDelegate& OnDone);

    /** The settle endpoint for a flow (no secrets in it). */
    static FString SettlePath(const FString& TransactionId, const FString& Flow);

    /** Whether current_status proves this flow's step already happened. Fails closed. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Approval")
    static bool IsPastStep(const FString& Flow, const FString& CurrentStatus);

    /** RFC 8628 wait before the next poll. Status is the last poll's ("" right after begin). */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Approval")
    static int32 NextPollInterval(int32 Current, const FString& Status, int32 Stated);

    /** "app_browser" on phones, "qr" everywhere else. */
    UFUNCTION(BlueprintPure, Category = "InvoSDK|Approval")
    static FString DefaultApprovalChannel();

    // ---------------- store ----------------

    /** The game's item catalog from the INVO console. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void GetGameItems(const FInvoResultDelegate& OnDone);

    /** Creates a hosted checkout for UsdAmount ("4.99") and opens it in the system browser. In
     *  production the session comes from your Checkout Session Endpoint. Only https URLs are opened.
     *  When another player signs in meanwhile, no page is opened: SDK_PLAYER_CHANGED. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void OpenCheckout(const FString& UsdAmount, const FInvoResultDelegate& OnDone);

    /** Spends the active player's balance on an item. Prices are decimal strings; TotalPrice must
     *  equal UnitPrice x Quantity. ClientRequestId comes from NewClientRequestId and is the
     *  idempotency key: reuse it when retrying the same purchase. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Store", meta = (AutoCreateRefTerm = "OnDone"))
    void PurchaseItem(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity,
                      const FString& UnitPrice, const FString& TotalPrice, const FInvoResultDelegate& OnDone);

    // ---------------- send / transfer / collect ----------------

    /** Sends currency to another player's phone (this game or another). Approve it next with BeginPhoneApproval(flow "send"). */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void InitiateSend(const FString& ClientRequestId, const FString& ReceiverPhone, const FString& ReceivingGameId,
                      const FString& Amount, const FInvoResultDelegate& OnDone);

    /** Moves the active player's own balance to another INVO game. Approve it next with flow "transfer". */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void InitiateTransfer(const FString& ClientRequestId, const FString& TargetGameId, const FString& Amount,
                          const FInvoResultDelegate& OnDone);

    /** Claims a send with its claim code (for a receiver without phone approval). */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void ClaimCurrency(const FString& ClaimCode, const FInvoResultDelegate& OnDone);

    /** Claims a transfer with its claim code into TargetCurrencyId. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void ClaimTransfer(const FString& ClaimCode, const FString& TargetCurrencyId, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void GetSendStatus(const FString& TransactionId, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Move", meta = (AutoCreateRefTerm = "OnDone"))
    void GetTransferStatus(const FString& TransactionId, const FInvoResultDelegate& OnDone);

    // ---------------- phone ----------------

    /** Changes the phone that approves sends. A secured account answers PHONE_CHANGE_REQUIRES_VERIFICATION:
     *  call CreatePhoneChangeRequest instead, which confirms by email. */
    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Phone", meta = (AutoCreateRefTerm = "OnDone"))
    void ChangePlayerPhone(const FString& NewPhone, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Phone", meta = (AutoCreateRefTerm = "OnDone"))
    void CreatePhoneChangeRequest(const FString& NewPhone, const FInvoResultDelegate& OnDone);

    UFUNCTION(BlueprintCallable, Category = "InvoSDK|Phone", meta = (AutoCreateRefTerm = "OnDone"))
    void GetPhoneChangeRequest(const FString& ChangeRequestId, const FInvoResultDelegate& OnDone);

    // ---------------- native ----------------

    /** C++ entry points take FInvoResultCallback (lambdas); the Blueprint ones forward to these. */
    void GetBalanceNative(FInvoResultCallback Done);
    void GetGameItemsNative(FInvoResultCallback Done);
    void OpenCheckoutNative(const FString& UsdAmount, FInvoResultCallback Done);
    void LoginViaBackendNative(const FString& PayloadJson, FInvoResultCallback Done);
    void LoginSandboxNative(const FString& Email, const FString& Phone, const FString& DisplayName, FInvoResultCallback Done);
    void BeginPhoneApprovalNative(const FString& TransactionId, const FString& Flow, const FString& Channel, FInvoResultCallback Done);
    void PollPhoneApprovalNative(const FString& DeviceCode, FInvoResultCallback Done);
    void ConfirmPhoneEnrollmentNative(const FString& DeviceCode, bool bApprove, FInvoResultCallback Done);
    void SettlePhoneApprovalNative(const FString& TransactionId, const FString& Flow, const FString& DeviceCode, FInvoResultCallback Done);
    void PurchaseItemNative(const FString& ClientRequestId, const FString& ItemId, const FString& ItemName, int32 Quantity, const FString& UnitPrice, const FString& TotalPrice, FInvoResultCallback Done);
    void InitiateSendNative(const FString& ClientRequestId, const FString& ReceiverPhone, const FString& ReceivingGameId, const FString& Amount, FInvoResultCallback Done);
    void InitiateTransferNative(const FString& ClientRequestId, const FString& TargetGameId, const FString& Amount, FInvoResultCallback Done);
    void ClaimCurrencyNative(const FString& ClaimCode, FInvoResultCallback Done);
    void ClaimTransferNative(const FString& ClaimCode, const FString& TargetCurrencyId, FInvoResultCallback Done);
    void GetSendStatusNative(const FString& TransactionId, FInvoResultCallback Done);
    void GetTransferStatusNative(const FString& TransactionId, FInvoResultCallback Done);
    void ChangePlayerPhoneNative(const FString& NewPhone, FInvoResultCallback Done);
    void CreatePhoneChangeRequestNative(const FString& NewPhone, FInvoResultCallback Done);
    void GetPhoneChangeRequestNative(const FString& ChangeRequestId, FInvoResultCallback Done);
    void GetDestinationsNative(const FString& Direction, FInvoResultCallback Done);
    void GetPendingCollectNative(FInvoResultCallback Done);

    /** Replaces the network for tests and the offline mock (Development builds only). */
    void SetTransportForTesting(TFunction<void(const FString&, const FString&, const TMap<FString, FString>&, const FString&, TFunction<void(const FInvoRawResponse&)>)> Transport);

    /** Direct sandbox key resolution, exposed for tests: INVO_SANDBOX_SECRET, then the local setting. */
    static FString ResolveSandboxSecret();

private:
    EInvoEnvironment Environment = EInvoEnvironment::Sandbox;
    FString GameId;
    FString PlayerToken;
    FString PlayerEmail;
    FString PlayerPhone;
    FString PlayerName;
    bool bOfflineMock = false;
    /** Body re-posted to the token endpoint when a token expires; empty when not logged in via backend. */
    FString TokenEndpoint;
    FString TokenPayloadJson;
    bool bRefreshing = false;
    TArray<TFunction<void(bool)>> RefreshWaiters;
    int32 RefreshRun = 0;

    /** Counts the changes from one player to another. */
    int32 PlayerChanges = 0;
    /** Counts the tokens set from outside, not the re-mints. */
    int32 Logins = 0;
    /** The value of Logins that TokenEndpoint and TokenPayloadJson belong to. */
    int32 PayloadLogin = 0;
    /** The player changed since TokenEndpoint and TokenPayloadJson were stored. */
    bool bPayloadInDoubt = false;
    /** Sign-ins that were started, and the newest of them that is done. */
    int32 LoginsStarted = 0;
    int32 LoginDone = 0;
    /** A sign-in is two calls, SetPlayerToken and SetActivePlayer, in either order. */
    bool bTokenCameFirst = false;
    bool bPlayerCameFirst = false;
    /** A second SetActivePlayer for the same player, then a token: theirs, or the next player's? */
    bool bCalledAgain = false;
    bool bTokenInDoubt = false;
    /** The player changed with such a token. */
    bool bPlayerInDoubt = false;
    /** Whose token it is, as far as known. */
    FString TokenEmail;
    /** The player changed, and their own token is not set yet. */
    bool bTokenIsOld = false;

    TSharedPtr<FInvoHttp> Http;
    TSharedPtr<FInvoHttp> GameServerHttp;

    TMap<FString, FString> PlayerAuth() const;

    /** Player-token call with one re-mint + resend on SDK_TOKEN_EXPIRED (a token 401 is refused
     *  before the route runs, so that one resend is safe even for money calls). */
    void PlayerGet(const FString& Path, FInvoResultCallback Done);
    void PlayerPost(const FString& Path, TSharedPtr<FJsonObject> Body, FInvoResultCallback Done);
    void RefreshToken(TFunction<void(bool)> Done);
    void EndRefresh(bool bOk);
    void ForgetPayload();
    void AskBalance(int32 TriesLeft, FInvoResultCallback Done);
    void StoreToken(const FString& Token, const FString& IdentityId, int32 LoginNumber);

    /** Commerce routing: the sandbox key straight to INVO, or the game server with the player token. */
    bool CommerceRoute(TSharedPtr<FInvoHttp>& OutHttp, TMap<FString, FString>& OutAuth, FInvoError& OutError);
    void CommerceGet(const FString& Path, FInvoResultCallback Done);
    void CommercePost(const FString& Path, TSharedPtr<FJsonObject> Body, bool bIdempotent, FInvoResultCallback Done);

    /** Fires OnRequestFailed for failures, then the caller's callback. Every *Native entry point wraps once. */
    FInvoResultCallback WrapNative(FInvoResultCallback Done);

    void OpenCheckoutUrl(const FInvoResult& Result, FInvoResultCallback Done);
    bool RequireActivePlayer(FInvoResultCallback& Done, bool bNeedPhone);
};
